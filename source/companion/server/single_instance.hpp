#pragma once

#include <llavon-ipc/pipe_security.hpp>

#include <chrono>
#include <string_view>

namespace llavon::typo {

// Makes sure that there is one companion per session and pipe name, and lets
// another process ask it to leave.
class SingleInstance {
public:
    // The thread that creates this must also destroy it.
    explicit SingleInstance(std::wstring_view name);
    ~SingleInstance();
    SingleInstance(const SingleInstance&) = delete;
    SingleInstance& operator=(const SingleInstance&) = delete;

    bool owned() const noexcept { return owned_; }
    // Set when somebody called quit().
    HANDLE quit_requested() const noexcept { return quit_.get(); }

    // Asks the running instance to leave and waits until its process has ended.
    // True when none is left.
    static bool quit(std::wstring_view name, std::chrono::milliseconds limit);

private:
    ipc::detail::UniqueHandle mutex_;
    ipc::detail::UniqueHandle process_;
    ipc::detail::UniqueHandle quit_;
    bool owned_ = false;
};

}  // namespace llavon::typo
