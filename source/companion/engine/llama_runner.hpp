#pragma once

// The llama.cpp side of the engine: one model with one context, evaluating
// batches of token sequences that all continue the same prefix.

#include "typo_engine.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

namespace llavon::typo {

// A contiguous range of token ids.
struct TokenRange {
    std::size_t first = 0;
    std::size_t count = 0;

    bool contains(int token) const noexcept {
        return token >= 0 && static_cast<std::size_t>(token) >= first &&
               static_cast<std::size_t>(token) - first < count;
    }
};

// One token sequence that follows the shared prefix.
struct Row {
    std::vector<int> tokens;
    // Increasing indices into tokens: the prediction after each is wanted.
    std::vector<std::size_t> outputs;
};

class LlamaRunner {
public:
    // The logits of the tokens in the output range, in their order. Called for
    // each output of each row, in the order in which they were given.
    using Visitor = std::function<void(std::size_t row, std::size_t output, std::span<const float> logits)>;

    // Throws std::runtime_error when the libraries or the model do not fit.
    LlamaRunner(const EngineOptions& options, std::size_t vocabulary, TokenRange output, std::size_t maximum_rows);
    ~LlamaRunner();
    LlamaRunner(const LlamaRunner&) = delete;
    LlamaRunner& operator=(const LlamaRunner&) = delete;

    const Device& device() const noexcept;

    // Both throw when the backend fails and pass on what a visitor throws. The
    // cache is empty afterwards, so the next call cannot see a broken state.
    // Makes every following row continue this prefix.
    void share(std::span<const int> prefix);
    void run(std::span<const Row> rows, const Visitor& visit);

    // Compiles what the GPU needs for batches of any size. Computes nothing.
    void prepare();
    // Keeps the compiled pipelines for the next start.
    void save_pipelines() noexcept;

    // How many pipelines a batch of this size would still have to compile.
    // For tests; 0 on the CPU.
    std::size_t missing_pipelines(std::uint32_t tokens, std::uint32_t outputs);
    std::uint32_t batch_tokens() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace llavon::typo
