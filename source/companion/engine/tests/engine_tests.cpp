// Runs the engine against the model and the answers of the PyTorch reference.
//   typo-engine-tests gpu|cpu MODEL TABLES DATA
//   typo-engine-tests latency-gpu|latency-cpu MODEL TABLES DATA
//   typo-engine-tests start MODEL TABLES CACHE_DIRECTORY

#include "llama_runner.hpp"
#include "typo_engine.hpp"

#include <windows.h>

#include <rfl/json.hpp>
#include <utf8/cpp20.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace llavon::typo;
using Clock = std::chrono::steady_clock;

int failures = 0;

template <typename... Arguments>
void print(std::format_string<Arguments...> format, Arguments&&... arguments) {
    const auto text = std::format(format, std::forward<Arguments>(arguments)...);
    std::fwrite(text.data(), 1, text.size(), stdout);
    std::fflush(stdout);
}

void expect(bool condition, const std::string& what) {
    if (condition) return;
    ++failures;
    print("FAILED: {}\n", what);
}

double milliseconds_since(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

std::string read_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("cannot open " + path.string());
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

template <typename T>
T parse(const std::string& text) {
    auto result = rfl::json::read<T>(text);
    if (!result) throw std::runtime_error("invalid JSON: " + result.error().what());
    return std::move(result).value();
}

// The data files leave the first tone unmarked.
std::u16string frontend_reading(const std::string& reading) {
    auto result = utf8::utf8to16(reading);
    if (!std::u16string_view(u"ˊˇˋ˙").contains(result.back())) result.push_back(u' ');
    return result;
}
std::string data_reading(std::u16string reading) {
    if (reading.back() == u' ') reading.pop_back();
    return utf8::utf16to8(reading);
}

std::string text_of(const std::vector<char32_t>& characters) {
    return utf8::utf32to8(std::u32string(characters.begin(), characters.end()));
}
std::string shown_text(const std::vector<Entry>& entries) {
    std::u32string text;
    for (const auto& entry : entries) text.push_back(entry.shown);
    return utf8::utf32to8(text);
}

std::vector<Entry> make_entries(const std::vector<std::string>& readings, const std::string& shown) {
    const auto characters = utf8::utf8to32(shown);
    if (characters.size() != readings.size()) throw std::runtime_error("readings and text differ in length");
    std::vector<Entry> entries;
    for (std::size_t index = 0; index < readings.size(); ++index) {
        if (readings[index] == "=") entries.push_back({true, characters[index], {}});
        else entries.push_back({false, characters[index], frontend_reading(readings[index])});
    }
    return entries;
}

struct GoldenHypothesis {
    double mask;
    double margin;
    std::uint32_t index;
    std::string reading;
    std::string kind;
    std::string text;
};
struct Golden {
    std::string context;
    std::vector<std::string> readings;
    std::string shown;
    std::vector<GoldenHypothesis> hyp;
};

std::vector<Golden> load_answers(const std::filesystem::path& path) {
    std::vector<Golden> result;
    std::ifstream file(path, std::ios::binary);
    for (std::string line; std::getline(file, line);) {
        if (!line.empty()) result.push_back(parse<Golden>(line));
    }
    if (result.empty()) throw std::runtime_error("no reference answers in " + path.string());
    return result;
}

const char* kind_name(Similarity kind) {
    return kind == Similarity::Tone ? "tone" : kind == Similarity::Sound ? "phon" : "key";
}

struct Distribution {
    std::vector<double> values;

    void add(double value) { values.push_back(value); }
    double at(double fraction) {
        if (values.empty()) return 0;
        std::ranges::sort(values);
        return values[static_cast<std::size_t>(fraction * static_cast<double>(values.size() - 1))];
    }
    std::string summary() {
        return std::format("n={} median={:.3f} p90={:.3f} p99={:.3f} max={:.3f}", values.size(), at(0.5), at(0.9),
                           at(0.99), at(1));
    }
};

void test_similar(const Engine& engine, const std::filesystem::path& data) {
    const auto expected = parse<std::map<std::string, std::map<std::string, std::string>>>(
        read_file(data / "similar.json"));
    const auto slips = parse<std::map<std::string, std::vector<std::string>>>(read_file(data / "slips.json"));
    std::size_t pairs = 0;
    for (const auto& [reading, others] : expected) {
        std::map<std::string, std::string> actual;
        std::vector<std::string> missed;
        for (const auto& similar : engine.similar(frontend_reading(reading))) {
            if (similar.kind == Similarity::Slip) missed.push_back(data_reading(similar.reading));
            else actual.emplace(data_reading(similar.reading), kind_name(similar.kind));
        }
        std::ranges::sort(missed);
        expect(actual == others, "similar readings of " + reading);
        expect(missed == slips.at(reading), "readings with a symbol more or less than " + reading);
        pairs += actual.size();
        for (const auto& similar : engine.similar(frontend_reading(reading)))
            expect(valid_reading(similar.reading), "spelling of a reading similar to " + reading);
    }
    expect(engine.similar(u"ㄅㄅ").empty() && engine.similar(u"").empty(), "unknown readings have no similar ones");
    print("similar: {} readings, {} pairs\n", expected.size(), pairs);
}

// How far this program may be from the PyTorch reference, which computes in
// single precision. The CPU kernels quantize the activations to 8 bits as
// well, so they are less exact than the GPU.
struct Tolerance {
    double largest;     // error of a margin
    double typical;     // median error of the margins
    std::size_t texts;  // conversions that may fall the other way at a near tie, in percent

    bool few(std::size_t count, std::size_t total) const {
        return count <= std::max<std::size_t>(1, total * texts / 100);
    }
};
Tolerance tolerance(const Engine& engine) {
    return engine.device().gpu ? Tolerance{0.2, 0.03, 1} : Tolerance{1.0, 0.15, 4};
}

void test_reference(Engine& engine, const char* name, const std::vector<Golden>& answers, bool convert) {
    const auto allowed = tolerance(engine);
    Distribution mask_errors, margin_errors, best_errors;
    std::size_t other_conversions = 0, improvable = 0, other_best = 0, missing = 0, other_texts = 0, total = 0;
    for (const auto& item : answers) {
        const auto context = utf8::utf8to16(item.context);
        const auto entries = make_entries(item.readings, item.shown);
        const auto where = item.shown + " after '" + item.context.substr(0, 60) + "'";
        if (convert) {
            auto converted = entries;
            for (auto& entry : converted) entry.shown = 0;
            engine.convert(context, converted);
            if (shown_text(converted) != item.shown) {
                ++other_conversions;
                print("  converted to {} instead of {}\n", shown_text(converted), where);
            }
        }
        const auto hypotheses = engine.analyse(context, entries);
        expect(hypotheses.size() == std::min<std::size_t>(item.hyp.size(), 4), "number of hypotheses for " + where);
        if (hypotheses.empty()) continue;
        expect(std::ranges::is_sorted(hypotheses, std::ranges::greater{}, &Hypothesis::text_margin), "order for " + where);
        const float worst_mask = std::ranges::min(hypotheses, {}, &Hypothesis::mask_margin).mask_margin;
        for (const auto& hypothesis : hypotheses) {
            // Literal and fixed characters never change.
            for (std::size_t index = 0; index < entries.size(); ++index) {
                expect(hypothesis.text.size() == entries.size() &&
                           (!entries[index].fixed || hypothesis.text[index] == entries[index].shown),
                       "fixed text of " + where);
            }
        }
        for (const auto& expected : item.hyp) {
            ++total;
            const auto found = std::ranges::find_if(hypotheses, [&](const Hypothesis& hypothesis) {
                return hypothesis.index == expected.index && data_reading(hypothesis.reading) == expected.reading;
            });
            if (found == hypotheses.end()) {
                ++missing;
                expect(expected.mask <= worst_mask + allowed.largest,
                       std::format("{} at {} is missing for {}", expected.reading, expected.index, where));
                continue;
            }
            expect(kind_name(found->kind) == expected.kind, "kind of " + expected.reading);
            mask_errors.add(std::abs(found->mask_margin - expected.mask));
            if (text_of(found->text) == expected.text) {
                margin_errors.add(std::abs(found->text_margin - expected.margin));
            } else {
                ++other_texts;
                print("  {} instead of {}\n", text_of(found->text), expected.text);
            }
        }
        // Several may be equally good. When none is better than what is shown,
        // which one comes first has no meaning.
        const auto best = std::ranges::max(item.hyp, {}, &GoldenHypothesis::margin).margin;
        if (best > 0) ++improvable;
        const bool same = std::ranges::any_of(item.hyp, [&](const GoldenHypothesis& expected) {
            return expected.margin == best && expected.text == text_of(hypotheses.front().text);
        });
        if (same) {
            best_errors.add(std::abs(hypotheses.front().text_margin - best));
        } else if (best > 0 || hypotheses.front().text_margin > allowed.largest) {
            ++other_best;
            print("  best is {} {:.3f}, not {:.3f}, for {}\n", text_of(hypotheses.front().text),
                  hypotheses.front().text_margin, best, where);
        } else {
            print("  no improvement as expected, but {} first for {}\n", text_of(hypotheses.front().text), where);
        }
    }
    print("{}: {} requests, {} of them improvable, {} hypotheses; {} other conversions, {} other best ones, {} not "
          "among the best masks, {} other texts\n",
          name, answers.size(), improvable, total, other_conversions, other_best, missing, other_texts);
    print("  |mask error|   {}\n  |margin error| {}\n  |best error|   {}\n", mask_errors.summary(),
          margin_errors.summary(), best_errors.summary());
    expect(other_best == 0, std::format("{}: the best hypotheses", name));
    expect(allowed.few(other_conversions, answers.size()), std::format("{}: conversions", name));
    expect(allowed.few(other_texts, total), std::format("{}: texts", name));
    for (auto* errors : {&mask_errors, &margin_errors, &best_errors}) {
        expect(errors->at(1) <= allowed.largest, std::format("{}: largest error {:.3f}", name, errors->at(1)));
        expect(errors->at(0.5) <= allowed.typical, std::format("{}: median error {:.3f}", name, errors->at(0.5)));
    }
}

double largest_difference(std::vector<Hypothesis> left, std::vector<Hypothesis> right) {
    if (left.size() != right.size()) return INFINITY;
    const auto key = [](const Hypothesis& hypothesis) { return std::pair(hypothesis.index, hypothesis.reading); };
    std::ranges::sort(left, {}, key);
    std::ranges::sort(right, {}, key);
    double largest = 0;
    for (std::size_t index = 0; index < left.size(); ++index) {
        if (key(left[index]) != key(right[index]) || left[index].text != right[index].text) return INFINITY;
        largest = std::max<double>({largest, std::abs(left[index].mask_margin - right[index].mask_margin),
                                    std::abs(left[index].text_margin - right[index].text_margin)});
    }
    return largest;
}

// A request gives the same answer whatever was asked before.
void test_cache(const EngineOptions& options, Engine& engine) {
    const auto entries = make_entries({"ㄨㄛˇ", "ㄇㄟˋ", "ㄧㄡˇ", "ㄑㄧㄢˊ"}, "我妹有錢");
    const auto other = make_entries({"ㄑㄧㄥˇ", "ㄅㄤ", "ㄨㄛˇ", "ㄍㄢ", "ㄧˊ", "ㄒㄧㄚˋ"}, "請幫我干一下");
    const std::u16string context = u"今天天氣很好，我弟沒錢，但是";
    const std::vector<std::pair<const char*, std::u16string>> previous{
        {"longer", context + u"他昨天說要請大家吃飯，"}, {"shorter", context.substr(0, 5)},
        {"diverging", u"今天天氣很差，我們都沒錢，"}, {"empty", u""},
        {"one character", u"今"}, {"unrelated", u"Hello, world! 123"},
        {"at the limit", std::u16string(900, u'好')}, {"the same", context}};
    std::vector<Hypothesis> cold;
    {
        Engine fresh(options);
        cold = fresh.analyse(context, entries);
    }
    expect(!cold.empty() && text_of(cold.front().text) == "我沒有錢", "cold request");
    double largest = 0;
    for (const auto& [name, text] : previous) {
        engine.analyse(text, other);
        const auto first = engine.analyse(context, entries);
        const auto again = engine.analyse(context, entries);
        const double difference = largest_difference(cold, first);
        largest = std::max(largest, difference);
        expect(difference <= tolerance(engine).largest / 2, std::format("{} context before: {:.3f}", name, difference));
        expect(largest_difference(first, again) == 0, std::string("repeated request after ") + name);
    }
    // Typing on: every context extends the previous one by one character.
    for (std::size_t length = 0; length <= context.size(); ++length) engine.analyse(context.substr(0, length), other);
    const double typed = largest_difference(cold, engine.analyse(context, entries));
    expect(typed <= tolerance(engine).largest / 2, std::format("context typed one by one: {:.3f}", typed));
    print("cache: largest difference from a cold request {:.4f}, typed one by one {:.4f}\n", largest, typed);
}

void test_limits(Engine& engine) {
    const Entry wo{false, U'我', u"ㄨㄛˇ"}, mei{false, U'妹', u"ㄇㄟˋ"}, you{false, U'有', u"ㄧㄡˇ"};
    const auto none = [&](const std::vector<Entry>& entries) { return engine.analyse(u"今天", entries).empty(); };
    expect(none({}), "no entries");
    expect(none({{true, U'我', u""}, {true, U'A', u""}}), "only fixed entries");
    expect(none({{false, U'我', u"ㄅㄅ"}, {false, U'我', u""}}), "unknown readings");
    expect(none({{false, U'A', u"ㄇㄟˋ"}, {false, U'😀', u"ㄇㄟˋ"}}), "shown characters the model cannot produce");
    expect(none({{false, 0, u"ㄇㄟˋ"}, {false, 0xD800, u"ㄇㄟˋ"}, {true, 0x110000, u""}}), "invalid characters");
    expect(none(std::vector<Entry>(maximum_entries + 1, mei)), "too many entries");

    const auto single = engine.analyse(u"", {{true, U'我', u""}, mei, {true, U'有', u""}, {true, U'錢', u""}});
    expect(single.size() == 4 && single.front().index == 1 && single.front().text[1] == U'沒', "single checkable entry");
    // Not checkable ones are text to the others.
    const auto mixed = engine.analyse(u"", {wo, mei, you, {false, U'錢', u"ㄅㄅ"}, {false, 0xDC00, u"ㄇㄟˋ"}});
    expect(!mixed.empty() && mixed.front().index == 1 && mixed.front().text[3] == U'錢', "mixed entries");

    std::vector<Entry> longest;
    while (longest.size() < maximum_entries) longest.insert(longest.end(), {wo, mei, you, {false, U'錢', u"ㄑㄧㄢˊ"}});
    for (const auto& hypothesis : engine.analyse(u"", longest))
        expect(hypothesis.index >= maximum_entries - 24, "only the last syllables are hypothesised");
    // As many tokens as text can have, and as many rows as there are.
    std::vector<Entry> bytes(maximum_entries - 24, Entry{true, U'\U0002F9F4', u""});
    for (std::size_t index = 0; index < bytes.size(); ++index) bytes[index].shown += static_cast<char32_t>(index);
    while (bytes.size() < maximum_entries) bytes.push_back(bytes.size() % 2 ? mei : you);
    expect(engine.analyse(std::u16string(2048, u'我'), bytes).size() == 4, "rows over several batches");

    // Only the end of a long context counts, and any text is accepted.
    std::u16string context;
    while (context.size() < 512) context += u"今天天氣很好我們一起去公園散步";
    context = context.substr(context.size() - 512);
    const std::vector<Entry> entries{wo, mei, you};
    const auto expected = engine.analyse(context, entries);
    engine.analyse(u"", entries);
    const double difference = largest_difference(expected, engine.analyse(std::u16string(300, u'我') + context, entries));
    expect(difference <= tolerance(engine).largest / 2, std::format("long context: {:.3f}", difference));
    std::u16string surrogates;
    for (int index = 0; index < 3000; ++index) surrogates += index % 3 ? u"😀" : u"😀😀";
    surrogates.erase(0, 1);
    for (const auto& text : {surrogates, std::u16string(1, char16_t{0xD83D}), std::u16string(5, char16_t{0xDE00}),
                             std::u16string(3, u'\0'), std::u16string(10000, u'a')}) {
        expect(!engine.analyse(text, entries).empty(), "strange context");
    }
    expect(largest_difference(expected, engine.analyse(context, entries)) <= tolerance(engine).largest / 2,
           "request after strange contexts");

    std::vector<Entry> unknown{{false, 0, u"ㄅㄅ"}};
    bool refused = false;
    try {
        engine.convert(u"", unknown);
    } catch (const std::invalid_argument&) {
        refused = true;
    }
    expect(refused, "conversion of an unknown reading");
    print("limits: done\n");
}

void test_decide() {
    const std::vector<Entry> entries{{false, U'我', u"ㄨㄛˇ"}, {false, U'妹', u"ㄇㄟˋ"}, {false, U'有', u"ㄧㄡˇ"}};
    const Hypothesis good{1, u"ㄇㄟˊ", Similarity::Tone, {U'我', U'沒', U'有'}, 5, 6};
    const Hypothesis late{2, u"ㄧㄡˋ", Similarity::Tone, {U'我', U'妹', U'又'}, 5, 7};
    const Thresholds strict{.margin = 4.75f, .tail_extra = 3.0f, .tail = 1};
    const Hypothesis slip{1, u"ㄇㄟˊ", Similarity::Slip, {U'我', U'沒', U'有'}, 5, 6.5f};
    const auto index = [&](const std::vector<Hypothesis>& hypotheses, const Thresholds& thresholds) {
        const auto suggestion = Engine::decide(hypotheses, entries, thresholds);
        return suggestion ? static_cast<int>(suggestion->index) : -1;
    };
    expect(index({}, {}) == -1, "nothing to decide");
    expect(index({late, good}, {}) == 2 && index({good, late}, {}) == 2, "the likeliest text wins");
    expect(index({late, good}, strict) == 1, "more is asked of the last position");
    expect(index({late}, Thresholds{7.0f}) == 2 && index({late}, Thresholds{7.01f}) == -1, "threshold");
    expect(index({slip}, Thresholds{4.5f, 2.0f}) == 1 && index({slip}, Thresholds{4.6f, 2.0f}) == -1, "a slip needs more");
    expect(index({slip, good}, Thresholds{6.0f, 2.0f}) == 1, "another one takes its place");
    // Another character of the same reading has a threshold of its own, and
    // what exceeds its threshold by more wins.
    const Hypothesis same{2, u"ㄧㄡˇ", Similarity::Same, {U'我', U'妹', U'友'}, -1, 4};
    const Thresholds usual{.margin = 6.0f, .slip_extra = 2.0f, .same = 3.0f};
    expect(index({same}, usual) == 2, "another character");
    expect(index({same}, Thresholds{.margin = 1.0f, .same = 4.1f}) == -1, "another character needs its own margin");
    expect(index({good, same}, usual) == 2 && index({same, good}, usual) == 2, "the clearest case wins");
    // A slip only has to reach more; it is not ranked lower for that.
    auto likely = slip;
    likely.text_margin = 9;
    auto unlikely = late;
    unlikely.text_margin = 8;
    expect(index({likely, unlikely}, usual) == 1 && index({unlikely, likely}, usual) == 1, "the likelier text wins");
    expect(index({same, late, good}, Thresholds{.margin = 6.0f, .same = 3.1f}) == 2 &&
               Engine::decide({same, late}, entries, Thresholds{.margin = 5.0f, .same = 3.1f})->reading == u"ㄧㄡˋ",
           "a typing mistake can be the clearest case");
    {
        const std::vector<Entry> particles{{false, U'慢', u"ㄇㄢˋ"}, {false, U'的', u"ㄉㄜ˙"}, {false, U'走', u"ㄗㄡˇ"}};
        const Hypothesis adverb{1, u"ㄉㄜ˙", Similarity::Same, {U'慢', U'地', U'走'}, -1, 1};
        expect(Engine::decide({adverb}, particles, usual).has_value(), "less is asked for 地");
        auto reversed = particles;
        reversed[1].shown = U'地';
        const Hypothesis possessive{1, u"ㄉㄜ˙", Similarity::Same, {U'慢', U'的', U'走'}, -1, 1};
        expect(!Engine::decide({possessive}, reversed, usual), "but not for 的");
    }
    auto broken = good;
    broken.text_margin = NAN;
    expect(index({broken}, {}) == -1, "not a number");
    broken = good;
    broken.index = 3;
    expect(index({broken}, {}) == -1, "index out of range");
    broken = good;
    broken.text.pop_back();
    expect(index({broken}, {}) == -1, "text of another length");
    broken = good;
    broken.text = {U'他', U'妹', U'有'};
    expect(index({broken}, {}) == -1, "the character itself does not change");
    const auto suggestion = Engine::decide({good}, entries, {});
    expect(suggestion == Suggestion{1, u"ㄇㄟˊ", U'沒', {U'我', U'沒', U'有'}, 6}, "suggestion");
}

// Slips have places of their own: they neither displace the other hypotheses
// nor change what those say.
void test_slips(const EngineOptions& options, Engine& plain, const std::vector<Golden>& answers) {
    auto with = options;
    with.slips = 2;
    Engine engine(with);
    double largest = 0;
    std::size_t other = 0;
    for (const auto& item : answers) {
        const auto context = utf8::utf8to16(item.context);
        const auto entries = make_entries(item.readings, item.shown);
        auto all = engine.analyse(context, entries);
        expect(std::ranges::count(all, Similarity::Slip, &Hypothesis::kind) <= 2, "places for slips");
        std::erase_if(all, [](const Hypothesis& hypothesis) { return hypothesis.kind == Similarity::Slip; });
        const double difference = largest_difference(all, plain.analyse(context, entries));
        // Other rows in the batch can tip a near tie.
        if (std::isinf(difference)) ++other;
        else largest = std::max(largest, difference);
    }
    print("slips: the others differ by at most {:.3f}, {} near ties\n", largest, other);
    expect(tolerance(engine).few(other, 4 * answers.size()), "slips leave the choice of the others alone");
    expect(largest <= tolerance(engine).largest, "slips leave the other hypotheses alone");
    for (const auto& [typed, text] : {std::pair<std::vector<std::u16string>, std::u32string>{{u"ㄨㄛˇ", u"ㄇㄣ˙", u"ㄑㄩˋ", u"ㄎㄢˋ", u"ㄉㄢˋ", u"ㄧㄥˇ"}, U"我們去看電影"},
                                      {{u"ㄐㄧㄣ ", u"ㄊㄧ ", u"ㄊㄧㄢ ", u"ㄑㄧˋ", u"ㄏㄣˇ", u"ㄏㄠˇ"}, U"今天天氣很好"}}) {
        std::vector<Entry> entries;
        for (const auto& reading : typed) entries.push_back({false, 0, reading});
        engine.convert(u"", entries);
        const auto suggestion = Engine::decide(engine.analyse(u"", entries), entries, {});
        expect(suggestion && std::u32string(suggestion->text.begin(), suggestion->text.end()) == text, "a missing symbol");
    }
}

// So do the other characters of the readings as they were typed.
void test_same(const EngineOptions& options, Engine& plain, const std::vector<Golden>& answers) {
    auto with = options;
    with.same = 5;
    Engine engine(with);
    double largest = 0;
    std::size_t other = 0;
    for (const auto& item : answers) {
        const auto context = utf8::utf8to16(item.context);
        const auto entries = make_entries(item.readings, item.shown);
        auto all = engine.analyse(context, entries);
        expect(std::ranges::count(all, Similarity::Same, &Hypothesis::kind) <= 5, "places for other characters");
        for (const auto& hypothesis : all) {
            if (hypothesis.kind != Similarity::Same) continue;
            const auto& entry = entries[hypothesis.index];
            expect(hypothesis.reading == entry.reading && hypothesis.text[hypothesis.index] != entry.shown,
                   "only the character is another one");
        }
        std::erase_if(all, [](const Hypothesis& hypothesis) { return hypothesis.kind == Similarity::Same; });
        const double difference = largest_difference(all, plain.analyse(context, entries));
        // Other rows in the batch can tip a near tie.
        if (std::isinf(difference)) ++other;
        else largest = std::max(largest, difference);
    }
    print("same: the others differ by at most {:.3f}, {} near ties\n", largest, other);
    expect(tolerance(engine).few(other, 4 * answers.size()), "other characters leave the choice of the others alone");
    expect(largest <= tolerance(engine).largest, "other characters leave the other hypotheses alone");

    const std::vector<std::u16string> typed{u"ㄅㄠˋ", u"ㄇㄧㄥˊ", u"ㄈㄟˋ", u"ㄩㄥˋ", u"ㄧ ",
                                            u"ㄌㄩˋ", u"ㄧˇ", u"ㄒㄧㄢˋ", u"ㄐㄧㄣ ", u"ㄓ ", u"ㄈㄨˋ"};
    std::vector<Entry> entries;
    for (const auto& reading : typed) entries.push_back({false, 0, reading});
    engine.convert(u"", entries);
    std::u32string shown;
    for (const auto& entry : entries) shown.push_back(entry.shown);
    expect(shown == U"報名費用依律以現金支付", "the input method still gets this one wrong");
    const auto suggestion = Engine::decide(engine.analyse(u"", entries), entries, {});
    expect(suggestion && suggestion->index == 4 && suggestion->reading == u"ㄧ " &&
               std::u32string(suggestion->text.begin(), suggestion->text.end()) == U"報名費用一律以現金支付",
           "the other character");

    // A symbol of its own is no character that could have been meant.
    for (const auto* context : {u"", u"晚餐吃什麼？"}) {
        std::vector<Entry> tasty{{false, 0, u"ㄏㄠˇ"}, {false, 0, u"ㄘ "}};
        engine.convert(context, tasty);
        const auto found = engine.analyse(context, tasty);
        for (const auto& hypothesis : found)
            expect(hypothesis.text[1] < U'\u3105' || hypothesis.text[1] > U'\u3129', "a symbol instead of a character");
        const auto better = Engine::decide(found, tasty, {});
        expect(better && better->reading == u"ㄔ " && better->character == U'吃', "好吃");
    }

    // Next to fixed text, in the longest request and over several batches.
    const Entry wo{false, U'我', u"ㄨㄛˇ"}, mei{false, U'妹', u"ㄇㄟˋ"}, you{false, U'有', u"ㄧㄡˇ"};
    const auto characters = [&](const std::u16string& context, const std::vector<Entry>& request) {
        auto found = engine.analyse(context, request);
        std::erase_if(found, [](const Hypothesis& hypothesis) { return hypothesis.kind != Similarity::Same; });
        for (const auto& hypothesis : found) {
            expect(hypothesis.reading == request[hypothesis.index].reading, "the reading of its own place");
            for (std::size_t index = 0; index < request.size(); ++index)
                expect(!request[index].fixed || hypothesis.text[index] == request[index].shown, "fixed text stays");
        }
        return found;
    };
    const auto single = characters(u"", {{true, U'我', u""}, mei, {true, U'有', u""}, {true, U'錢', u""}});
    expect(!single.empty() && std::ranges::all_of(single, [](const auto& hypothesis) { return hypothesis.index == 1; }),
           "another character of the only syllable");
    std::vector<Entry> longest;
    while (longest.size() < maximum_entries) longest.insert(longest.end(), {wo, mei, you, {false, U'錢', u"ㄑㄧㄢˊ"}});
    std::vector<Entry> bytes(maximum_entries - 24, Entry{true, U'\U0002F9F4', u""});
    for (std::size_t index = 0; index < bytes.size(); ++index) bytes[index].shown += static_cast<char32_t>(index);
    while (bytes.size() < maximum_entries) bytes.push_back(bytes.size() % 2 ? mei : you);
    for (const auto& request : {longest, bytes}) {
        const auto found = characters(std::u16string(2048, u'我'), request);
        expect(found.size() == 5, "all places for other characters");
        for (const auto& hypothesis : found)
            expect(hypothesis.index >= maximum_entries - 24, "only the last syllables get other characters");
    }

    // Not what the model would show: the user or a name chose it.
    entries[4].shown = U'伊';
    for (const auto& hypothesis : engine.analyse(u"", entries))
        expect(hypothesis.kind != Similarity::Same || hypothesis.index != 4, "a chosen character is left alone");
}

// The cache is as good as new after something went wrong in the middle.
void test_failures(const EngineOptions& options) {
    constexpr TokenRange output{32, 13399};
    LlamaRunner runner(options, 32768, output, 4);
    const std::vector<int> prefix{1, 3272, 381, 2217, 10169, 4935};
    const std::vector<Row> rows{{{10821, 4132, 11533}, {0, 2}}, {{10821, 4132, 381}, {2}}, {{10821, 900}, {1}},
                                {{4132}, {0}}, {{4132, 4132}, {0, 1}}};
    const auto evaluate = [&] {
        std::vector<float> result;
        runner.share(prefix);
        std::size_t last = 0;
        runner.run(rows, [&](std::size_t row, std::size_t, std::span<const float> logits) {
            expect(row >= last && logits.size() == output.count, "order and size of the outputs");
            last = row;
            result.insert(result.end(), {logits.front(), logits[1000], logits.back()});
        });
        return result;
    };
    const auto expected = evaluate();
    expect(expected.size() == 7 * 3, "number of outputs");
    const auto fails = [&](const std::vector<Row>& bad, const LlamaRunner::Visitor& visit) {
        try {
            runner.run(bad, visit);
        } catch (const std::exception&) {
            const auto again = evaluate();
            double largest = again.size() == expected.size() ? 0 : INFINITY;
            for (std::size_t index = 0; index < again.size() && index < expected.size(); ++index)
                largest = std::max<double>(largest, std::abs(again[index] - expected[index]));
            return largest == 0;
        }
        return false;
    };
    const LlamaRunner::Visitor ignore = [](std::size_t, std::size_t, std::span<const float>) {};
    expect(fails(rows, [](std::size_t row, std::size_t, std::span<const float>) {
               if (row == 1) throw std::runtime_error("visitor");
           }), "visitor that throws");
    expect(fails({{std::vector<int>(5000, 900), {0}}}, ignore), "row longer than a batch");
    expect(fails({{{40000}, {0}}}, ignore), "token outside the vocabulary");
    expect(fails({{{900}, {1}}}, ignore), "output outside the row");
    print("failures: done\n");
}

// After preparing, no batch of any size has to wait for a compiler.
void test_pipelines(const EngineOptions& options) {
    if (options.cpu_only) return;
    LlamaRunner runner(options, 32768, {32, 13399}, 25);
    runner.prepare();
    std::size_t missing = 0;
    for (const std::uint32_t tokens : {1, 2, 3, 5, 7, 9, 13, 21, 31, 33, 47, 65, 100, 127, 129, 200, 300, 441, 513, 777,
                                       1025, 1300, 1626, 2047, 2048}) {
        for (std::uint32_t outputs = 1; outputs <= std::min(tokens, 320u); outputs = outputs * 3 / 2 + 1)
            missing += runner.missing_pipelines(tokens, outputs);
    }
    expect(missing == 0, std::format("{} pipelines were not prepared", missing));
    print("pipelines: {} missing\n", missing);
}

// Sentences with typing mistakes, one after the other, as long as needed.
struct Corpus {
    std::vector<std::string> readings;
    std::u16string text;

    explicit Corpus(const std::vector<Golden>& golden) {
        for (const auto& item : golden) {
            readings.insert(readings.end(), item.readings.begin(), item.readings.end());
            text += utf8::utf8to16(item.shown) + u"，";
        }
    }
    std::vector<Entry> entries(std::size_t start, std::size_t count) const {
        std::vector<Entry> result;
        for (std::size_t index = 0; index < count; ++index)
            result.push_back({false, 0, frontend_reading(readings.at((start + index) % readings.size()))});
        return result;
    }
    std::u16string context(std::size_t start, std::size_t length) const { return text.substr(start, length); }
};

void measure_latency(Engine& engine, const std::vector<Golden>& golden) {
    const Corpus corpus(golden);
    const std::size_t repeats = engine.device().gpu ? 40 : 12;
    print("entries context prefix   median    worst ms\n");
    for (const std::size_t context_length : {0, 500}) {
        for (const bool known : {true, false}) {
            if (context_length == 0 && !known) continue;
            for (const std::size_t count : {4, 10, 20, 40, 64}) {
                Distribution times;
                for (std::size_t repeat = 0; repeat < repeats; ++repeat) {
                    auto entries = corpus.entries(repeat * 37 + count, count);
                    const auto context = corpus.context(repeat % 7, context_length);
                    engine.convert(context, entries);
                    if (!known) engine.convert(u"別的文字", entries);
                    const auto start = Clock::now();
                    engine.analyse(context, entries);
                    times.add(milliseconds_since(start));
                }
                print("{:7} {:7} {:6} {:8.1f} {:8.1f}\n", count, context_length, known ? "known" : "new", times.at(0.5),
                      times.at(1));
            }
        }
    }
    // Somebody who types leaves the device idle between two requests.
    print("10 entries after a pause of\n");
    for (const auto& [pause, count] : {std::pair(500, 10), std::pair(2000, 8), std::pair(10000, 5), std::pair(30000, 3)}) {
        Distribution times;
        for (int repeat = 0; repeat < count; ++repeat) {
            auto entries = corpus.entries(static_cast<std::size_t>(repeat) * 37, 10);
            const auto context = corpus.context(static_cast<std::size_t>(repeat) % 7, 100);
            engine.convert(context, entries);
            Sleep(static_cast<DWORD>(pause));
            const auto start = Clock::now();
            engine.analyse(context, entries);
            times.add(milliseconds_since(start));
        }
        print("{:5} ms {:16.1f} {:8.1f}\n", pause, times.at(0.5), times.at(1));
    }
}

// The persistent cache has everything that warm_up() and any request need. Run
// it twice: the second start must find nothing to add to the cache. The times
// are only printed, as they depend on what else the machine is doing.
void test_start(EngineOptions options, const std::filesystem::path& cache) {
    options.pipeline_cache = cache;
    const auto cached = [&] {
        std::map<std::string, std::string> files;
        if (!std::filesystem::exists(cache)) return files;
        for (const auto& file : std::filesystem::directory_iterator(cache))
            files.emplace(file.path().filename().string(), read_file(file.path()));
        return files;
    };
    const auto before = cached();
    const bool warm = !before.empty();
    const Corpus corpus(load_answers(std::filesystem::path(TYPO_TEST_REFERENCE)));
    std::map<std::string, std::string> saved;
    {
        auto start = Clock::now();
        Engine engine(options);
        const double load = milliseconds_since(start);
        start = Clock::now();
        engine.warm_up();
        const double warm_up = milliseconds_since(start);
        print("{} start on {}: loaded in {:.0f} ms, warmed up in {:.0f} ms\n", warm ? "warm" : "cold",
              engine.device().name, load, warm_up);
        saved = cached();
        expect(!warm || saved == before, "the second start compiled nothing");
        expect(engine.device().gpu != saved.empty(), "the pipeline cache was saved");
        print("first requests:");
        for (const std::size_t count : {7, 3, 40, 13, 1, 64, 24, 5, 31, 2}) {
            auto entries = make_entries(std::vector<std::string>(count, "ㄇㄟˋ"),
                                        utf8::utf32to8(std::u32string(count, U'妹')));
            const auto context = corpus.context(count, count * 5 % 200);
            start = Clock::now();
            engine.analyse(context, entries);
            print(" {}={:.1f}", count, milliseconds_since(start));
        }
        print(" ms\n");
    }
    for (const auto& [name, content] : saved) print("cache {}: {} bytes\n", name, content.size());
    expect(cached() == saved, "requests did not need further pipelines");
}

std::filesystem::path program_directory() {
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
    return std::filesystem::path(path).parent_path();
}

int run(const std::vector<std::filesystem::path>& arguments) {
    if (arguments.size() != 4) {
        print("usage: see the top of engine_tests.cpp\n");
        return 2;
    }
    const auto mode = arguments[0].string();
    EngineOptions options;
    options.model = arguments[1];
    options.tables = arguments[2];
    options.libraries = program_directory();
    options.cpu_only = mode.ends_with("cpu");
    if (mode == "start") {
        test_start(options, arguments[3]);
        return failures == 0 ? 0 : 1;
    }
    if (!mode.starts_with("latency")) options.slips = options.same = 0;  // as in the reference answers
    const auto start = Clock::now();
    Engine engine(options);
    print("{} ({}) loaded in {:.0f} ms\n", engine.device().name, engine.device().id, milliseconds_since(start));
    expect(engine.device().gpu != options.cpu_only, "the requested kind of device");
    if (mode.starts_with("latency")) {
        const auto warming = Clock::now();
        engine.warm_up();
        print("warmed up in {:.0f} ms\n", milliseconds_since(warming));
        measure_latency(engine, load_answers(arguments[3] / "golden.jsonl"));
        return 0;
    }
    test_decide();
    test_similar(engine, arguments[3]);
    test_reference(engine, "golden", load_answers(arguments[3] / "golden.jsonl"), true);
    test_reference(engine, "literals", load_answers(std::filesystem::path(TYPO_TEST_REFERENCE)), false);
    test_slips(options, engine, load_answers(arguments[3] / "golden.jsonl"));
    test_same(options, engine, load_answers(arguments[3] / "golden.jsonl"));
    test_cache(options, engine);
    test_limits(engine);
    test_failures(options);
    test_pipelines(options);
    return failures == 0 ? 0 : 1;
}

}  // namespace

int wmain(int count, wchar_t** values) {
    SetConsoleOutputCP(CP_UTF8);
    try {
        return run({values + 1, values + count});
    } catch (const std::exception& error) {
        print("FAILED: {}\n", error.what());
        return 1;
    }
}
