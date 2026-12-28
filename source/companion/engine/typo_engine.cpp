#include "typo_engine.hpp"

#include "llama_runner.hpp"
#include "readings.hpp"

#include <engine/tokenizer.hpp>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace llavon::typo {
namespace {

using ime::core::internal::PaddingEntry;
using ime::core::internal::Tokenizer;

constexpr int mask_token = 10;
constexpr int separator_token = 5;  // the composition ends at a word boundary
constexpr auto none = std::numeric_limits<std::size_t>::max();

// A hypothesis rarely changes more than two or three other characters. What is
// left after this many corrections is scored as it is.
constexpr int maximum_rounds = 8;

// How far, in nats, the input method and this program may disagree about a
// character just because they run on different devices.
constexpr float device_noise = 1.0f;

// One position of the composition, or a run of fixed text in one piece.
struct Unit {
    std::size_t entry = 0;             // the first one it covers
    const Reading* reading = nullptr;  // nothing for fixed text
    std::vector<int> composition;
    std::vector<int> answer;  // a reading always has one answer token
};

// One way to read the composition, being converted.
struct Conversion {
    std::size_t changed = none;        // the unit that is read differently
    const Reading* reading = nullptr;  // and how
    std::vector<int> characters;       // an output token per unit; unused for fixed text
    std::size_t verified = 0;          // units before this are what the model wants
    bool pinned = false;               // the changed unit keeps its character
    bool finished = false;

    const Reading* reading_of(const std::vector<Unit>& units, std::size_t unit) const {
        return unit == changed ? reading : units[unit].reading;
    }
};

// A character that is shown although the model wants another one. Something
// that this program does not know chose it: a custom name, learned
// preferences, a tuned model.
struct Override {
    int wanted = -1;     // none when negative
    bool clear = false;  // more than the two devices could differ by

    // Whether the shown character stays when a conversion wants this one.
    bool holds(int token) const { return wanted >= 0 && (clear || token == wanted); }
};

struct Candidate {
    std::size_t unit = 0;
    std::size_t neighbour = 0;  // none for another character of the same reading
    int character = 0;
    float margin = 0;
};

// Added to Thresholds::same for one character instead of another. Much of what
// the model learnt from has 的 where 地 or 得 belongs, so it is less sure of
// these than of others. All margins of such a pair are shifted, also those of
// the sentences where 的 is right, which stay below -0.7 with few exceptions.
float same_extra(char32_t shown, char32_t meant) {
    struct Pair {
        char32_t shown;
        char32_t meant;
        float extra;
    };
    static constexpr Pair pairs[] = {{U'的', U'地', -3.0f}, {U'的', U'得', -3.0f}, {U'在', U'再', -1.5f}};
    for (const auto& pair : pairs) {
        if (pair.shown == shown && pair.meant == meant) return pair.extra;
    }
    return 0;
}

PaddingEntry fixed_entry(char32_t character) {
    return {true, valid_scalar(character) ? character : U'\uFFFD', {}};
}

// Unpaired surrogates would make the tokenizer throw. The tokenizer itself
// keeps fewer characters than maximum_context.
std::u16string clean_context(std::u16string_view text) {
    if (text.size() > maximum_context) text.remove_prefix(text.size() - maximum_context);
    std::u16string result(text);
    for (std::size_t index = 0; index < result.size(); ++index) {
        const char16_t unit = result[index];
        if (unit < 0xD800 || unit > 0xDFFF) continue;
        const bool pair = unit < 0xDC00 && index + 1 < result.size() && result[index + 1] >= 0xDC00 &&
                          result[index + 1] <= 0xDFFF;
        if (pair) ++index;
        else result[index] = u'\uFFFD';
    }
    return result;
}

float checked(float logit) {
    if (!std::isfinite(logit)) throw std::runtime_error("the model returned a logit that is not finite");
    return logit;
}

double log_sum_exp(std::span<const float> values) {
    const float maximum = checked(*std::ranges::max_element(values));
    double sum = 0;
    for (const float value : values) sum += std::exp(value - maximum);
    if (!std::isfinite(sum)) throw std::runtime_error("the model returned a logit that is not a number");
    return maximum + std::log(sum);
}

}  // namespace

struct Engine::Impl {
    EngineOptions options;
    Tokenizer tokenizer;
    Readings readings;
    TokenRange output;
    LlamaRunner runner;
    int last_context_token = 0;  // starts every row; see share()

