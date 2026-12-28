#include "settings.hpp"

#include <windows.h>

#include <algorithm>
#include <fstream>
#include <iterator>

#include <llavon-ipc/pipe_security.hpp>

namespace llavon::typo {
namespace {

constexpr std::size_t maximum_file = 64 * 1024;

std::string_view trim(std::string_view text) {
    constexpr std::string_view blank = " \t\r";
    const auto first = text.find_first_not_of(blank);
    if (first == std::string_view::npos) return {};
    return text.substr(first, text.find_last_not_of(blank) - first + 1);
}

bool same(std::string_view left, std::string_view right) {
    const auto lower = [](char ch) { return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch; };
    return std::ranges::equal(left, right, {}, lower, lower);
}

}  // namespace

Thresholds thresholds(Sensitivity sensitivity) noexcept {
    // The only place with these numbers.
    switch (sensitivity) {
        case Sensitivity::Careful: return {.margin = 8.0f, .slip_extra = 2.0f, .same = 4.0f, .tail_extra = 0.0f, .tail = 0};
        case Sensitivity::Eager: return {.margin = 4.5f, .slip_extra = 2.0f, .same = 2.0f, .tail_extra = 0.0f, .tail = 0};
        case Sensitivity::Normal: break;
    }
    return {.margin = 6.0f, .slip_extra = 2.0f, .same = 2.5f, .tail_extra = 0.0f, .tail = 0};
}

Settings parse_settings(std::string_view text) {
    Settings settings;
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    bool in_section = false;
    while (!text.empty()) {
        const auto end = text.find('\n');
        const auto line = trim(text.substr(0, end));
        text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
        if (line.empty() || line.front() == ';' || line.front() == '#') continue;
        if (line.front() == '[') {
            in_section = same(line, "[typo]");
            continue;
        }
        const auto equals = line.find('=');
        if (!in_section || equals == std::string_view::npos) continue;
        const auto key = trim(line.substr(0, equals));
        const auto value = trim(line.substr(equals + 1));
        if (same(key, "enabled")) {
            if (value == "0") settings.enabled = false;
            if (value == "1") settings.enabled = true;
        } else if (same(key, "sensitivity")) {
            if (same(value, "careful")) settings.sensitivity = Sensitivity::Careful;
            if (same(value, "normal")) settings.sensitivity = Sensitivity::Normal;
            if (same(value, "eager")) settings.sensitivity = Sensitivity::Eager;
        } else if (same(key, "device")) {
            if (same(value, "cpu")) settings.cpu_only = true;
            if (same(value, "auto")) settings.cpu_only = false;
        }
    }
    return settings;
}

std::string format_settings(const Settings& settings) {
    std::string text = "[typo]\r\nenabled=";
    text += settings.enabled ? "1" : "0";
    text += "\r\nsensitivity=";
    text += settings.sensitivity == Sensitivity::Careful ? "careful"
            : settings.sensitivity == Sensitivity::Eager ? "eager"
                                                         : "normal";
    text += "\r\ndevice=";
    text += settings.cpu_only ? "cpu" : "auto";
    text += "\r\n";
    return text;
}

Settings load_settings(const std::filesystem::path& file) noexcept {
    try {
        std::ifstream stream(file, std::ios::binary);
        std::string text(maximum_file, '\0');
        stream.read(text.data(), static_cast<std::streamsize>(text.size()));
        text.resize(static_cast<std::size_t>(stream.gcount()));
        return parse_settings(text);
    } catch (...) {
        return {};
    }
}

bool save_settings(const std::filesystem::path& file, const Settings& settings) noexcept {
    try {
        const auto text = format_settings(settings);
        auto temporary = file;
        temporary += L".tmp";
        {
            const ipc::detail::UniqueHandle output(
                CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
            if (output.get() == INVALID_HANDLE_VALUE) return false;
            DWORD written = 0;
            if (!WriteFile(output.get(), text.data(), static_cast<DWORD>(text.size()), &written, nullptr) ||
                written != text.size()) {
                return false;
            }
        }
        // A reader finds either the old or the new file, never half of one.
        return MoveFileExW(temporary.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING) != FALSE;
    } catch (...) {
        return false;
    }
}

}  // namespace llavon::typo
