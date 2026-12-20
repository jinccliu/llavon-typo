#include "readings.hpp"

#include <bopomofo/reading.hpp>
#include <engine/tokenizer.hpp>

#include <rfl/json.hpp>
#include <utf8/cpp20.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <utility>

namespace llavon::typo {
namespace {

using ime::core::internal::canonical_reading;

constexpr std::u16string_view initials = u"ㄅㄆㄇㄈㄉㄊㄋㄌㄍㄎㄏㄐㄑㄒㄓㄔㄕㄖㄗㄘㄙ";
constexpr std::u16string_view medials = u"ㄧㄨㄩ";
constexpr std::u16string_view finals = u"ㄚㄛㄜㄝㄞㄟㄠㄡㄢㄣㄤㄥㄦ";
constexpr std::u16string_view tones = u"ˊˇˋ˙";  // the first tone is unmarked
constexpr std::array groups{initials, medials, finals};

// Initial, medial and final; zero where a syllable has none.
using Symbols = std::array<char16_t, 3>;

struct Syllable {
    Symbols symbols{};
    std::u16string tone;
};

Syllable split(std::u16string_view reading) {
    Syllable result;
    for (std::size_t part = 0; part < groups.size(); ++part) {
        if (reading.empty() || !groups[part].contains(reading.front())) continue;
        result.symbols[part] = reading.front();
        reading.remove_prefix(1);
    }
    result.tone = reading;
    return result;
}

std::u16string join(const Symbols& symbols, std::u16string_view tone) {
    std::u16string result;
    for (const char16_t symbol : symbols) {
        if (symbol != 0) result.push_back(symbol);
    }
    return result.append(tone);
}

// Sounds that many speakers do not tell apart.
constexpr std::array<std::pair<char16_t, char16_t>, 8> confused{{
    {u'ㄓ', u'ㄗ'}, {u'ㄔ', u'ㄘ'}, {u'ㄕ', u'ㄙ'}, {u'ㄣ', u'ㄥ'},
    {u'ㄢ', u'ㄤ'}, {u'ㄋ', u'ㄌ'}, {u'ㄖ', u'ㄌ'}, {u'ㄈ', u'ㄏ'},
}};

// The standard layout, one string per row of keys.
constexpr std::array<std::u16string_view, 4> keyboard{
    u"ㄅㄉˇˋㄓˊ˙ㄚㄞㄢㄦ", u"ㄆㄊㄍㄐㄔㄗㄧㄛㄟㄣ", u"ㄇㄋㄎㄑㄕㄘㄨㄜㄠㄤ", u"ㄈㄌㄏㄒㄖㄙㄩㄝㄡㄥ"};

struct Key {
    int x = 0;  // in quarters of a key
    int row = 0;
};

std::optional<Key> key_of(char16_t symbol) {
    constexpr std::array offsets{0, 2, 3, 6};  // rows are staggered
    for (std::size_t row = 0; row < keyboard.size(); ++row) {
        if (const auto column = keyboard[row].find(symbol); column != std::u16string_view::npos)
            return Key{static_cast<int>(column) * 4 + offsets[row], static_cast<int>(row)};
    }
    return std::nullopt;
}

// Only symbols for the same part of a syllable: others give no valid reading.
bool neighbouring_keys(char16_t left, char16_t right) {
    if (left == right || std::ranges::none_of(groups, [&](std::u16string_view group) {
            return group.contains(left) && group.contains(right);
        })) {
        return false;
    }
    const auto a = key_of(left);
    const auto b = key_of(right);
    return a && b && std::abs(a->x - b->x) <= 4 && std::abs(a->row - b->row) <= 1;
}

// Every spelling, in the order in which a reading's kind is decided: a pair
// that is similar for two reasons counts as the first of them.
std::vector<std::pair<std::u16string, Similarity>> spellings(std::u16string_view reading) {
    std::vector<std::pair<std::u16string, Similarity>> result;
    const auto typed = split(reading);
    const auto add = [&](std::u16string spelling, Similarity kind) {
        if (spelling != reading && std::ranges::find(result, spelling, [](const auto& item) -> const auto& {
                return item.first;
            }) == result.end()) {
            result.emplace_back(std::move(spelling), kind);
        }
    };
    add(join(typed.symbols, {}), Similarity::Tone);
    for (std::size_t tone = 0; tone < tones.size(); ++tone)
        add(join(typed.symbols, tones.substr(tone, 1)), Similarity::Tone);
    for (const auto& [first, second] : confused) {
        for (const auto& [from, to] : {std::pair(first, second), std::pair(second, first)}) {
            auto symbols = typed.symbols;
            std::ranges::replace(symbols, from, to);
            add(join(symbols, typed.tone), Similarity::Sound);
        }
    }
    for (std::size_t part = 0; part < typed.symbols.size(); ++part) {
        for (const char16_t symbol : groups[part]) {
            if (typed.symbols[part] == 0 || !neighbouring_keys(typed.symbols[part], symbol)) continue;
            auto symbols = typed.symbols;
            symbols[part] = symbol;
            add(join(symbols, typed.tone), Similarity::Key);
        }
    }
    // Last, so that a syllable that is similar in another way as well keeps
    // that kind. Only valid syllables of the table survive.
    for (std::size_t part = 0; part < typed.symbols.size(); ++part) {
        auto symbols = typed.symbols;
        if (symbols[part] != 0) {
            symbols[part] = 0;
            add(join(symbols, typed.tone), Similarity::Slip);
            continue;
        }
        for (const char16_t symbol : groups[part]) {
            symbols[part] = symbol;
            add(join(symbols, typed.tone), Similarity::Slip);
        }
    }
    return result;
}

std::string read_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("cannot open the Bopomofo table");
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

}  // namespace

Readings::Readings(const std::filesystem::path& tables, const ime::core::internal::Tokenizer& tokenizer) {
    const auto table = rfl::json::read<std::unordered_map<std::string, std::vector<std::string>>>(
        read_file(tables / "bopomofo_char.json"));
    if (!table) throw std::runtime_error("cannot read the Bopomofo table: " + table.error().what());
    for (const auto& [key, characters] : table.value()) {
        Reading reading;
        auto name = canonical_reading(utf8::utf8to16(key));
        try {
            reading.syllable = tokenizer.syllable_token(name);
        } catch (const std::invalid_argument&) {
            continue;  // a lone symbol, which is no syllable to the model
        }
        for (const auto& text : characters) {
            const auto values = utf8::utf8to32(text);
            if (values.size() != 1) throw std::runtime_error("the Bopomofo table has an entry that is no character");
            const int token = tokenizer.map_char(values.front());
            if (token >= 0 && std::ranges::find(reading.characters, token, &Character::token) == reading.characters.end())
                reading.characters.push_back({token, values.front()});
        }
        if (reading.characters.empty()) continue;
        reading.text = name;
        if (!tones.contains(name.back())) reading.text.push_back(u' ');
        readings_.emplace(std::move(name), std::move(reading));
    }
    if (readings_.empty()) throw std::runtime_error("the Bopomofo table does not fit the tokenizer");
    for (auto& [name, reading] : readings_) {
        for (const auto& [spelling, kind] : spellings(name)) {
            const auto found = readings_.find(spelling);
            if (found == readings_.end()) continue;
            reading.similar.push_back({found->second.text, kind});
            reading.neighbours.push_back(&found->second);
        }
    }
}

const Reading* Readings::find(std::u16string_view reading) const {
    const auto found = readings_.find(canonical_reading(reading));
    return found == readings_.end() ? nullptr : &found->second;
}

}  // namespace llavon::typo
