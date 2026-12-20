#include "hint_server.hpp"

#include <windows.h>

#include <llavon-ipc/pipe_listener.hpp>
#include <llavon-ipc/typo_hint_protocol.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <stdexcept>
#include <thread>
#include <vector>

#include "hint_window.hpp"

namespace llavon::typo {
namespace {

using ipc::detail::UniqueHandle;

UniqueHandle make_event(bool manual) {
    UniqueHandle event(CreateEventW(nullptr, manual, FALSE, nullptr));
    if (!event) throw std::runtime_error("CreateEventW");
    return event;
}

// One client: first its message, then a read that only ends when it leaves.
class Client {
public:
    // Longest time from connecting to the complete message.
    static constexpr ULONGLONG message_timeout = 2000;

    explicit Client(UniqueHandle pipe) : pipe_(std::move(pipe)), event_(make_event(true)), deadline_(GetTickCount64() + message_timeout) {
        read_.hEvent = event_.get();
    }
    ~Client() {
        if (pending_) {
            CancelIoEx(pipe_.get(), &read_);
            DWORD size = 0;
            GetOverlappedResult(pipe_.get(), &read_, &size, TRUE);
        }
    }
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    HANDLE event() const noexcept { return event_.get(); }
    bool waiting_for_message() const noexcept { return !received_; }
    // Until the message is complete, then until its hint has to go.
    ULONGLONG deadline() const noexcept { return deadline_; }
    void set_deadline(ULONGLONG deadline) noexcept { deadline_ = deadline; }

    // Continues reading. False: the client is gone or broke the protocol.
    // `hint` is set when its message is complete.
    bool advance(std::optional<Hint>& hint) {
        for (;;) {
            if (!pending_) {
                DWORD ignored = 0;
                const DWORD room = static_cast<DWORD>(buffer_.size() - used_);
                if (!ReadFile(pipe_.get(), buffer_.data() + used_, room, &ignored, &read_) && GetLastError() != ERROR_IO_PENDING) return false;
                pending_ = true;
            }
            DWORD size = 0;
            if (!GetOverlappedResult(pipe_.get(), &read_, &size, FALSE)) {
                if (GetLastError() == ERROR_IO_INCOMPLETE) return true;
                pending_ = false;
                return false;
            }
            pending_ = false;
            // Nothing may follow the message.
            if (size == 0 || received_) return false;
            used_ += size;
            std::uint32_t payload = 0;
            if (used_ < sizeof(payload)) continue;
            std::memcpy(&payload, buffer_.data(), sizeof(payload));
            if (payload == 0 || payload > maximum_hint_payload || used_ > sizeof(payload) + payload) return false;
            if (used_ < sizeof(payload) + payload) continue;
            hint = decode_hint(std::span<const std::byte>(buffer_.data() + sizeof(payload), payload));
            if (!hint) return false;
            received_ = true;
        }
    }

    // One byte into the empty buffer of the pipe: completes at once.
    bool confirm() noexcept {
        OVERLAPPED write{};
        const UniqueHandle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!event) return false;
        write.hEvent = event.get();
        DWORD written = 0;
        if (!WriteFile(pipe_.get(), &hint_visible, sizeof(hint_visible), nullptr, &write) && GetLastError() != ERROR_IO_PENDING) return false;
        if (!GetOverlappedResultEx(pipe_.get(), &write, &written, 100, FALSE)) {
            CancelIoEx(pipe_.get(), &write);
            GetOverlappedResult(pipe_.get(), &write, &written, TRUE);
            return false;
        }
        return written == sizeof(hint_visible);
    }

private:
    UniqueHandle pipe_;
    UniqueHandle event_;
    OVERLAPPED read_{};
    std::array<std::byte, sizeof(std::uint32_t) + maximum_hint_payload + 1> buffer_{};
    std::size_t used_ = 0;
    ULONGLONG deadline_;
    bool pending_ = false;
    bool received_ = false;
};

}  // namespace

struct HintServer::Impl {
    static constexpr std::size_t maximum_clients = 16;

    Impl(std::wstring pipe_name, std::chrono::milliseconds longest)
        : longest(static_cast<ULONGLONG>(std::max<long long>(longest.count(), 0))), listener(std::move(pipe_name), PIPE_ACCESS_DUPLEX, 4096), stop(make_event(true)), changed(make_event(false)), connected(make_event(true)) {
        if (listener.ensure() != ERROR_SUCCESS) throw std::runtime_error("the hint pipe is not available");
        thread = std::thread([this] { run(); });
    }
    ~Impl() {
        SetEvent(stop.get());
        thread.join();
    }

