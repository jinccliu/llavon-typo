#pragma once

// The syllables of the mapping table that the model knows, and which of them
// are easily typed for one another.

#include "typo_engine.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace llavon::ime::core::internal {
class Tokenizer;
}

namespace llavon::typo {

struct Character {
    int token = 0;
    char32_t value = 0;
};

struct Reading {
    std::u16string text;  // the frontend's spelling
    int syllable = 0;     // its token in a composition
    // In the order of the table. Characters without an output token are left
    // out: the model can never produce them.
    std::vector<Character> characters;
    std::vector<Similar> similar;
    std::vector<const Reading*> neighbours;  // parallel to similar

    // Such as ㄟ, which the input method turns into text at once instead of
    // treating it as a syllable.
    bool symbol_only() const noexcept {
        return characters.size() == 1 && text.size() == 2 && characters.front().value == text.front();
    }
};

class Readings {
public:
    // Throws std::runtime_error when the table is missing or unusable.
    Readings(const std::filesystem::path& tables, const ime::core::internal::Tokenizer& tokenizer);

    // Accepts the first tone with or without its trailing space.
    const Reading* find(std::u16string_view reading) const;

private:
    // Keyed by the tokenizer's spelling, in which the first tone is unmarked.
    // Nodes are stable, so readings may point at each other.
    std::unordered_map<std::u16string, Reading> readings_;
};

}  // namespace llavon::typo
