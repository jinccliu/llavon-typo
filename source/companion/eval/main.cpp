// Runs the engine over a file of cases, one JSON object per line.
//   llavon-typo-eval --model FILE --tables DIR --libraries DIR [--cpu] [--threads N] [--same N] [--cache DIR]
//     --in FILE --out FILE
// In:  {"id": any, "context": "", "readings": ["ㄨㄛˇ", "ㄐㄧㄣ", "=", ...], "shown": null | "text", "convert": bool}
//   The first tone is unmarked, "=" is a fixed entry with the character in
//   "shown". The other characters are converted first when "shown" is null or
//   "convert", which may be left out, is true.
// Out: {"id", "shown", "ms", "hyp": [{"index", "reading", "kind", "mask", "margin", "text"}, ...]}
//   "ms" is the time of analyse() alone.

#include "typo_engine.hpp"

#include <windows.h>

#include <rfl.hpp>
#include <rfl/json.hpp>
#include <utf8/cpp20.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

using namespace llavon::typo;

struct Input {
    rfl::Generic id;
    std::string context;
    std::vector<std::string> readings;
    std::optional<std::string> shown;
    std::optional<bool> convert;
};

struct OutputHypothesis {
    std::uint32_t index = 0;
    std::string reading;
    std::string kind;
    float mask = 0;
    float margin = 0;
    std::string text;
};

struct Output {
    rfl::Generic id;
    std::string shown;
    double ms = 0;
    std::vector<OutputHypothesis> hyp;
};

struct Case {
    rfl::Generic id;
    std::u16string context;
    std::vector<Entry> entries;
    bool convert = false;
};

struct Arguments {
    EngineOptions engine;
    std::filesystem::path in;
    std::filesystem::path out;
};

template <typename... Values>
void note(std::format_string<Values...> format, Values&&... values) {
    const auto text = std::format(format, std::forward<Values>(values)...);
    std::fwrite(text.data(), 1, text.size(), stderr);
    std::fflush(stderr);
}

const char* kind_name(Similarity kind) {
    switch (kind) {
        case Similarity::Tone: return "tone";
        case Similarity::Sound: return "phon";
        case Similarity::Key: return "key";
        case Similarity::Slip: return "slip";
        case Similarity::Same: return "same";
    }
    return "";
}

std::string text_of(const std::vector<char32_t>& characters) {
    return utf8::utf32to8(std::u32string(characters.begin(), characters.end()));
}

std::u16string unmarked(std::u16string reading) {
    if (reading.ends_with(u' ')) reading.pop_back();
    return reading;
}

