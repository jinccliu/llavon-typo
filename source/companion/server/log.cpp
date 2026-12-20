#include "log.hpp"

#include <windows.h>

#include <format>
#include <string>

#include <llavon-ipc/pipe_security.hpp>

namespace llavon::typo {

Log::Log(std::filesystem::path directory) : path_(directory / L"log.txt"), older_(directory / L"log.old.txt") {}

void Log::write(std::string_view message) noexcept {
    try {
        constexpr std::size_t longest = 1024;
        SYSTEMTIME now{};
        GetLocalTime(&now);
        auto line = std::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02} [{}] {}", now.wYear, now.wMonth, now.wDay, now.wHour,
                                now.wMinute, now.wSecond, GetCurrentProcessId(), message.substr(0, longest));
        for (char& ch : line) {
            if (static_cast<unsigned char>(ch) < 0x20) ch = ' ';
        }
        line += "\r\n";

        std::lock_guard lock(mutex_);
        std::error_code error;
        const auto size = std::filesystem::file_size(path_, error);
        if (!error && size + line.size() > maximum_file) std::filesystem::rename(path_, older_, error);
        // Opened for every line: lines are rare, and the user may delete the file.
        const ipc::detail::UniqueHandle file(CreateFileW(path_.c_str(), FILE_APPEND_DATA,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (file.get() == INVALID_HANDLE_VALUE) return;
        LARGE_INTEGER end{};
        // The old file is in use: rather lose lines than the limit.
        if (GetFileSizeEx(file.get(), &end) && static_cast<std::uint64_t>(end.QuadPart) + line.size() > maximum_file) return;
        DWORD written = 0;
        WriteFile(file.get(), line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
    } catch (...) {
    }
}

}  // namespace llavon::typo