    explicit Impl(const EngineOptions& given)
        : options(sanitised(given)),
          tokenizer(options.tables),
          readings(options.tables, tokenizer),
          output{tokenizer.output_range().first, tokenizer.output_range().count},
          runner(options, tokenizer.vocabulary_size(), output,
                 static_cast<std::size_t>(std::max(options.maximum_checked + 1,
                                                   options.hypotheses + options.slips + options.same + 1))) {}

    static EngineOptions sanitised(EngineOptions options) {
        if (!std::filesystem::is_directory(options.tables) || !std::filesystem::is_directory(options.libraries))
            throw std::runtime_error("the tables or libraries directory does not exist");
        options.cpu_threads = std::clamp(options.cpu_threads, 1, 64);
        options.hypotheses = std::clamp(options.hypotheses, 1, 16);
        options.slips = std::clamp(options.slips, 0, 16);
        options.same = std::clamp(options.same, 0, 16);
        options.maximum_checked = std::clamp(options.maximum_checked, 1, static_cast<int>(maximum_entries));
        options.maximum_context_tokens = std::clamp(options.maximum_context_tokens, 0, 2048);
        return options;
    }

    float logit(std::span<const float> logits, int token) const {
        if (!output.contains(token)) throw std::logic_error("not an output token");
        return checked(logits[static_cast<std::size_t>(token) - output.first]);
    }
    double log_probability(std::span<const float> logits, const Reading& reading) const {
        std::vector<float> values;
        values.reserve(reading.characters.size());
        for (const auto& character : reading.characters) values.push_back(logit(logits, character.token));
        return log_sum_exp(values);
    }
    int best_character(std::span<const float> logits, const Reading& reading) const {
        int best = -1;
        float best_logit = 0;
        for (const auto& character : reading.characters) {
            const float value = logit(logits, character.token);
            // Equal ones are ordered like in the input method.
            if (best >= 0 && (value < best_logit || (value == best_logit && character.token > best))) continue;
            best = character.token;
            best_logit = value;
        }
        return best;
    }

    // The reading of an entry that the model could have converted to what is shown.
    const Reading* checkable(const Entry& entry) const {
        if (entry.fixed || tokenizer.map_char(entry.shown) < 0) return nullptr;
        return readings.find(entry.reading);
    }

    // Everything that is not checkable becomes fixed text.
    std::vector<Unit> encode(const std::vector<Entry>& entries) const {
        std::vector<PaddingEntry> padding;
        padding.reserve(entries.size());
        for (const auto& entry : entries) {
            if (const auto* reading = checkable(entry)) padding.push_back({false, 0, reading->text});
            else padding.push_back(fixed_entry(entry.shown));
        }
        auto plan = tokenizer.encode_composition(padding);
        std::vector<Unit> units;
        units.reserve(plan.units.size());
        for (auto& part : plan.units) {
            Unit unit;
            unit.entry = part.source_begin;
            if (part.is_reading) {
                unit.reading = checkable(entries[part.source_begin]);
                unit.answer = {tokenizer.map_char(entries[part.source_begin].shown)};
            } else {
                unit.answer = part.tokens;
            }
            unit.composition = std::move(part.tokens);
            units.push_back(std::move(unit));
        }
        return units;
    }

    // Leaves out the last token of the prefix: the prediction after it is
    // needed as well, and only a token in the batch gives one.
    void share(const std::u16string& context) {
        auto tokens = tokenizer.tokenize_context(clean_context(context));
        const auto limit = static_cast<std::size_t>(options.maximum_context_tokens);
        if (tokens.size() > limit) tokens.erase(tokens.begin(), tokens.end() - static_cast<std::ptrdiff_t>(limit));
        tokens.insert(tokens.begin(), Tokenizer::bos_token_id());
        last_context_token = tokens.back();
        tokens.pop_back();
        runner.share(tokens);
    }

    // Up to the separator, whose prediction is the first character.
    Row prompt(const std::vector<Unit>& units, std::size_t changed, int token) const {
        Row row;
        row.tokens = {last_context_token, Tokenizer::composition_token_id()};
        for (std::size_t unit = 0; unit < units.size(); ++unit) {
            if (unit == changed) row.tokens.push_back(token);
            else row.tokens.insert(row.tokens.end(), units[unit].composition.begin(), units[unit].composition.end());
        }
        row.tokens.push_back(separator_token);
        return row;
    }

