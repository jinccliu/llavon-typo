#include "pipe_server.hpp"

#include <llavon-ipc/pipe_listener.hpp>

#include <algorithm>
#include <cstring>
#include <deque>
#include <format>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace llavon::typo {
namespace {

using Clock = std::chrono::steady_clock;
using ipc::detail::UniqueHandle;

constexpr DWORD pipe_buffer = 16 * 1024;
static_assert(pipe_buffer >= maximum_payload + sizeof(std::uint32_t));
constexpr std::chrono::milliseconds listen_retry{250};

UniqueHandle make_event(bool manual) {
    UniqueHandle event(CreateEventW(nullptr, manual, FALSE, nullptr));
    if (!event) throw std::runtime_error("CreateEventW failed");
    return event;
}

// Brings the one outstanding answer back to the server's thread. Shared with
// the reply, which may come after the server has gone.
struct Mailbox {
    UniqueHandle arrived = make_event(false);
    std::mutex mutex;
    std::optional<std::pair<std::uint64_t, Response>> answer;

    void post(std::uint64_t ticket, Response response) noexcept {
        {
            std::lock_guard lock(mutex);
            answer.emplace(ticket, std::move(response));
        }
        SetEvent(arrived.get());
    }
};

struct Client {
    enum class Stage { Size, Payload, Waiting, Writing };

    UniqueHandle pipe;
    Stage stage = Stage::Size;
    // Not to be touched while `pending`: the system still uses both.
    OVERLAPPED overlapped{};
    std::vector<std::byte> buffer;
    std::size_t done = 0;
    bool pending = false;
    bool completed = false;
    DWORD error = ERROR_SUCCESS;
    DWORD transferred = 0;
    std::optional<Clock::time_point> deadline;
    Request request;
    bool closing = false;
};

// Runs as an APC while the server's thread waits, so it only takes notes.
void CALLBACK transfer_completed(DWORD error, DWORD transferred, OVERLAPPED* overlapped) noexcept {
    auto& client = *static_cast<Client*>(overlapped->hEvent);
    client.error = error;
    client.transferred = transferred;
    client.pending = false;
    client.completed = true;
}

}  // namespace

struct PipeServer::Impl {
    Impl(Options new_options, Handler new_handler, Log& new_log)
        : options(std::move(new_options)), handler(std::move(new_handler)), log(new_log),
          listener(std::in_place, options.pipe_name, PIPE_ACCESS_DUPLEX, pipe_buffer) {
        thread = std::thread([this] { run(); });
        // Makes up for the low priority of the process: on a busy computer even
        // the answer that there is no answer would take seconds. Not left to the
        // thread, which would first have to get its turn.
        SetThreadPriority(thread.native_handle(), THREAD_PRIORITY_HIGHEST);
    }
    ~Impl() { stop(); }

    void stop() noexcept {
        SetEvent(stopping.get());
        if (thread.joinable()) thread.join();
    }

    void run() noexcept {
        while (WaitForSingleObject(stopping.get(), 0) != WAIT_OBJECT_0) {
            try {
                // A wait whose handles are already signalled runs no completion routines.
                SleepEx(0, TRUE);
                advance_clients();
                take_answer();
                dispatch();
                wait(accept());
            } catch (...) {
                // Out of memory; clients are closed where that can be told.
                WaitForSingleObject(stopping.get(), static_cast<DWORD>(listen_retry.count()));
            }
        }
        connection.reset();
        // Or clients could still connect to nobody.
        listener.reset();
        for (const auto& client : clients) close(*client);
        while (std::ranges::any_of(clients, &Client::pending)) SleepEx(INFINITE, TRUE);
        clients.clear();
    }

