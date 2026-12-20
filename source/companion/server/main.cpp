#include "app.hpp"

#include <typo_engine.hpp>

#include <windows.h>
#include <shellapi.h>
#include <werapi.h>

#include <algorithm>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace llavon::typo;

class EngineChecker final : public Checker {
public:
    explicit EngineChecker(EngineOptions options) : engine_(std::move(options)) { engine_.warm_up(); }

    const Device& device() const noexcept { return engine_.device(); }

    std::optional<Suggestion> check(const std::u16string& context, const std::vector<Entry>& entries,
                                    const Thresholds& thresholds) override {
        return Engine::decide(engine_.analyse(context, entries), entries, thresholds);
    }

private:
    Engine engine_;
};

// They are loaded late, because the system would report a missing one in a
// message box before the program even starts.
void load_libraries() {
    for (const char* name : {"ggml-base.dll", "ggml.dll", "llama.dll"}) {
        if (GetModuleHandleA(name)) continue;
        if (!LoadLibraryExA(name, nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)) {
            throw std::runtime_error(std::format("{} or something it needs cannot be loaded: error {}", name, GetLastError()));
        }
    }
}

LoadedChecker load_engine(const AppOptions& options, bool cpu_only) {
    load_libraries();
    EngineOptions engine;
    engine.model = model_path(options);
    engine.tables = options.tables;
    engine.libraries = options.libraries;
    engine.cpu_only = cpu_only;
    // Half of the logical processors. The threads wait for one another, so with
    // one on each of them a single busy program stalls the whole check.
    engine.cpu_threads = std::clamp(static_cast<int>(std::thread::hardware_concurrency() / 2), 1, engine.cpu_threads);
    if (!std::filesystem::is_regular_file(engine.model)) throw std::runtime_error("the model file does not exist");
    std::error_code error;
    const auto cache = options.data / L"vulkan-cache";
    std::filesystem::create_directories(cache, error);
    if (!error) engine.pipeline_cache = cache;

    auto checker = std::make_unique<EngineChecker>(std::move(engine));
    auto device = checker->device();
    return {std::move(checker), std::move(device)};
}

std::vector<std::wstring> arguments() {
    int count = 0;
    const std::unique_ptr<LPWSTR[], decltype(&LocalFree)> values(CommandLineToArgvW(GetCommandLineW(), &count), &LocalFree);
    std::vector<std::wstring> result;
    for (int index = 1; values && index < count; ++index) result.emplace_back(values[static_cast<std::size_t>(index)]);
    return result;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    // No message boxes: this program is never more than a missing hint. And a
    // crash report must not carry the text that was being checked.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    WerSetFlags(WER_FAULT_REPORTING_FLAG_NOHEAP);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    // Nor libraries from wherever it was started.
    SetDllDirectoryW(L"");
    try {
        auto options = parse_options(arguments());
        if (!options) return 2;
        if (!options->quit) complete_options(*options);
        return run(*options, [&options](bool cpu_only) { return load_engine(*options, cpu_only); });
    } catch (...) {
        return 1;
    }
}