    // The other characters that the reading of a unit could have become.
    void add_same(std::vector<Candidate>& candidates, std::size_t unit, const Unit& what,
                  std::span<const float> logits) const {
        const int shown = what.answer.front();
        const float value = logit(logits, shown);
        // Something else chose this character; see Override.
        if (logit(logits, best_character(logits, *what.reading)) - value > device_noise) return;
        for (const auto& character : what.reading->characters) {
            // The table also has symbols, such as ㄘ next to 疵 and 雌.
            if (character.token == shown || (character.value >= U'\u3105' && character.value <= U'\u3129')) continue;
            candidates.push_back({unit, none, character.token, logit(logits, character.token) - value});
        }
    }

    std::vector<Candidate> find_candidates(const std::vector<Unit>& units) {
        std::vector<std::size_t> checked_units;
        for (std::size_t unit = 0; unit < units.size(); ++unit) {
            if (units[unit].reading) checked_units.push_back(unit);
        }
        const auto limit = static_cast<std::size_t>(options.maximum_checked);
        if (checked_units.size() > limit)
            checked_units.erase(checked_units.begin(), checked_units.end() - static_cast<std::ptrdiff_t>(limit));
        const auto spoken = checked_units;
        std::erase_if(checked_units, [&](std::size_t unit) { return units[unit].reading->neighbours.empty(); });

        std::vector<Row> rows;
        rows.reserve(checked_units.size() + 1);
        for (const auto checked_unit : checked_units) {
            auto row = prompt(units, checked_unit, mask_token);
            for (std::size_t unit = 0; unit < checked_unit; ++unit)
                row.tokens.insert(row.tokens.end(), units[unit].answer.begin(), units[unit].answer.end());
            row.outputs = {row.tokens.size() - 1};
            rows.push_back(std::move(row));
        }
        // What is shown, for the other characters of each reading.
        if (options.same > 0) {
            auto row = prompt(units, none, 0);
            for (std::size_t unit = 0, next = 0; unit < units.size(); ++unit) {
                if (next < spoken.size() && spoken[next] == unit) {
                    row.outputs.push_back(row.tokens.size() - 1);
                    ++next;
                }
                row.tokens.insert(row.tokens.end(), units[unit].answer.begin(), units[unit].answer.end());
            }
            row.tokens.resize(row.outputs.back() + 1);
            rows.push_back(std::move(row));
        }
        std::vector<Candidate> candidates;
        std::vector<Candidate> same;
        runner.run(rows, [&](std::size_t row, std::size_t index, std::span<const float> logits) {
            if (row == checked_units.size()) {
                add_same(same, spoken[index], units[spoken[index]], logits);
                return;
            }
            const auto& reading = *units[checked_units[row]].reading;
            const double typed = log_probability(logits, reading);
            for (std::size_t neighbour = 0; neighbour < reading.neighbours.size(); ++neighbour) {
                const auto& other = *reading.neighbours[neighbour];
                if (other.symbol_only()) continue;
                candidates.push_back({checked_units[row], neighbour, best_character(logits, other),
                                      static_cast<float>(log_probability(logits, other) - typed)});
            }
        });
        // Stable: later positions do not win over equal earlier ones, nor
        // rarer kinds of mistakes over commoner ones.
        std::ranges::stable_sort(candidates, std::ranges::greater{}, &Candidate::margin);
        // Separate places, so that the many slips do not push out the others.
        int others = options.hypotheses;
        int slips = options.slips;
        std::vector<Candidate> chosen;
        for (const auto& candidate : candidates) {
            const auto kind = units[candidate.unit].reading->similar[candidate.neighbour].kind;
            if ((kind == Similarity::Slip ? slips : others)-- > 0) chosen.push_back(candidate);
        }
        std::ranges::stable_sort(same, std::ranges::greater{}, &Candidate::margin);
        same.resize(std::min(same.size(), static_cast<std::size_t>(options.same)));
        chosen.insert(chosen.end(), same.begin(), same.end());
        return chosen;
    }

