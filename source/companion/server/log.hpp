#pragma once

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string_view>

namespace llavon::typo {

// Start, device, load times and errors. Nothing a user typed may ever get here,
// and neither may the message of an exception from a check, which could quote it.
class Log {
public:
    // log.txt and one older file, 256 KB together.
    static constexpr std::uint64_t maximum_file = 128 * 1024;

    explicit Log(std::filesystem::path directory);
    Log(const Log&) = delete;
    Log& operator=(const Log&) = delete;

    // Callable from any thread. Failures are ignored.
    void write(std::string_view message) noexcept;

private:
    std::mutex mutex_;
    std::filesystem::path path_;
    std::filesystem::path older_;
};

}  // namespace llavon::typo
