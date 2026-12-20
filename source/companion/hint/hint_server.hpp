#pragma once

#include <chrono>
#include <memory>
#include <string>

namespace llavon::typo {

// Shows the hints that input method frontends ask for over the hint pipe (see
// typo_hint_protocol.hpp), one at a time, the latest wins. Owns a thread with
// the window and all the I/O.
class HintServer {
public:
    // A hint goes after `longest` even if its client keeps it: the text under
    // it may have been scrolled or moved away, which nobody tells the client.
    // Throws std::runtime_error when the thread or the pipe cannot be created.
    explicit HintServer(std::wstring pipe_name, std::chrono::milliseconds longest = std::chrono::seconds(15));
    ~HintServer();
    HintServer(const HintServer&) = delete;
    HintServer& operator=(const HintServer&) = delete;

    // While disabled every hint is refused and a visible one disappears.
    // Callable from any thread.
    void set_enabled(bool enabled) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace llavon::typo