    // Converts like the input method does: the most likely character of each
    // reading, from left to right. The characters that are already there serve
    // as a guess that is verified in one batch; the first wrong one is
    // corrected and the rest verified again.
    // With `overrides` the first conversion is what is shown. It is not changed
    // but compared with what the model wants, and the others respect that.
    void convert(const std::vector<Unit>& units, std::span<Conversion> conversions, std::vector<Override>* overrides,
                 int rounds) {
        while (rounds-- > 0) {
            std::vector<Row> rows;
            std::vector<Conversion*> converted;
            std::vector<std::vector<std::size_t>> predicted;  // units, parallel to the outputs
            for (auto& conversion : conversions) {
                if (conversion.finished) continue;
                auto row = prompt(units, conversion.changed, conversion.reading ? conversion.reading->syllable : 0);
                auto& places = predicted.emplace_back();
                for (std::size_t unit = 0; unit < units.size(); ++unit) {
                    if (!units[unit].reading) {
                        row.tokens.insert(row.tokens.end(), units[unit].answer.begin(), units[unit].answer.end());
                        continue;
                    }
                    if (unit >= conversion.verified) {
                        row.outputs.push_back(row.tokens.size() - 1);
                        places.push_back(unit);
                    }
                    row.tokens.push_back(conversion.characters[unit]);
                }
                if (row.outputs.empty()) {
                    conversion.finished = true;
                    predicted.pop_back();
                    continue;
                }
                // Nothing after the last prediction matters.
                row.tokens.resize(row.outputs.back() + 1);
                rows.push_back(std::move(row));
                converted.push_back(&conversion);
                conversion.finished = true;  // until a wrong character is found
            }
            if (rows.empty()) return;
            runner.run(rows, [&](std::size_t row, std::size_t index, std::span<const float> logits) {
                auto& conversion = *converted[row];
                if (!conversion.finished) return;  // predicted from a wrong character
                const auto unit = predicted[row][index];
                if (conversion.pinned && unit == conversion.changed) return;
                const int character = best_character(logits, *conversion.reading_of(units, unit));
                if (character == conversion.characters[unit]) return;
                if (overrides) {
                    auto& override = (*overrides)[unit];
                    if (&conversion == &conversions.front()) {
                        override.wanted = character;
                        override.clear =
                            logit(logits, character) - logit(logits, conversion.characters[unit]) > device_noise;
                        return;
                    }
                    if (unit != conversion.changed && override.holds(character)) return;
                }
                conversion.characters[unit] = character;
                conversion.verified = unit + 1;
                conversion.finished = false;
            });
        }
    }

    std::vector<int> answer(const std::vector<Unit>& units, const Conversion& conversion) const {
        std::vector<int> tokens;
        for (std::size_t unit = 0; unit < units.size(); ++unit) {
            if (units[unit].reading) tokens.push_back(conversion.characters[unit]);
            else tokens.insert(tokens.end(), units[unit].answer.begin(), units[unit].answer.end());
        }
        return tokens;
    }

    // How much likelier each of the other texts is than the first one. All
    // have the same tokens apart from single characters, and what comes before
    // the first difference cancels out.
    std::vector<float> compare_texts(const std::vector<std::vector<int>>& texts) {
        const auto& shown = texts.front();
        std::vector<std::size_t> differs(texts.size(), shown.size());
        for (std::size_t text = 1; text < texts.size(); ++text) {
            differs[text] =
                static_cast<std::size_t>(std::ranges::mismatch(shown, texts[text]).in1 - shown.begin());
        }
        differs.front() = std::ranges::min(differs);

        std::vector<Row> rows;
        std::vector<std::size_t> scored;  // texts, parallel to rows
        for (std::size_t text = 0; text < texts.size(); ++text) {
            Row row;
            for (std::size_t place = differs[text]; place < shown.size(); ++place) {
                if (output.contains(texts[text][place])) row.outputs.push_back(place);
            }
            if (row.outputs.empty()) continue;
            row.tokens = {last_context_token};
            row.tokens.insert(row.tokens.end(), texts[text].begin(),
                              texts[text].begin() + static_cast<std::ptrdiff_t>(row.outputs.back()));
            rows.push_back(std::move(row));
            scored.push_back(text);
        }
        // Per token of the shown text; only the sums are needed for the others.
        std::vector<double> expected(shown.size(), 0);
        std::vector<double> sums(texts.size(), 0);
        runner.run(rows, [&](std::size_t row, std::size_t index, std::span<const float> logits) {
            const auto text = scored[row];
            const auto place = rows[row].outputs[index];
            const double score = logit(logits, texts[text][place]) - log_sum_exp(logits);
            if (text == 0) expected[place] = score;
            else sums[text] += score;
        });
        std::vector<float> margins(texts.size(), 0);
        for (std::size_t text = 1; text < texts.size(); ++text) {
            for (std::size_t place = differs[text]; place < shown.size(); ++place) sums[text] -= expected[place];
            margins[text] = static_cast<float>(sums[text]);
        }
        return margins;
    }

