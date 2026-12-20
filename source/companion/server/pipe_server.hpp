#pragma once

#include "log.hpp"
#include "model_host.hpp"

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>

namespace llavon::typo {

// Takes the requests of all input method instances, one at a time per client
// and in the order of their arrival, and hands them on one by one. A single
// thread does all the I/O, so a client can be idle for free and none of them
// can keep another one waiting.
class PipeServer {
public:
    // Called on the server's thread, must not wait. The next request follows
    // after the reply, which may come at any time, even after the server's end.
    using Handler = std::function<void(Request, Reply)>;

    struct Options {
        std::wstring pipe_name;
        std::size_t maximum_clients = 128;
        // For the rest of a message once its first byte is there, and for a
        // client to take its answer.
        std::chrono::milliseconds message_timeout{5000};
    };

    PipeServer(Options options, Handler handler, Log& log);
    ~PipeServer();
    PipeServer(const PipeServer&) = delete;
    PipeServer& operator=(const PipeServer&) = delete;

    // Disconnects everyone without waiting for a check in progress. The
    // handler is not called any more afterwards.
    void stop() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace llavon::typo
