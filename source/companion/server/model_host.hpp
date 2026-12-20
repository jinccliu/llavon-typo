#pragma once

#include "checker.hpp"
#include "log.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <thread>

namespace llavon::typo {

enum class HostState : std::uint8_t {
    Off,
    Idle,  // enabled, but the model is not in memory
    Loading,
    Ready,
    Failed,
};

struct HostStatus {
    HostState state = HostState::Idle;
    Device device;  // of the loaded model
};

// Called exactly once for each request, from any thread.
using Reply = std::function<void(Response)>;

// Owns the model and the thread that loads, uses and releases it, one check at
// a time. Nothing except stop() waits for that thread.
class ModelHost {
public:
    struct Config {
        bool enabled = true;
        bool cpu_only = false;
        Thresholds thresholds;
    };
    struct Timing {
        // The model is released after this long without a request.
        std::chrono::steady_clock::duration idle = std::chrono::minutes(15);
        // Shortest pause after a failure.
        std::chrono::steady_clock::duration retry = std::chrono::minutes(1);
        // Tests replace the clock and call wake() after moving it.
        std::function<std::chrono::steady_clock::time_point()> now = std::chrono::steady_clock::now;
    };

    // Starts loading at once when enabled. `changed` is called on any thread
    // whenever status() may have changed, and must not throw.
    ModelHost(CheckerFactory factory, Config config, Log& log, std::function<void()> changed, Timing timing);
    ~ModelHost();
    ModelHost(const ModelHost&) = delete;
    ModelHost& operator=(const ModelHost&) = delete;

    // Answers Unavailable at once, on this thread, unless the model is ready.
    void submit(Request request, Reply reply);
    void configure(const Config& config);
    HostStatus status() const;
    void wake() noexcept;
    // False when the thread is still busy after `limit`; its backend offers no
    // way to interrupt a load. Requests are refused from here on.
    bool stop(std::chrono::milliseconds limit) noexcept;

private:
    struct Job {
        Request request;
        Reply reply;
    };
    using Lock = std::unique_lock<std::mutex>;

    void run() noexcept;
    void work(Lock& lock);
    void load(Lock& lock);
    void release(Lock& lock, HostState next);
    void check(Lock& lock, Job job);
    void enter(Lock& lock, HostState state);
    LoadedChecker create(bool cpu_only) const;

    const CheckerFactory factory_;
    Log& log_;
    const std::function<void()> changed_;
    const Timing timing_;

    mutable std::mutex mutex_;
    std::condition_variable condition_;
    Config config_;
    std::uint64_t device_choice_ = 0;  // counts changes of cpu_only
    HostStatus status_;
    std::deque<Job> jobs_;
    std::chrono::steady_clock::time_point last_use_;
    std::chrono::steady_clock::time_point retry_at_;
    bool wanted_ = true;
    bool gpu_failed_ = false;  // the next load goes to the CPU
    bool stopping_ = false;

    // Only for the thread.
    LoadedChecker loaded_;
    std::uint64_t loaded_choice_ = 0;

    std::thread thread_;
};

}  // namespace llavon::typo
