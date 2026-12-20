#pragma once

#include "checker.hpp"
#include "model_host.hpp"

#include <filesystem>
#include <optional>
#include <span>
#include <string>

namespace llavon::typo {

struct AppOptions {
    std::filesystem::path model;      // empty: the installed one, looked up for every load
    std::filesystem::path llavon;     // where Llavon IME is installed
    std::filesystem::path tables;
    std::filesystem::path libraries;  // ggml's backends
    std::filesystem::path data;       // settings, log and pipeline cache
    std::wstring pipe;                // without prefix and session
    bool cpu = false;                 // whatever the settings say
    bool tray = true;
    bool quit = false;
};

// Arguments without the program name. Nothing for a command line that is not
// understood. Paths that were not given are still empty.
std::optional<AppOptions> parse_options(std::span<const std::wstring> arguments);
// Fills them in. Throws when a system folder is unknown.
void complete_options(AppOptions& options);

// Like installed_base_model_path() of the service.
std::filesystem::path installed_base_model_path(const std::filesystem::path& program_data,
                                                const std::filesystem::path& llavon);
// The model to load now; an update of Llavon IME may have moved it.
std::filesystem::path model_path(const AppOptions& options);

std::wstring describe(const HostStatus& status);

// The whole program, except for what the factory does. Returns the exit code.
int run(const AppOptions& options, const CheckerFactory& factory, const ModelHost::Timing& timing = {});

}  // namespace llavon::typo