    void wait(bool poll) {
        DWORD timeout = INFINITE;
        if (poll) {
            timeout = 0;
        } else {
            std::optional<Clock::time_point> next = listen_at;
            for (const auto& client : clients) {
                if (client->deadline && (!next || *client->deadline < *next)) next = client->deadline;
            }
            if (next) {
                const auto left = std::chrono::ceil<std::chrono::milliseconds>(*next - Clock::now()).count();
                timeout = static_cast<DWORD>(std::clamp<long long>(left, 0, 60'000));
            }
        }
        const HANDLE handles[] = {stopping.get(), mailbox->arrived.get(), connected.get()};
        const DWORD count = connection ? 3 : 2;
        if (WaitForMultipleObjectsEx(count, handles, FALSE, timeout, TRUE) == WAIT_FAILED) {
            throw std::runtime_error("waiting failed");
        }
    }

    void advance_clients() {
        const auto now = Clock::now();
        for (const auto& client : clients) {
            if (client->completed) {
                client->completed = false;
                try {
                    if (!client->closing) advance(*client, now);
                } catch (...) {
                    close(*client);
                }
            }
            if (client->deadline && now >= *client->deadline) close(*client);
        }
        std::erase_if(clients, [this](const auto& client) {
            if (!client->closing || client->pending) return false;
            std::erase(queue, client.get());
            if (checking == client.get()) checking = nullptr;
            return true;
        });
    }

    // A transfer has finished.
    void advance(Client& client, Clock::time_point now) {
        if (client.error != ERROR_SUCCESS || client.transferred == 0) return close(client);
        client.done += client.transferred;
        if (!client.deadline) client.deadline = now + options.message_timeout;
        if (client.done < client.buffer.size()) return transfer(client);

        if (client.stage == Client::Stage::Writing) return expect_message(client);
        if (client.stage == Client::Stage::Size) {
            std::uint32_t size = 0;
            std::memcpy(&size, client.buffer.data(), sizeof(size));
            if (size == 0 || size > maximum_payload) return reject(client);
            client.stage = Client::Stage::Payload;
            client.buffer.resize(size);
            client.done = 0;
            return transfer(client);
        }
        auto request = decode_request(client.buffer);
        if (!request) return reject(client);
        client.request = std::move(*request);
        client.stage = Client::Stage::Waiting;
        client.deadline.reset();
        queue.push_back(&client);
    }

    void expect_message(Client& client) {
        client.stage = Client::Stage::Size;
        client.buffer.resize(sizeof(std::uint32_t));
        client.done = 0;
        // Silence between messages may last forever.
        client.deadline.reset();
        transfer(client);
    }

    void transfer(Client& client) noexcept {
        client.overlapped = {};
        client.overlapped.hEvent = &client;  // free for our use with completion routines
        std::byte* const data = client.buffer.data() + client.done;
        const auto size = static_cast<DWORD>(client.buffer.size() - client.done);
        const BOOL started = client.stage == Client::Stage::Writing
            ? WriteFileEx(client.pipe.get(), data, size, &client.overlapped, &transfer_completed)
            : ReadFileEx(client.pipe.get(), data, size, &client.overlapped, &transfer_completed);
        if (started) {
            client.pending = true;
        } else {
            close(client);
        }
    }

    // The client is removed once its transfer is over.
    void close(Client& client) noexcept {
        if (client.closing) return;
        client.closing = true;
        client.deadline.reset();
        if (client.pending) CancelIoEx(client.pipe.get(), &client.overlapped);
    }

    void reject(Client& client) {
        close(client);
        // Once is enough to notice that the versions do not fit.
        if (!std::exchange(rejected, true)) log.write("closed a client that sent an invalid message");
    }

    void take_answer() {
        std::optional<std::pair<std::uint64_t, Response>> answer;
        {
            std::lock_guard lock(mailbox->mutex);
            answer.swap(mailbox->answer);
        }
        if (!answer || !checking || answer->first != ticket) return;
        Client& client = *std::exchange(checking, nullptr);
        if (client.closing) return;
        try {
            Response response = std::move(answer->second);
            response.id = client.request.id;
            auto message = encode(response);
            if (!message) message = encode(Response{client.request.id, Status::Unavailable, std::nullopt});
            client.request = {};
            client.buffer = std::move(message).value();
            client.done = 0;
            client.stage = Client::Stage::Writing;
            client.deadline = Clock::now() + options.message_timeout;
            transfer(client);
        } catch (...) {
            close(client);
        }
    }

    void dispatch() {
        while (!checking && !queue.empty()) {
            Client& client = *queue.front();
            queue.pop_front();
            if (client.closing) continue;
            // The input method gives up after a while; do not check for nobody.
            if (!PeekNamedPipe(client.pipe.get(), nullptr, 0, nullptr, nullptr, nullptr)) {
                close(client);
                continue;
            }
            checking = &client;
            ++ticket;
            const auto id = client.request.id;
            try {
                handler(std::move(client.request), [mailbox = mailbox, ticket = ticket](Response response) {
                    mailbox->post(ticket, std::move(response));
                });
            } catch (...) {
                mailbox->post(ticket, Response{id, Status::Unavailable, std::nullopt});
            }
            client.request.id = id;
        }
        // Closed ones are swept in the next round.
        if (std::ranges::any_of(clients, [](const auto& client) { return client->closing && !client->pending; })) {
            SetEvent(mailbox->arrived.get());
        }
    }

    // True: there may be more to do right away.
    bool accept() {
        if (listen_at) {
            if (Clock::now() < *listen_at) return false;
            listen_at.reset();
        }
        if (!waiting_client) {
            if (!connection) {
                if (const DWORD error = listener->ensure(); error != ERROR_SUCCESS) return listen_later(error);
                ResetEvent(connected.get());
                connection.emplace(listener->get(), connected.get());
                if (const DWORD error = connection->start(); error != ERROR_SUCCESS) {
                    return error == ERROR_IO_PENDING ? false : listen_again(error);
                }
            } else if (const DWORD error = connection->complete(); error != ERROR_SUCCESS) {
                return error == ERROR_IO_INCOMPLETE ? false : listen_again(error);
            }
            connection.reset();
            waiting_client = true;
        }

        const auto active = std::ranges::count_if(clients, [](const auto& client) { return !client->closing; });
        if (static_cast<std::size_t>(active) >= options.maximum_clients) {
            listener->disconnect();
            waiting_client = false;
            return true;
        }
        auto client = std::make_unique<Client>();
        clients.reserve(clients.size() + 1);
        auto pipe = listener->take_connected();
        // The client stays connected to the listener until there is another one.
        if (!pipe) return listen_later(pipe.error());
        waiting_client = false;
        listen_failed = false;
        client->pipe = std::move(*pipe);
        clients.push_back(std::move(client));
        expect_message(*clients.back());
        return true;
    }

    // Typically a client that was gone again before it could be accepted.
    bool listen_again(DWORD error) {
        connection.reset();
        listener->disconnect();
        return error == ERROR_NO_DATA ? true : listen_later(error);
    }

    bool listen_later(DWORD error) {
        if (!std::exchange(listen_failed, true)) log.write(std::format("the pipe is not available, retrying: error {}", error));
        listen_at = Clock::now() + listen_retry;
        return false;
    }

    const Options options;
    const Handler handler;
    Log& log;
    const UniqueHandle stopping = make_event(true);
    const std::shared_ptr<Mailbox> mailbox = std::make_shared<Mailbox>();

    // Everything below belongs to the thread.
    std::optional<ipc::PipeListener> listener;
    const UniqueHandle connected = make_event(true);
    std::optional<ipc::PendingPipeConnection> connection;
    bool waiting_client = false;  // connected to the listener, not accepted yet
    std::optional<Clock::time_point> listen_at;
    bool listen_failed = false;
    bool rejected = false;
    std::vector<std::unique_ptr<Client>> clients;
    std::deque<Client*> queue;
    Client* checking = nullptr;
    std::uint64_t ticket = 0;

    std::thread thread;
};

PipeServer::PipeServer(Options options, Handler handler, Log& log)
    : impl_(std::make_unique<Impl>(std::move(options), std::move(handler), log)) {}
PipeServer::~PipeServer() = default;

void PipeServer::stop() noexcept { impl_->stop(); }

}  // namespace llavon::typo
