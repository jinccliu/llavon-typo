#include "test.hpp"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string_view>

namespace test {
namespace {

std::atomic<int> failures = 0;

std::filesystem::path program_directory() {
    std::wstring buffer(32768, L'\0');
    buffer.resize(GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size())));
    return std::filesystem::path(buffer).parent_path();
}

class FakeChecker final : public Checker {
public:
    FakeChecker(FakeControl& control, bool gpu) : control_(control), gpu_(gpu) { ++control_.alive; }
    ~FakeChecker() override { --control_.alive; }

    std::optional<Suggestion> check(const std::u16string& context, const std::vector<Entry>& entries,
                                    const Thresholds& thresholds) override {
        ++control_.checks;
        if (control_.running.fetch_add(1) != 0) control_.overlapped = true;
        struct Leave {
            std::atomic<int>& running;
            ~Leave() { --running; }
        } leave{control_.running};
        control_.margin = thresholds.margin;
        while (control_.hold_check) Sleep(1);
        if (gpu_ ? control_.fail_check_gpu : control_.fail_check_cpu) {
            // Like a careless backend that quotes its input.
            std::string quoted;
            for (const char16_t ch : context) quoted += std::format("{:04X} ", static_cast<unsigned>(ch));
            throw std::runtime_error("SECRET " + quoted);
        }
        if (entries.size() != 3) return std::nullopt;
        auto suggestion = sample_suggestion();
        if (control_.inconsistent) suggestion.text.push_back(U'錢');
        return suggestion;
    }

private:
    FakeControl& control_;
    const bool gpu_;
};

}  // namespace

void check(bool ok, const char* what, const char* file, int line) {
    if (ok) return;
    ++failures;
    std::printf("FAILED %s:%d: %s\n", std::filesystem::path(file).filename().string().c_str(), line, what);
    std::fflush(stdout);
}

void section(const char* name) {
    std::printf("- %s\n", name);
    std::fflush(stdout);
}

std::wstring unique_name() {
    static std::atomic<int> serial = 0;
    return std::format(L"llavon-typo-test-{}-{}", GetCurrentProcessId(), ++serial);
}

Directory::Directory() : path(program_directory() / unique_name()) { std::filesystem::create_directories(path); }
Directory::~Directory() {
    std::error_code ignored;
    std::filesystem::remove_all(path, ignored);
}

std::string read_file(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), {}};
}

Request sample_request(std::uint64_t id) {
    return {id, u"昨天說", {{false, U'我', u"ㄨㄛˇ"}, {false, U'妹', u"ㄇㄟˋ"}, {false, U'有', u"ㄧㄡˇ"}}};
}

Suggestion sample_suggestion() { return {1, u"ㄇㄟˊ", U'沒', {U'我', U'沒', U'有'}, 7.5f}; }

CheckerFactory FakeControl::factory() {
    return [this](bool cpu_only) -> LoadedChecker {
        ++created;
        if (cpu_only) ++created_for_cpu;
        while (hold_load) Sleep(1);
        const bool gpu = !cpu_only && has_gpu;
        if (gpu ? fail_load_gpu : fail_load_cpu) throw std::runtime_error("no such device");
        return {std::make_unique<FakeChecker>(*this, gpu), gpu ? Device{"Fake GPU", "0000:01:00.0", true} : Device{"CPU", "", false}};
    };
}

TestClient::TestClient(const std::wstring& pipe_name, std::chrono::milliseconds limit) {
    eventually([&] {
        HANDLE pipe = INVALID_HANDLE_VALUE;
        do {
            pipe = CreateFileW(pipe_name.c_str(), llavon::ipc::pipe_client_read_write_access, 0, nullptr, OPEN_EXISTING,
                               FILE_FLAG_OVERLAPPED | llavon::ipc::pipe_client_security_flags, nullptr);
            // Busy: somebody else has just been accepted.
        } while (pipe == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY && WaitNamedPipeW(pipe_name.c_str(), 1000));
        if (pipe == INVALID_HANDLE_VALUE) return false;
        pipe_.reset(pipe);
        return true;
    }, limit);
}

std::optional<DWORD> TestClient::transfer(bool write, void* data, DWORD size, std::chrono::milliseconds limit) {
    if (!pipe_) return std::nullopt;
    const llavon::ipc::detail::UniqueHandle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    OVERLAPPED operation{};
    operation.hEvent = event.get();
    const BOOL started = write ? WriteFile(pipe_.get(), data, size, nullptr, &operation)
                               : ReadFile(pipe_.get(), data, size, nullptr, &operation);
    if (!started && GetLastError() != ERROR_IO_PENDING) return std::nullopt;
    if (WaitForSingleObject(event.get(), static_cast<DWORD>(limit.count())) != WAIT_OBJECT_0) CancelIoEx(pipe_.get(), &operation);
    DWORD moved = 0;
    if (!GetOverlappedResult(pipe_.get(), &operation, &moved, TRUE)) return std::nullopt;
    return moved;
}

bool TestClient::send(std::span<const std::byte> bytes, std::chrono::milliseconds limit) {
    return transfer(true, const_cast<std::byte*>(bytes.data()), static_cast<DWORD>(bytes.size()), limit) == bytes.size();
}

std::optional<Response> TestClient::receive(std::chrono::milliseconds limit) {
    const auto read = [&](std::byte* data, std::size_t size) {
        while (size != 0) {
            const auto moved = transfer(false, data, static_cast<DWORD>(size), limit);
            if (!moved || *moved == 0) return false;
            data += *moved;
            size -= *moved;
        }
        return true;
    };
    std::uint32_t size = 0;
    if (!read(reinterpret_cast<std::byte*>(&size), sizeof(size)) || size > maximum_payload) return std::nullopt;
    std::vector<std::byte> payload(size);
    if (!read(payload.data(), payload.size())) return std::nullopt;
    return decode_response(payload);
}

bool TestClient::closed(std::chrono::milliseconds limit) {
    return eventually([&] { return !PeekNamedPipe(pipe_.get(), nullptr, 0, nullptr, nullptr, nullptr); }, limit);
}

}  // namespace test

int wmain(int count, wchar_t** values) {
    std::vector<std::wstring> arguments(values + 1, values + count);
    if (!arguments.empty() && arguments[0] == L"--child") {
        return test::app_child(std::span(arguments).subspan(1));
    }
    const std::pair<std::wstring_view, void (*)()> groups[] = {
        {L"protocol", test::protocol_tests}, {L"settings", test::settings_tests}, {L"host", test::host_tests},
        {L"server", test::server_tests},     {L"app", test::app_tests},
    };
    bool found = false;
    for (const auto& [name, run] : groups) {
        if (!arguments.empty() && arguments[0] != name) continue;
        found = true;
        const auto start = test::Clock::now();
        try {
            run();
        } catch (const std::exception& error) {
            test::check(false, error.what(), "exception", 0);
        }
        std::printf("%ls: %lld ms\n", name.data(), test::elapsed_ms(start));
    }
    if (!found) return 2;
    std::printf(test::failures == 0 ? "all passed\n" : "%d failed\n", test::failures.load());
    return test::failures == 0 ? 0 : 1;
}
