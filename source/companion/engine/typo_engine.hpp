#pragma once

// Finds the one syllable of a composition that was probably mistyped as a
// similar one, using the same model the input method converts with.
// Not thread-safe: one caller at a time.

#include <llavon-ipc/typo_protocol.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace llavon::typo {

enum class Similarity : std::uint8_t {
    Tone,   // same syllable, other tone
    Sound,  // commonly confused sounds (zh/z, n/ng, n/l, f/h ...)
    Key,    // a neighbouring key was hit
    Slip,   // a symbol is missing or one too many
    Same,   // typed right, but another character of that reading was meant
};

struct Similar {
    // In the frontend's spelling: the first tone is a trailing U+0020.
    std::u16string reading;
    Similarity kind = Similarity::Tone;
};

struct Hypothesis {
    std::uint32_t index = 0;
    std::u16string reading;
    Similarity kind = Similarity::Tone;
    // The whole composition converted again with that reading.
    std::vector<char32_t> text;
    // log P(a character of the new reading) - log P(one of the typed reading)
    // at that position when the model is not told the syllable. For
    // Similarity::Same log P(new character) - log P(shown one) when it is.
    float mask_margin = 0;
    // log P(new text) - log P(shown text) as plain text after the context.
    float text_margin = 0;
};

struct Device {
    std::string name;
    std::string id;  // PCI address; empty for the CPU
    bool gpu = false;
};

struct EngineOptions {
    std::filesystem::path model;
    std::filesystem::path tables;
    // Where ggml-*.dll live; nothing is ever loaded from the search path.
    std::filesystem::path libraries;
    // Empty: no persistent Vulkan pipeline cache.
    std::filesystem::path pipeline_cache;
    // The largest discrete GPU when false. Integrated GPUs are never used:
    // they are far slower than the CPU here.
    bool cpu_only = false;
    int cpu_threads = 8;
    int hypotheses = 4;
    int slips = 2;                   // the same for Similarity::Slip, which has its own places
    int same = 5;                    // and for Similarity::Same
    int maximum_checked = 24;        // syllables hypothesised, counted from the end
    int maximum_context_tokens = 512;
};

struct Thresholds {
    // Smallest text_margin worth telling the user about.
    float margin = 6.0f;
    // Added for Similarity::Slip, which counts as a rarer mistake.
    float slip_extra = 2.0f;
    // Instead of margin for Similarity::Same: nothing was typed wrong, so the
    // text alone has to say less. See also same_extra() in typo_engine.cpp.
    float same = 2.5f;
    // Added for the last `tail` positions, whose right context is still missing.
    float tail_extra = 0.0f;
    int tail = 0;
};

class Engine {
public:
    // Throws std::runtime_error when the model, tables or libraries do not fit.
    explicit Engine(EngineOptions options);
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    const Device& device() const noexcept;
    // Runs representative batches so that the first real check is fast.
    void warm_up();

    // Best text_margin first. Empty when nothing in the request can be
    // hypothesised. Throws only when the backend fails.
    std::vector<Hypothesis> analyse(const std::u16string& context, const std::vector<Entry>& entries);
    // The suggestion to show for these hypotheses, if any.
    static std::optional<Suggestion> decide(const std::vector<Hypothesis>& hypotheses,
                                            const std::vector<Entry>& entries, const Thresholds& thresholds);

    // What the input method itself would show for these readings: fills in
    // `shown` of every entry that is not fixed. For evaluation.
    void convert(const std::u16string& context, std::vector<Entry>& entries);

    // Similar readings that exist in the table.
    const std::vector<Similar>& similar(const std::u16string& reading) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace llavon::typo