    std::vector<Hypothesis> analyse(const std::u16string& context, const std::vector<Entry>& entries) {
        if (entries.size() > maximum_entries) return {};
        const auto units = encode(entries);
        if (std::ranges::none_of(units, [](const Unit& unit) { return unit.reading != nullptr; })) return {};
        share(context);
        const auto candidates = find_candidates(units);
        if (candidates.empty()) return {};

        std::vector<Conversion> conversions(1);
        conversions.front().characters.resize(units.size());
        for (std::size_t unit = 0; unit < units.size(); ++unit) {
            if (units[unit].reading) conversions.front().characters[unit] = units[unit].answer.front();
        }
        for (const auto& candidate : candidates) {
            auto conversion = conversions.front();
            conversion.changed = candidate.unit;
            conversion.pinned = candidate.neighbour == none;
            conversion.reading = conversion.pinned ? units[candidate.unit].reading
                                                   : units[candidate.unit].reading->neighbours[candidate.neighbour];
            conversion.characters[candidate.unit] = candidate.character;
            conversions.push_back(std::move(conversion));
        }
        std::vector<Override> overrides(units.size());
        convert(units, conversions, &overrides, maximum_rounds);

        std::vector<std::vector<int>> texts;
        texts.reserve(conversions.size());
        for (const auto& conversion : conversions) texts.push_back(answer(units, conversion));
        const auto margins = compare_texts(texts);

        std::vector<Hypothesis> hypotheses;
        for (std::size_t index = 0; index < candidates.size(); ++index) {
            const auto& candidate = candidates[index];
            const auto& conversion = conversions[index + 1];
            Hypothesis hypothesis;
            hypothesis.index = static_cast<std::uint32_t>(units[candidate.unit].entry);
            if (conversion.pinned) {
                hypothesis.reading = conversion.reading->text;
                hypothesis.kind = Similarity::Same;
            } else {
                const auto& similar = units[candidate.unit].reading->similar[candidate.neighbour];
                hypothesis.reading = similar.reading;
                hypothesis.kind = similar.kind;
            }
            for (const auto& entry : entries) hypothesis.text.push_back(entry.shown);
            for (std::size_t unit = 0; unit < units.size(); ++unit) {
                if (!units[unit].reading || conversion.characters[unit] == units[unit].answer.front()) continue;
                hypothesis.text[units[unit].entry] =
                    value_of(*conversion.reading_of(units, unit), conversion.characters[unit]);
            }
            hypothesis.mask_margin = candidate.margin;
            hypothesis.text_margin = margins[index + 1];
            hypotheses.push_back(std::move(hypothesis));
        }
        // Two readings of one character give the same sentence; the simpler
        // mistake is the likelier one then.
        std::ranges::stable_sort(hypotheses, [&](const Hypothesis& left, const Hypothesis& right) {
            if (left.text_margin != right.text_margin) return left.text_margin > right.text_margin;
            if (left.kind != right.kind) return left.kind < right.kind;
            if (left.index != right.index) return left.index < right.index;
            if (left.text != right.text) return left.text < right.text;
            return commonness(left) < commonness(right);
        });
        return hypotheses;
    }

    // How usual a reading is for its character, best first: the character's
    // place in the reading's list, then the tone, as the first one is what is
    // left when no key for a tone was hit.
    std::pair<std::ptrdiff_t, int> commonness(const Hypothesis& hypothesis) const {
        const auto& characters = readings.find(hypothesis.reading)->characters;
        const auto place = std::ranges::find(characters, hypothesis.text[hypothesis.index], &Character::value);
        const char16_t tone = hypothesis.reading.back();
        return {place - characters.begin(), tone == u' ' ? 2 : tone == u'˙' ? 1 : 0};
    }

    static char32_t value_of(const Reading& reading, int token) {
        return std::ranges::find(reading.characters, token, &Character::token)->value;
    }

