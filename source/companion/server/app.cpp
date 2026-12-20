#include "app.hpp"

#include "log.hpp"
#include "pipe_server.hpp"
#include "settings.hpp"
#include "single_instance.hpp"
#include "tray.hpp"
#include "version.h"

#include <hint_server.hpp>
#include <llavon-ipc/typo_install.hpp>
#include <llavon-ipc/typo_protocol.hpp>

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <exception>
#include <format>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>

namespace llavon::typo {
namespace {

constexpr wchar_t model_filename[] = L"llavon-ime-v2-250m-Q4_K_M.gguf";
constexpr std::chrono::milliseconds quit_limit{10'000};
// Less than Windows grants at the end of a session.
constexpr std::chrono::milliseconds stop_limit{1500};

std::filesystem::path known_folder(REFKNOWNFOLDERID id) {
    PWSTR raw = nullptr;
    const HRESULT result = SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &raw);
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owned(raw, CoTaskMemFree);
    if (FAILED(result)) throw std::runtime_error("a system folder is unknown");
    return owned.get();
}

std::filesystem::path executable_directory() {
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD copied = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (copied == 0) throw std::runtime_error("the path of the program is unknown");
        if (copied < buffer.size() - 1) {
            buffer.resize(copied);
            return std::filesystem::path(buffer).parent_path();
        }
        buffer.resize(buffer.size() * 2);
    }
}

std::wstring widen(const std::string& text) {
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring wide(static_cast<std::size_t>(std::max(size, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), size);
    return wide;
}

ModelHost::Config host_config(const AppOptions& options, const Settings& settings) {
    return {.enabled = settings.enabled, .cpu_only = options.cpu || settings.cpu_only,
            .thresholds = thresholds(settings.sensitivity)};
}

// Brings the request of another process into the message loop, where it also
// arrives while the menu is open.
class QuitWatch {
public:
    QuitWatch(HANDLE event, const Tray& tray) : done_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {
        if (!done_) throw std::runtime_error("watching the quit event failed");
        thread_ = std::thread([event, done = done_.get(), &tray] {
            const HANDLE handles[] = {event, done};
            if (WaitForMultipleObjects(2, handles, FALSE, INFINITE) == WAIT_OBJECT_0) tray.quit();
        });
        // A thread pool would be as slow as the rest of the process.
        SetThreadPriority(thread_.native_handle(), THREAD_PRIORITY_HIGHEST);
    }
    ~QuitWatch() {
        SetEvent(done_.get());
        thread_.join();
    }
    QuitWatch(const QuitWatch&) = delete;
    QuitWatch& operator=(const QuitWatch&) = delete;

private:
    ipc::detail::UniqueHandle done_;
    std::thread thread_;
};

struct Finally {
    std::function<void()> action;
    ~Finally() { action(); }
};

void serve(const AppOptions& options, const CheckerFactory& factory, const ModelHost::Timing& timing,
           const SingleInstance& instance, Log& log) {
    const auto settings_file = options.data / L"settings.ini";
    auto settings = load_settings(settings_file);
    settings.left_shift_keeps_mode = left_shift_keeps_mode();
    std::unique_ptr<ModelHost> host;
    std::unique_ptr<PipeServer> server;
    std::unique_ptr<HintServer> hints;

    const auto stop = [&] {
        // Somebody is waiting for the end, so no thread may be starved now.
        SetPriorityClass(GetCurrentProcess(), NORMAL_PRIORITY_CLASS);
        hints.reset();
        server.reset();
        if (host && !host->stop(stop_limit)) {
            // Loading cannot be interrupted, and tearing the backend down under
            // a running thread crashes. There is nothing left to save.
            log.write("stopped while the model was busy");
            TerminateProcess(GetCurrentProcess(), 0);
        }
    };

    Tray tray(settings, {
        .status = [&host] { return host ? describe(host->status()) : std::wstring(); },
        .changed = [&](const Settings& changed) {
            if (!save_settings(settings_file, changed)) log.write("saving the settings failed");
            if (changed.left_shift_keeps_mode != left_shift_keeps_mode() &&
                !set_left_shift_keeps_mode(changed.left_shift_keeps_mode)) {
                log.write("saving the setting for the left Shift failed");
            }
            if (host) host->configure(host_config(options, changed));
            if (hints) hints->set_enabled(changed.enabled);
        },
        .session_ends = [&] {
            log.write("the session ends");
            stop();
        },
    });
    if (!tray.create()) throw std::runtime_error("creating the window failed");
    // The other threads send messages to the window: stop them before it goes.
    const Finally cleanup{[&] {
        // First, as stop() may end the process.
        tray.hide_icon();
        stop();
    }};

    host = std::make_unique<ModelHost>(factory, host_config(options, settings), log, [&tray] { tray.refresh(); }, timing);
    if (options.tray) tray.show_icon();
    server = std::make_unique<PipeServer>(PipeServer::Options{.pipe_name = ipc::session_pipe_name(options.pipe)},
        [&host](Request request, Reply reply) { host->submit(std::move(request), std::move(reply)); }, log);
    try {
        hints = std::make_unique<HintServer>(ipc::session_pipe_name(options.pipe + L"-hint"));
        hints->set_enabled(settings.enabled);
    } catch (const std::exception& error) {
        log.write(std::format("no hints: {}", error.what()));
    }

    const QuitWatch watch(instance.quit_requested(), tray);
    tray.run();
}

}  // namespace

std::optional<AppOptions> parse_options(std::span<const std::wstring> arguments) {
    AppOptions options;
    options.pipe = pipe_base_name;
    for (std::size_t index = 0; index < arguments.size(); ++index) {
        const auto& argument = arguments[index];
        if (argument == L"--cpu") {
            options.cpu = true;
        } else if (argument == L"--no-tray") {
            options.tray = false;
        } else if (argument == L"--quit") {
            options.quit = true;
        } else {
            if (index + 1 == arguments.size() || arguments[index + 1].empty()) return std::nullopt;
            const auto& value = arguments[++index];
            if (argument == L"--pipe") {
                if (value.size() > 100 || value.find(L'\\') != std::wstring::npos) return std::nullopt;
                options.pipe = value;
            } else if (argument == L"--model") {
                options.model = value;
            } else if (argument == L"--llavon") {
                options.llavon = value;
            } else if (argument == L"--tables") {
                options.tables = value;
            } else if (argument == L"--libraries") {
                options.libraries = value;
            } else if (argument == L"--data") {
                options.data = value;
            } else {
                return std::nullopt;
            }
        }
    }
    return options;
}

void complete_options(AppOptions& options) {
    if (options.llavon.empty()) {
        const auto binaries = official_binary_directory();
        options.llavon = binaries ? binaries->parent_path() : known_folder(FOLDERID_ProgramFiles) / L"Llavon IME";
    }
    if (options.tables.empty()) options.tables = options.llavon / L"tables";
    if (options.libraries.empty()) options.libraries = executable_directory();
    if (options.data.empty()) options.data = known_folder(FOLDERID_LocalAppData) / L"Llavon Typo";
    // The current directory of a program that starts with the session is not ours.
    for (auto* path : {&options.model, &options.llavon, &options.tables, &options.libraries, &options.data}) {
        if (!path->empty()) *path = std::filesystem::absolute(*path);
    }
}

std::filesystem::path installed_base_model_path(const std::filesystem::path& program_data,
                                                const std::filesystem::path& llavon) {
    const auto root = program_data / L"Llavon IME" / L"models";
    std::ifstream marker(root / L"current.revision", std::ios::binary);
    std::string revision;
    if (marker >> revision && revision.size() == 40 && std::ranges::all_of(revision, [](char ch) {
            return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
        })) {
        const auto directory = root / std::wstring(revision.begin(), revision.end());
        const auto candidate = directory / model_filename;
        std::error_code ignored;
        if (std::filesystem::is_regular_file(candidate, ignored)) return candidate;
        // A later release may call its model something else. The engine refuses
        // one that it cannot use.
        std::filesystem::path only;
        for (std::filesystem::directory_iterator entry(directory, ignored), end; !ignored && entry != end;
             entry.increment(ignored)) {
            if (entry->path().extension() != L".gguf") continue;
            if (!only.empty()) return llavon / L"models" / model_filename;
            only = entry->path();
        }
        if (!only.empty()) return only;
    }
    return llavon / L"models" / model_filename;
}

std::filesystem::path model_path(const AppOptions& options) {
    if (!options.model.empty()) return options.model;
    return installed_base_model_path(known_folder(FOLDERID_ProgramData), options.llavon);
}

std::wstring describe(const HostStatus& status) {
    switch (status.state) {
        case HostState::Off: return L"已關閉";
        case HostState::Idle: return L"閒置中，模型已釋放";
        case HostState::Loading: return L"正在載入模型";
        case HostState::Ready: return L"使用中（" + (status.device.gpu ? widen(status.device.name) : L"CPU") + L"）";
        case HostState::Failed: return L"無法使用模型，稍後重試";
    }
    return {};
}

int run(const AppOptions& options, const CheckerFactory& factory, const ModelHost::Timing& timing) {
    if (options.quit) return SingleInstance::quit(options.pipe, quit_limit) ? 0 : 1;

    const SingleInstance instance(options.pipe);
    if (!instance.owned()) return 0;
    // Typing in the program in the foreground comes first. That is about the
    // model: the menu and the end of the session must not have to wait.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    std::error_code ignored;
    std::filesystem::create_directories(options.data, ignored);
    Log log(options.data);
    log.write("started, version " TYPO_VERSION_STRING);
    try {
        serve(options, factory, timing, instance, log);
    } catch (const std::exception& error) {
        log.write(std::format("giving up: {}", error.what()));
        return 1;
    }
    log.write("stopped");
    return 0;
}

}  // namespace llavon::typo