// The engine takes an unknown reading for plain text, so a misspelt one would
// just give no suggestion.
std::unordered_set<std::u16string> known_readings(const std::filesystem::path& tables) {
    std::ifstream file(tables / "bopomofo_char.json", std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    const auto table = rfl::json::read<std::unordered_map<std::string, std::vector<std::string>>>(text);
    if (!table) throw std::runtime_error("cannot read the Bopomofo table");
    std::unordered_set<std::u16string> result;
    for (const auto& item : table.value()) result.insert(unmarked(utf8::utf8to16(item.first)));
    return result;
}

Case parse_case(const std::string& line, const std::unordered_set<std::u16string>& readings) {
    auto parsed = rfl::json::read<Input>(line);
    if (!parsed) throw std::runtime_error(parsed.error().what());
    auto input = std::move(parsed).value();
    Case result;
    result.id = std::move(input.id);
    result.context = utf8::utf8to16(input.context);
    result.convert = !input.shown || input.convert.value_or(false);
    if (input.readings.size() > maximum_entries) throw std::runtime_error("too many readings");
    const auto shown = input.shown ? utf8::utf8to32(*input.shown) : std::u32string{};
    if (input.shown && shown.size() != input.readings.size())
        throw std::runtime_error(
            std::format("{} readings, but {} characters", input.readings.size(), shown.size()));
    for (std::size_t index = 0; index < input.readings.size(); ++index) {
        Entry entry;
        if (input.shown) entry.shown = shown[index];
        if (input.readings[index] == "=") {
            if (!input.shown) throw std::runtime_error("a fixed entry without its character");
            entry.fixed = true;
        } else {
            entry.reading = unmarked(utf8::utf8to16(input.readings[index]));
            if (!readings.contains(entry.reading))
                throw std::runtime_error(std::format("reading {} is not in the table", index + 1));
            if (!std::u16string_view(u"ˊˇˋ˙").contains(entry.reading.back())) entry.reading.push_back(u' ');
        }
        result.entries.push_back(std::move(entry));
    }
    return result;
}

Output evaluate(Engine& engine, Case item) {
    if (item.convert) engine.convert(item.context, item.entries);
    const auto start = std::chrono::steady_clock::now();
    const auto hypotheses = engine.analyse(item.context, item.entries);
    const std::chrono::duration<double, std::milli> time = std::chrono::steady_clock::now() - start;

    Output result{std::move(item.id), {}, time.count(), {}};
    std::vector<char32_t> shown;
    for (const auto& entry : item.entries) shown.push_back(entry.shown);
    result.shown = text_of(shown);
    for (const auto& hypothesis : hypotheses) {
        result.hyp.push_back({hypothesis.index, utf8::utf16to8(unmarked(hypothesis.reading)),
                              kind_name(hypothesis.kind), hypothesis.mask_margin, hypothesis.text_margin,
                              text_of(hypothesis.text)});
    }
    return result;
}

std::optional<Arguments> parse_arguments(const std::vector<std::wstring>& values) {
    Arguments result;
    for (std::size_t index = 0; index < values.size(); ++index) {
        if (values[index] == L"--threads" && index + 1 < values.size()) {
            result.engine.cpu_threads = std::stoi(values[++index]);
            continue;
        }
        if (values[index] == L"--same" && index + 1 < values.size()) {
            result.engine.same = std::stoi(values[++index]);
            continue;
        }
        if (values[index] == L"--cpu") {
            result.engine.cpu_only = true;
            continue;
        }
        std::filesystem::path* target = values[index] == L"--model"       ? &result.engine.model
                                        : values[index] == L"--tables"    ? &result.engine.tables
                                        : values[index] == L"--libraries" ? &result.engine.libraries
                                        : values[index] == L"--cache"     ? &result.engine.pipeline_cache
                                        : values[index] == L"--in"        ? &result.in
                                        : values[index] == L"--out"       ? &result.out
                                                                          : nullptr;
        if (!target || ++index == values.size()) return std::nullopt;
        *target = values[index];
    }
    const auto& engine = result.engine;
    if (engine.model.empty() || engine.tables.empty() || engine.libraries.empty() || result.in.empty() ||
        result.out.empty()) {
        return std::nullopt;
    }
    return result;
}

int run(const std::vector<std::wstring>& values) {
    const auto arguments = parse_arguments(values);
    if (!arguments) {
        note("usage: llavon-typo-eval --model FILE --tables DIR --libraries DIR [--cpu] [--threads N] [--same N] [--cache DIR] --in FILE "
             "--out FILE\n");
        return 2;
    }
    std::ifstream in(arguments->in, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open the input");
    // All of them first: a mistake in the last line should not cost the whole run.
    const auto readings = known_readings(arguments->engine.tables);
    std::vector<Case> cases;
    std::size_t number = 0;
    for (std::string line; std::getline(in, line);) {
        ++number;
        if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
        try {
            cases.push_back(parse_case(line, readings));
        } catch (const std::exception& error) {
            throw std::runtime_error(std::format("input line {}: {}", number, error.what()));
        }
    }
    if (in.bad()) throw std::runtime_error("cannot read the input");

    Engine engine(arguments->engine);
    note("{}\n", engine.device().name);
    engine.warm_up();
    std::ofstream out(arguments->out, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("cannot open the output");
    const auto start = std::chrono::steady_clock::now();
    auto reported = start;
    for (std::size_t index = 0; index < cases.size(); ++index) {
        out << rfl::json::write(evaluate(engine, std::move(cases[index]))) << '\n';
        const auto now = std::chrono::steady_clock::now();
        if (now - reported >= std::chrono::seconds(5)) {
            note("{} of {}\n", index + 1, cases.size());
            reported = now;
        }
    }
    out.close();
    if (!out) throw std::runtime_error("cannot write the output");
    note("{} cases in {:.1f} s\n", cases.size(),
         std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    return 0;
}

}  // namespace

int wmain(int count, wchar_t** values) {
    SetConsoleOutputCP(CP_UTF8);
    try {
        return run({values + 1, values + count});
    } catch (const std::exception& error) {
        note("error: {}\n", error.what());
        return 1;
    }
}
