#include "model_host.hpp"

#include <windows.h>

#include <algorithm>
#include <exception>
#include <format>
#include <string_view>
#include <typeinfo>
#include <utility>

namespace llavon::typo {
namespace {

void refuse(std::uint64_t id, const Reply& reply) {
    reply(Response{id, Status::Unavailable, std::nullopt});
}

bool answers(const Suggestion& suggestion, const Request& request) noexcept {
    return valid(suggestion) && suggestion.text.size() == request.entries.size() &&
           !request.entries[suggestion.index].fixed;
}

}  // namespace

ModelHost::ModelHost(CheckerFactory factory, Config config, Log& log, std::function<void()> changed, Timing timing)
    : factory_(std::move(factory)), log_(log), changed_(std::move(changed)), timing_(std::move(timing)), config_(config) {
    last_use_ = retry_at_ = timing_.now();
    status_.state = config_.enabled ? HostState::Loading : HostState::Off;
    thread_ = std::thread([this] { run(); });
}

ModelHost::~ModelHost() {
    stop(std::chrono::milliseconds(0));
    if (thread_.joinable()) thread_.join();
}

void ModelHost::submit(Request request, Reply reply) {
    const auto id = request.id;
    {
        std::lock_guard lock(mutex_);
        last_use_ = timing_.now();
        wanted_ = true;
        if (status_.state == HostState::Ready && !stopping_) {
            jobs_.push_back({std::move(request), std::move(reply)});
            condition_.notify_all();
            return;
        }
        condition_.notify_all();
    }
    refuse(id, reply);
}

void ModelHost::configure(const Config& config) {
    {
        std::lock_guard lock(mutex_);
        const bool enabled = config.enabled && !config_.enabled;
        const bool device = config.cpu_only != config_.cpu_only;
        config_ = config;
        if (device) ++device_choice_;
        if (!config_.enabled) {
            status_ = {HostState::Off, {}};
        } else if (enabled || device) {
            // The user did something about it: no reason to make them wait.
            retry_at_ = timing_.now();
            wanted_ = true;
            gpu_failed_ = false;
            status_ = {HostState::Loading, {}};
        }
        condition_.notify_all();
    }
    if (changed_) changed_();
}

HostStatus ModelHost::status() const {
    std::lock_guard lock(mutex_);
    return status_;
}

void ModelHost::wake() noexcept {
    // Taken so that the thread is either before its look at the clock or waiting.
    { std::lock_guard lock(mutex_); }
    condition_.notify_all();
}

bool ModelHost::stop(std::chrono::milliseconds limit) noexcept {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    condition_.notify_all();
    if (!thread_.joinable()) return true;
    if (WaitForSingleObject(thread_.native_handle(), static_cast<DWORD>(limit.count())) != WAIT_OBJECT_0) return false;
    thread_.join();
    return true;
}

void ModelHost::run() noexcept {
    Lock lock(mutex_);
    while (!stopping_) {
        try {
            work(lock);
        } catch (...) {
            // Out of memory. Whatever was being done is abandoned.
            if (!lock.owns_lock()) lock.lock();
            condition_.wait_for(lock, std::chrono::milliseconds(250), [this] { return stopping_; });
        }
    }
    while (!jobs_.empty()) {
        const Job job = std::move(jobs_.front());
        jobs_.pop_front();
        lock.unlock();
        try {
            refuse(job.request.id, job.reply);
        } catch (...) {
        }
        lock.lock();
    }
    status_ = {HostState::Off, {}};
    lock.unlock();
    loaded_ = {};
}

// One step of the thread. Everything slow happens with the lock released.
void ModelHost::work(Lock& lock) {
    const auto now = timing_.now();
    const bool usable = loaded_.checker && config_.enabled && loaded_choice_ == device_choice_;

    if (!jobs_.empty()) {
        Job job = std::move(jobs_.front());
        jobs_.pop_front();
        if (usable) return check(lock, std::move(job));
        lock.unlock();
        refuse(job.request.id, job.reply);
        lock.lock();
        return;
    }
    if (loaded_.checker) {
        if (!usable) return release(lock, config_.enabled ? HostState::Loading : HostState::Off);
        if (now >= last_use_ + timing_.idle) {
            wanted_ = false;
            return release(lock, HostState::Idle);
        }
        // Switched off and on again before it could be released.
        if (status_.state != HostState::Ready) return enter(lock, HostState::Ready);
        condition_.wait_for(lock, last_use_ + timing_.idle - now);
        return;
    }
    if (!config_.enabled || !wanted_) {
        condition_.wait(lock);
    } else if (now < retry_at_) {
        condition_.wait_for(lock, retry_at_ - now);
    } else {
        load(lock);
    }
}

void ModelHost::load(Lock& lock) {
    const auto choice = device_choice_;
    const bool cpu_only = config_.cpu_only || std::exchange(gpu_failed_, false);
    enter(lock, HostState::Loading);

    lock.unlock();
    LoadedChecker loaded;
    const auto start = std::chrono::steady_clock::now();
    for (const bool cpu : {false, true}) {
        if (cpu_only && !cpu) continue;
        try {
            loaded = create(cpu);
            break;
        } catch (const std::exception& error) {
            loaded = {};
            log_.write(std::format("loading failed ({}): {}", cpu ? "CPU" : "automatic device", error.what()));
        } catch (...) {
            loaded = {};
            log_.write("loading failed");
        }
    }
    if (loaded.checker) {
        const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
        log_.write(std::format("model ready on {}{}{} after {} ms", loaded.device.name, loaded.device.id.empty() ? "" : " ",
                               loaded.device.id, took.count()));
    }
    lock.lock();

    if (loaded.checker) {
        loaded_ = std::move(loaded);
        loaded_choice_ = choice;
        last_use_ = std::max(last_use_, timing_.now());
        // Otherwise the next step releases it again.
        if (config_.enabled && choice == device_choice_) enter(lock, HostState::Ready);
    } else if (config_.enabled && choice == device_choice_) {
        retry_at_ = timing_.now() + timing_.retry;
        wanted_ = false;
        enter(lock, HostState::Failed);
    }
}

LoadedChecker ModelHost::create(bool cpu_only) const {
    auto loaded = factory_(cpu_only);
    if (!loaded.checker) throw std::runtime_error("no checker");
    return loaded;
}

void ModelHost::release(Lock& lock, HostState next) {
    auto old = std::exchange(loaded_, {});
    enter(lock, next);
    lock.unlock();
    old = {};
    if (next == HostState::Idle) log_.write("model released, not used for a while");
    lock.lock();
}

void ModelHost::check(Lock& lock, Job job) {
    const auto thresholds = config_.thresholds;
    lock.unlock();

    Response response{job.request.id, Status::Unavailable, std::nullopt};
    bool failed = true;
    std::string_view reason = "unknown exception";
    try {
        auto suggestion = loaded_.checker->check(job.request.context, job.request.entries, thresholds);
        failed = false;
        if (!suggestion) {
            response.status = Status::Nothing;
        } else if (answers(*suggestion, job.request)) {
            response.status = Status::Suggested;
            response.suggestion = std::move(suggestion);
        } else {
            log_.write("a check gave an inconsistent suggestion");
        }
    } catch (const std::exception& error) {
        // Not what(): it could quote the text.
        reason = typeid(error).name();
    } catch (...) {
    }
    const auto finished = timing_.now();
    job.reply(std::move(response));

    if (failed) log_.write(std::format("check failed on {}: {}", loaded_.device.name, reason));
    lock.lock();
    last_use_ = std::max(last_use_, finished);
    // After a change of the settings the next step releases it anyway.
    if (!failed || !config_.enabled || loaded_choice_ != device_choice_) return;
    // A graphics driver that was updated or reset does not come back in this
    // context. The preferred device gets its next chance with the next load;
    // one that was lost fails again there, until the program is restarted.
    gpu_failed_ = wanted_ = loaded_.device.gpu;
    if (!gpu_failed_) retry_at_ = timing_.now() + timing_.retry;
    release(lock, gpu_failed_ ? HostState::Loading : HostState::Failed);
}

void ModelHost::enter(Lock& lock, HostState state) {
    status_.state = state;
    status_.device = state == HostState::Ready ? loaded_.device : Device{};
    if (!changed_) return;
    lock.unlock();
    changed_();
    lock.lock();
}

}  // namespace llavon::typo
