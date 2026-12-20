#pragma once

#include <typo_engine.hpp>

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace llavon::typo {

enum class Sensitivity : std::uint8_t { Careful, Normal, Eager };

struct Settings {
    bool enabled = true;
    Sensitivity sensitivity = Sensitivity::Normal;
    bool cpu_only = false;
    // Not in the file: the input method itself reads this one.
    bool left_shift_keeps_mode = false;

    bool operator==(const Settings&) const = default;
};

Thresholds thresholds(Sensitivity sensitivity) noexcept;

// Whatever is missing or not understood keeps its default.
Settings parse_settings(std::string_view text);
std::string format_settings(const Settings& settings);

Settings load_settings(const std::filesystem::path& file) noexcept;
bool save_settings(const std::filesystem::path& file, const Settings& settings) noexcept;

}  // namespace llavon::typo