    void run() noexcept {
        // The process runs below normal for the model's sake; the little that
        // happens here is what the user waits for.
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        HintWindow window;
        while (WaitForSingleObject(stop.get(), 0) != WAIT_OBJECT_0) {
            try {
                serve(window);
            } catch (...) {
                // Out of memory or handles: start over with no clients.
            }
            window.hide();
            if (WaitForSingleObject(stop.get(), 0) != WAIT_OBJECT_0) WaitForSingleObject(stop.get(), 1000);
        }
    }

    void serve(HintWindow& window) {
        std::vector<std::unique_ptr<Client>> clients;
        const Client* shown = nullptr;
        const auto drop = [&](std::size_t index) {
            if (clients[index].get() == shown) {
                shown = nullptr;
                window.hide();
            }
            clients.erase(clients.begin() + static_cast<std::ptrdiff_t>(index));
        };

        for (;;) {
            ResetEvent(connected.get());
            ipc::PendingPipeConnection connection(listener.get(), connected.get());
            const DWORD started = connection.start();
            bool accepted = started == ERROR_SUCCESS;
            if (!accepted && started != ERROR_IO_PENDING) {
                listener.disconnect();
                if (WaitForSingleObject(stop.get(), 20) == WAIT_OBJECT_0) return;
                continue;
            }

            bool failed = false;
            while (!accepted && !failed) {
                std::vector<HANDLE> handles{stop.get(), changed.get(), connected.get()};
                DWORD timeout = INFINITE;
                const ULONGLONG now = GetTickCount64();
                for (const auto& client : clients) {
                    handles.push_back(client->event());
                    const ULONGLONG left = client->deadline() > now ? client->deadline() - now : 0;
                    timeout = std::min(timeout, static_cast<DWORD>(std::min<ULONGLONG>(left, 60'000)));
                }
                const DWORD count = static_cast<DWORD>(handles.size());
                const DWORD result = MsgWaitForMultipleObjectsEx(count, handles.data(), timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                if (result == WAIT_FAILED) throw std::runtime_error("wait");
                if (WaitForSingleObject(stop.get(), 0) == WAIT_OBJECT_0) return;
                MSG message;
                while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
                if (!enabled.load()) {
                    while (!clients.empty()) drop(clients.size() - 1);
                }
                for (std::size_t index = clients.size(); index-- > 0;) {
                    Client& client = *clients[index];
                    std::optional<Hint> hint;
                    if (!client.advance(hint) || (!hint && GetTickCount64() >= client.deadline())) {
                        drop(index);
                        continue;
                    }
                    if (!hint) continue;
                    shown = nullptr;
                    if (window.show(*hint) && client.confirm()) {
                        shown = &client;
                        client.set_deadline(GetTickCount64() + longest);
                    } else {
                        window.hide();
                        drop(index);
                    }
                }
                if (WaitForSingleObject(connected.get(), 0) == WAIT_OBJECT_0) {
                    accepted = connection.complete() == ERROR_SUCCESS;
                    failed = !accepted;
                }
            }

            if (failed || !enabled.load() || clients.size() >= maximum_clients) {
                listener.disconnect();
                continue;
            }
            auto pipe = listener.take_connected();
            if (!pipe) {
                listener.disconnect();
                continue;
            }
            auto client = std::make_unique<Client>(std::move(*pipe));
            SetEvent(client->event());  // start its first read in the loop
            clients.push_back(std::move(client));
        }
    }

    const ULONGLONG longest;  // milliseconds
    ipc::PipeListener listener;
    UniqueHandle stop;
    UniqueHandle changed;
    UniqueHandle connected;
    std::atomic<bool> enabled{true};
    std::thread thread;
};

HintServer::HintServer(std::wstring pipe_name, std::chrono::milliseconds longest)
    : impl_(std::make_unique<Impl>(std::move(pipe_name), longest)) {}
HintServer::~HintServer() = default;

void HintServer::set_enabled(bool enabled) noexcept {
    impl_->enabled = enabled;
    SetEvent(impl_->changed.get());
}

}  // namespace llavon::typo
