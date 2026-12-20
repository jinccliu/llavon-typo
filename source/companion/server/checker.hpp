#pragma once

#include <typo_engine.hpp>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace llavon::typo {

// What the server needs of the engine. Created, used and destroyed on the one
// thread of ModelHost.
class Checker {
public:
    virtual ~Checker() = default;
    // Throws when the backend fails.
    virtual std::optional<Suggestion> check(const std::u16string& context, const std::vector<Entry>& entries,
                                            const Thresholds& thresholds) = 0;
};

struct LoadedChecker {
    std::unique_ptr<Checker> checker;
    Device device;
};

// Loads the model, which takes a while. Throws when that fails.
using CheckerFactory = std::function<LoadedChecker(bool cpu_only)>;

}  // namespace llavon::typo
