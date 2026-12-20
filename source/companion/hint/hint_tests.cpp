// The real client against the real server and window, on a private pipe.
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <format>
#include <functional>
#include <random>
#include <string>

#include "hint_server.hpp"
#include "tsf/hint_client.hpp"

using namespace llavon::typo;

namespace {

int failures = 0;
void check(bool ok, const char* what, int line) {
    if (ok) return;
    ++failures;
    std::printf("FAILED line %d: %s\n", line, what);
}
#define CHECK(...) check((__VA_ARGS__), #__VA_ARGS__, __LINE__)

bool eventually(const std::function<bool()>& condition, DWORD limit = 3000) {
    const auto start = GetTickCount64();
    while (!condition()) {
        if (GetTickCount64() - start > limit) return false;
        Sleep(5);
    }
    return true;
}

HWND find_window() {
    for (HWND window = nullptr; (window = FindWindowExW(nullptr, window, L"LlavonTypoHintWindow", nullptr)) != nullptr;) {
        DWORD process = 0;
        GetWindowThreadProcessId(window, &process);
        if (process == GetCurrentProcessId()) return window;
    }
    return nullptr;
}
bool on_screen() {
    const HWND window = find_window();
    return window && IsWindowVisible(window);
}

std::wstring pipe_name() { return std::format(L"\\\\.\\pipe\\llavon-typo-hint-test-{}", GetCurrentProcessId()); }
const Hint sample{200, 170, 200, u"妹有 → 沒有\u3000Tab"};

HANDLE connect() {
    return CreateFileW(pipe_name().c_str(), llavon::ipc::pipe_client_read_write_access, 0, nullptr, OPEN_EXISTING,
                       llavon::ipc::pipe_client_security_flags, nullptr);
}
bool send(HANDLE pipe, const void* data, DWORD size) {
    DWORD written = 0;
    return WriteFile(pipe, data, size, &written, nullptr) && written == size;
}
bool closed_by_server(HANDLE pipe, DWORD limit = 4000) {
    return eventually([&] { DWORD available = 0; return !PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr); }, limit);
}

void protocol() {
    const auto message = encode(sample);
    CHECK(message.has_value());
    const auto payload = std::span<const std::byte>(*message).subspan(4);
    CHECK(decode_hint(payload) == sample);
    for (std::size_t size = 0; size < payload.size(); ++size) CHECK(!decode_hint(payload.first(size)));
    CHECK(!encode(Hint{0, 0, 0, u""}));
    CHECK(!encode(Hint{0, 0, 0, std::u16string(maximum_hint_text + 1, u'x')}));
    const auto longest = encode(Hint{0, 0, 0, std::u16string(maximum_hint_text, u'x')});
    CHECK(longest && longest->size() == 4 + maximum_hint_payload);
    std::mt19937 random(1);
    for (int round = 0; round < 200000; ++round) {
        auto bytes = std::vector<std::byte>(payload.begin(), payload.end());
        for (int flips = 1 + static_cast<int>(random() % 4); flips > 0; --flips) bytes[random() % bytes.size()] = static_cast<std::byte>(random());
        bytes.resize(random() % 3 ? bytes.size() : random() % (bytes.size() + 1));
        if (const auto hint = decode_hint(bytes)) CHECK(valid(*hint));
    }
}

void lifetime() {
    tsf::HintClient nobody(pipe_name());
    CHECK(!nobody.show(sample) && !nobody.visible());
    auto server = std::make_unique<HintServer>(pipe_name());
    tsf::HintClient client(pipe_name());
    const HWND focus = GetForegroundWindow();
    CHECK(client.show(sample));
    CHECK(eventually([&] { return client.visible(); }));
    CHECK(client.visible() && on_screen());
    CHECK(GetForegroundWindow() == focus);
    RECT area{};
    GetWindowRect(find_window(), &area);
    std::printf("window %ld x %ld at %ld,%ld dpi %u\n", area.right - area.left, area.bottom - area.top, area.left, area.top, GetDpiForWindow(find_window()));
    CHECK(area.left == 200 && area.top >= 200);
    client.hide();
    CHECK(!client.visible());
    CHECK(eventually([] { return !on_screen(); }));

    // The latest hint wins; the older client leaving does not take it down.
    tsf::HintClient other(pipe_name());
    CHECK(client.show(sample) && eventually([&] { return client.visible(); }));
    CHECK(other.show(sample) && eventually([&] { return other.visible(); }));
    client.hide();
    Sleep(50);
    CHECK(other.visible() && on_screen());

    // Switching off takes it down and refuses new ones.
    server->set_enabled(false);
    CHECK(eventually([&] { return !other.visible(); }) && eventually([] { return !on_screen(); }));
    client.show(sample);
    Sleep(50);
    CHECK(!client.visible() && !on_screen());
    server->set_enabled(true);
    CHECK(client.show(sample) && eventually([&] { return client.visible(); }));

    // The server ends while a confirmed and an unconfirmed-by-the-client hint are up.
    tsf::HintClient unread(pipe_name());
    CHECK(unread.show(sample));
    CHECK(eventually(on_screen));
    Sleep(50);
    const auto start = GetTickCount64();
    server.reset();
    CHECK(GetTickCount64() - start < 500);
    CHECK(!client.visible() && !unread.visible() && !on_screen());
    CHECK(!client.show(sample));
}