    void warm_up() {
        runner.prepare();
        // Real requests as well: they also make the driver and llama allocate
        // what they allocate on first use, the largest one all of it.
        const std::vector<Entry> sentence{
            {false, U'我', u"ㄨㄛˇ"}, {false, U'妹', u"ㄇㄟˋ"}, {false, U'有', u"ㄧㄡˇ"}, {false, U'錢', u"ㄑㄧㄢˊ"}};
        const auto request = [&](std::size_t size, std::size_t context) {
            std::vector<Entry> entries;
            for (std::size_t index = 0; index < size; ++index) entries.push_back(sentence[index % sentence.size()]);
            analyse(std::u16string(context, u'我'), entries);
        };
        if (device().gpu) {
            for (const std::size_t context : {0, 1, 20, 500}) {
                for (const std::size_t size : {64, 24, 12, 6, 3}) request(size, context);
            }
        } else {
            request(10, 20);  // the CPU only has to touch the weights once
        }
        runner.share({});
        runner.save_pipelines();
    }
    const Device& device() const noexcept { return runner.device(); }

    void fill_in(const std::u16string& context, std::vector<Entry>& entries) {
        if (entries.empty()) return;
        if (entries.size() > maximum_entries) throw std::invalid_argument("too many entries");
        for (auto& entry : entries) {
            if (entry.fixed) continue;
            const auto* reading = readings.find(entry.reading);
            if (!reading) throw std::invalid_argument("a reading is not in the table");
            entry.shown = reading->characters.front().value;
        }
        const auto units = encode(entries);
        std::vector<Conversion> conversions(1);
        conversions.front().characters.resize(units.size());
        for (std::size_t unit = 0; unit < units.size(); ++unit) {
            if (units[unit].reading) conversions.front().characters[unit] = units[unit].answer.front();
        }
        share(context);
        convert(units, conversions, nullptr, static_cast<int>(units.size()) + 1);
        for (std::size_t unit = 0; unit < units.size(); ++unit) {
            if (!units[unit].reading) continue;
            entries[units[unit].entry].shown = value_of(*units[unit].reading, conversions.front().characters[unit]);
        }
    }
};

Engine::Engine(EngineOptions options) : impl_(std::make_unique<Impl>(options)) {}
Engine::~Engine() = default;

const Device& Engine::device() const noexcept { return impl_->device(); }

void Engine::warm_up() { impl_->warm_up(); }

std::vector<Hypothesis> Engine::analyse(const std::u16string& context, const std::vector<Entry>& entries) {
    return impl_->analyse(context, entries);
}

std::optional<Suggestion> Engine::decide(const std::vector<Hypothesis>& hypotheses, const std::vector<Entry>& entries,
                                         const Thresholds& thresholds) {
    const Hypothesis* best = nullptr;
    float best_spare = 0;
    for (const auto& hypothesis : hypotheses) {
        if (hypothesis.index >= entries.size() || hypothesis.text.size() != entries.size()) continue;
        // Another reading of the same character can only have changed
        // something else, which would be a puzzling thing to suggest.
        if (hypothesis.text[hypothesis.index] == entries[hypothesis.index].shown) continue;
        const auto after = static_cast<std::int64_t>(entries.size()) - hypothesis.index - 1;
        const bool same = hypothesis.kind == Similarity::Same;
        const float usual =
            same ? thresholds.same + same_extra(entries[hypothesis.index].shown, hypothesis.text[hypothesis.index])
                 : thresholds.margin;
        const float extra = (after < thresholds.tail ? thresholds.tail_extra : 0.0f) +
                            (hypothesis.kind == Similarity::Slip ? thresholds.slip_extra : 0.0f);
        // The clearest case wins. Mistyped or not is asked differently, so
        // the margins do not compare; what is asked on top does not count.
        const float spare = hypothesis.text_margin - usual;
        if (!(spare >= extra) || (best && spare <= best_spare)) continue;
        best = &hypothesis;
        best_spare = spare;
    }
    if (!best) return std::nullopt;
    Suggestion suggestion{best->index, best->reading, best->text[best->index], best->text, best->text_margin};
    if (!valid(suggestion)) return std::nullopt;
    return suggestion;
}

void Engine::convert(const std::u16string& context, std::vector<Entry>& entries) {
    impl_->fill_in(context, entries);
}

const std::vector<Similar>& Engine::similar(const std::u16string& reading) const {
    static const std::vector<Similar> unknown;
    const auto* found = impl_->readings.find(reading);
    return found ? found->similar : unknown;
}

}  // namespace llavon::typo
