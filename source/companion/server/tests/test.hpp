#pragma once

#include "checker.hpp"
#include "log.hpp"
#include "model_host.hpp"

#include <windows.h>

#include <llavon-ipc/pipe_security.hpp>
#include <llavon-ipc/typo_protocol.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace test {

using namespace llavon::typo;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

void check(bool ok, const char* what, const char* file, int line);
#define CHECK(...) ::test::check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __FILE__, __LINE__)
// Announces a test, so that a hang shows where it is.
void section(const char* name);

inline bool eventually(const std::function<bool()>& condition, std::chrono::milliseconds limit = 20'000ms) {
    const auto end = Clock::now() + limit;
    while (!condition()) {
        if (Clock::now() > end) return false;
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

inline long long elapsed_ms(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}

// A private directory next to the test program, removed at the end.
class Directory {
public:
    Directory();
    ~Directory();
    Directory(const Directory&) = delete;
    Directory& operator=(const Directory&) = delete;
    const std::filesystem::path path;
};

std::string read_file(const std::filesystem::path& path);
std::wstring unique_name();

// 我妹有 with the suggestion 我沒有 for the second character.
Request sample_request(std::uint64_t id);
Suggestion sample_suggestion();

// What all checkers of a test share.
struct FakeControl {
    std::atomic<int> created = 0;
    std::atomic<int> created_for_cpu = 0;
    std::atomic<int> alive = 0;
    std::atomic<int> checks = 0;
    std::atomic<int> running = 0;
    std::atomic<bool> overlapped = false;

    std::atomic<bool> has_gpu = true;
    std::atomic<bool> fail_load_gpu = false;
    std::atomic<bool> fail_load_cpu = false;
    std::atomic<bool> fail_check_gpu = false;
    std::atomic<bool> fail_check_cpu = false;
    std::atomic<bool> inconsistent = false;
    std::atomic<bool> hold_load = false;
    std::atomic<bool> hold_check = false;
    std::atomic<float> margin = 0.0f;

    CheckerFactory factory();
};

struct FakeClock {
    std::atomic<Clock::duration::rep> moved = 0;
    void advance(Clock::duration by) { moved += by.count(); }
    std::function<Clock::time_point()> function() {
        return [this, start = Clock::now()] { return start + Clock::duration(moved.load()); };
    }
};

// A blocking client whose operations all have a limit.
class TestClient {
public:
    explicit TestClient(const std::wstring& pipe_name, std::chrono::milliseconds limit = 10'000ms);
    bool connected() const noexcept { return pipe_ != nullptr; }
    bool send(std::span<const std::byte> bytes, std::chrono::milliseconds limit = 5000ms);
    bool send(const Request& request, std::chrono::milliseconds limit = 5000ms) { return send(encode(request).value(), limit); }
    // Generous: the checks run at low priority, and the computer may be busy.
    std::optional<Response> receive(std::chrono::milliseconds limit = 60'000ms);
    std::optional<Response> ask(const Request& request) { return send(request) ? receive() : std::nullopt; }
    // The server has closed this connection.
    bool closed(std::chrono::milliseconds limit = 5000ms);
    void leave() noexcept { pipe_.reset(); }

private:
    // Bytes moved; nothing after an error or when the time is up.
    std::optional<DWORD> transfer(bool write, void* data, DWORD size, std::chrono::milliseconds limit);
    llavon::ipc::detail::UniqueHandle pipe_;
};

void protocol_tests();
void settings_tests();
void host_tests();
void server_tests();
void app_tests();
int app_child(std::span<const std::wstring> arguments);

}  // namespace test