void expiry() {
    HintServer server(pipe_name(), std::chrono::milliseconds(400));
    tsf::HintClient client(pipe_name());
    for (int round = 0; round < 2; ++round) {
        const auto start = GetTickCount64();
        CHECK(client.show(sample) && eventually([&] { return client.visible(); }));
        Sleep(200);
        CHECK(client.visible() && on_screen());
        CHECK(eventually([&] { return !client.visible(); }) && eventually([] { return !on_screen(); }));
        CHECK(GetTickCount64() - start >= 390 && GetTickCount64() - start < 1500);
    }
}

// Somebody else's pipe that takes nothing must not stop the caller.
void foreign_pipe() {
    const HANDLE pipe = CreateNamedPipeW(pipe_name().c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE, 1, 0, 0, 0, nullptr);
    CHECK(pipe != INVALID_HANDLE_VALUE);
    tsf::HintClient client(pipe_name());
    const auto start = GetTickCount64();
    CHECK(!client.show(sample) && !client.visible());
    CHECK(GetTickCount64() - start < 200);
    CloseHandle(pipe);
}

void placement() {
    HintServer server(pipe_name());
    tsf::HintClient client(pipe_name());
    for (const Hint& hint : {Hint{INT_MAX, INT_MAX, INT_MAX, u"妹有 → 沒有\u3000Tab"}, Hint{INT_MIN, INT_MIN, INT_MIN, u"x"},
                             Hint{0, INT_MIN, INT_MAX, u"\u3000"}, Hint{0, 0, 0, std::u16string(maximum_hint_text, u'國')}}) {
        CHECK(client.show(hint) && eventually([&] { return client.visible(); }));
        RECT area{};
        GetWindowRect(find_window(), &area);
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        GetMonitorInfoW(MonitorFromRect(&area, MONITOR_DEFAULTTONEAREST), &info);
        CHECK(area.left >= info.rcWork.left && area.top >= info.rcWork.top && area.bottom <= info.rcWork.bottom);
        CHECK(area.right <= info.rcWork.right || area.left == info.rcWork.left);
    }
}

void hostile() {
    HintServer server(pipe_name());
    const auto good = *encode(sample);
    const auto refused = [&](const std::vector<std::byte>& bytes) {
        const HANDLE pipe = connect();
        CHECK(pipe != INVALID_HANDLE_VALUE);
        CHECK(send(pipe, bytes.data(), static_cast<DWORD>(bytes.size())));
        CHECK(closed_by_server(pipe));
        CloseHandle(pipe);
    };
    auto bytes = good;
    bytes[0] = bytes[1] = bytes[2] = bytes[3] = std::byte{0xFF};
    refused(bytes);
    bytes = good; bytes[0] = bytes[1] = bytes[2] = bytes[3] = std::byte{0};
    refused(bytes);
    bytes = good; bytes[4] = std::byte{0};
    refused(bytes);
    bytes = good; bytes.push_back(std::byte{1});
    refused(bytes);
    CHECK(!on_screen());

    // In pieces is fine; never finishing is not.
    HANDLE pipe = connect();
    for (const auto byte : good) CHECK(send(pipe, &byte, 1));
    CHECK(eventually(on_screen));
    CloseHandle(pipe);
    CHECK(eventually([] { return !on_screen(); }));
    pipe = connect();
    CHECK(send(pipe, good.data(), 7));
    const auto start = GetTickCount64();
    CHECK(closed_by_server(pipe));
    CHECK(GetTickCount64() - start > 1000);
    CloseHandle(pipe);

    // More connections than allowed: the rest is turned away, and others still work afterwards.
    std::vector<HANDLE> silent;
    for (int index = 0; index < 40; ++index) {
        if (const HANDLE extra = connect(); extra != INVALID_HANDLE_VALUE) silent.push_back(extra);
        Sleep(1);
    }
    for (const HANDLE extra : silent) CloseHandle(extra);
    tsf::HintClient client(pipe_name());
    CHECK(eventually([&] { return client.show(sample) && eventually([&] { return client.visible(); }, 300); }));
}

void leaks() {
    HintServer server(pipe_name());
    tsf::HintClient client(pipe_name());
    const auto round = [&] {
        bool shown = false;
        for (int attempt = 0; attempt < 200 && !shown; ++attempt) {
            shown = client.show(sample) && eventually([&] { return client.visible(); }, 200);
        }
        CHECK(shown);
        client.hide();
    };
    for (int index = 0; index < 50; ++index) round();
    Sleep(100);
    DWORD before = 0, after = 0;
    const DWORD gdi = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    GetProcessHandleCount(GetCurrentProcess(), &before);
    const auto start = GetTickCount64();
    for (int index = 0; index < 1000; ++index) round();
    const auto elapsed = GetTickCount64() - start;
    Sleep(100);
    GetProcessHandleCount(GetCurrentProcess(), &after);
    std::printf("1000 hints in %llu ms, handles %lu -> %lu, gdi %lu -> %lu\n", elapsed, before, after, gdi, GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS));
    CHECK(after <= before + 3);
    CHECK(GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS) <= gdi + 3);
}

}  // namespace

int main(int argc, char** argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (argc > 1) {  // keep one hint up for a look at it
        HintServer server(pipe_name());
        tsf::HintClient client(pipe_name());
        client.show(sample);
        Sleep(static_cast<DWORD>(std::atoi(argv[1])));
        return 0;
    }
    protocol();
    lifetime();
    expiry();
    foreign_pipe();
    placement();
    hostile();
    leaks();
    std::printf(failures ? "%d failures\n" : "all passed\n", failures);
    return failures != 0;
}
