#include "test.hpp"

#include "app.hpp"
#include "settings.hpp"
#include "single_instance.hpp"
#include "tray.hpp"

#include <cstdio>
#include <fstream>

namespace test {
namespace {

using llavon::ipc::detail::UniqueHandle;

constexpr wchar_t window_class[] = L"LlavonTypoTrayWindow";

// This program once more, running the real thing with a fake model.
class Child {
public:
    explicit Child(const std::wstring& arguments) {
        std::wstring program(32768, L'\0');
        program.resize(GetModuleFileNameW(nullptr, program.data(), static_cast<DWORD>(program.size())));
        auto command = L"\"" + program + L"\" --child " + arguments;
        STARTUPINFOW startup{sizeof(startup)};
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup,
                            &process)) {
            return;
        }
        CloseHandle(process.hThread);
        process_.reset(process.hProcess);
        id_ = process.dwProcessId;
    }
    ~Child() {
        if (process_ && WaitForSingleObject(process_.get(), 0) != WAIT_OBJECT_0) {
            CHECK(!"a child was left running");
            TerminateProcess(process_.get(), 99);
            WaitForSingleObject(process_.get(), 5000);
        }
    }
    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;

    // The exit code, if it ends in time.
    std::optional<DWORD> result(std::chrono::milliseconds limit) const {
        DWORD code = 0;
        if (WaitForSingleObject(process_.get(), static_cast<DWORD>(limit.count())) != WAIT_OBJECT_0) return std::nullopt;
        GetExitCodeProcess(process_.get(), &code);
        return code;
    }
    HANDLE handle() const noexcept { return process_.get(); }
    HWND window() const {
        for (HWND window = nullptr; (window = FindWindowExW(nullptr, window, window_class, nullptr)) != nullptr;) {
            DWORD process = 0;
            GetWindowThreadProcessId(window, &process);
            if (process == id_) return window;
        }
        return nullptr;
    }
    int visible_windows() const {
        std::pair<DWORD, int> found{id_, 0};
        EnumWindows([](HWND window, LPARAM parameter) -> BOOL {
            auto& [id, count] = *reinterpret_cast<std::pair<DWORD, int>*>(parameter);
            DWORD process = 0;
            GetWindowThreadProcessId(window, &process);
            if (process == id && IsWindowVisible(window)) ++count;
            return TRUE;
        }, reinterpret_cast<LPARAM>(&found));
        return found.second;
    }

private:
    UniqueHandle process_;
    DWORD id_ = 0;
};

std::wstring arguments_for(const std::wstring& name, const Directory& directory) {
    return std::format(L"--no-tray --pipe {} --data \"{}\"", name, directory.path.wstring());
}

bool becomes_ready(TestClient& client) {
    return eventually([&] {
        const auto response = client.ask(sample_request(1));
        return response && response->status == Status::Suggested;
    }, 60'000ms);
}

std::wstring menu_text(HMENU menu, UINT item, UINT flags) {
    wchar_t text[64]{};
    GetMenuStringW(menu, item, text, 64, flags);
    return text;
}

bool checked(HMENU menu, TrayCommand command) {
    return (GetMenuState(menu, static_cast<UINT>(command), MF_BYCOMMAND) & MF_CHECKED) != 0;
}

void pump() {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
}

void options_tests() {
    section("command line");
    const auto parse = [](std::vector<std::wstring> arguments) { return parse_options(arguments); };
    CHECK(parse({}) && parse({})->pipe == L"llavon-typo" && parse({})->tray && !parse({})->quit && !parse({})->cpu);
    const auto all = parse({L"--model", L"m.gguf", L"--tables", L"t", L"--libraries", L"l", L"--pipe", L"p", L"--data", L"d d",
                            L"--llavon", L"i", L"--cpu", L"--no-tray", L"--quit"});
    CHECK(all && all->model == L"m.gguf" && all->tables == L"t" && all->libraries == L"l" && all->pipe == L"p" &&
          all->data == L"d d" && all->llavon == L"i" && all->cpu && !all->tray && all->quit);
    CHECK(!parse({L"--unknown"}) && !parse({L"--pipe"}) && !parse({L"--pipe", L""}) && !parse({L"--pipe", L"a\\b"}));
    CHECK(!parse({L"--unknown", L"x"}) && !parse({L""}));

    AppOptions options;
    options.llavon = L"C:\\x";
    options.data = L"C:\\y";
    complete_options(options);
    CHECK(options.tables == L"C:\\x\\tables" && options.model.empty());
    CHECK(std::filesystem::is_directory(options.libraries));

    section("the installed model");
    const Directory directory;
    const std::wstring file = L"llavon-ime-v2-250m-Q4_K_M.gguf";
    const std::wstring revision = L"0123456789abcdefABCDEF0123456789abcdef01";
    const auto models = directory.path / L"Llavon IME" / L"models";
    const std::filesystem::path install = L"C:\\install";
    const auto fallback = install / L"models" / file;
    CHECK(installed_base_model_path(directory.path, install) == fallback);
    std::filesystem::create_directories(models / revision);
    const auto mark = [&](const std::string& text) { std::ofstream(models / L"current.revision", std::ios::binary) << text; };
    mark("0123456789abcdefABCDEF0123456789abcdef01\r\n");
    CHECK(installed_base_model_path(directory.path, install) == fallback);
    std::ofstream(models / revision / file) << "x";
    CHECK(installed_base_model_path(directory.path, install) == models / revision / file);
    // A later release with another name for its model.
    std::filesystem::rename(models / revision / file, models / revision / L"llavon-ime-v3.gguf");
    std::ofstream(models / revision / L"readme.txt") << "x";
    CHECK(installed_base_model_path(directory.path, install) == models / revision / L"llavon-ime-v3.gguf");
    std::ofstream(models / revision / L"another.gguf") << "x";
    CHECK(installed_base_model_path(directory.path, install) == fallback);
    mark("..\\..\\..\\..\\..\\..\\..\\..\\..\\evil12345678");
    CHECK(installed_base_model_path(directory.path, install) == fallback);
}

void instance_tests() {
    section("single instance");
    const auto name = unique_name();
    CHECK(SingleInstance::quit(name, 1000ms));
    std::atomic<bool> running = false;
    std::atomic<bool> leave = false;
    std::atomic<int> quits = 0;
    const auto instance = [&] {
        const SingleInstance first(name);
        CHECK(first.owned());
        running = true;
        while (!leave) {
            if (WaitForSingleObject(first.quit_requested(), 1) == WAIT_OBJECT_0) ++quits;
        }
        running = false;
    };
    {
        std::jthread thread(instance);
        CHECK(eventually([&] { return running.load(); }));
        CHECK(!SingleInstance(name).owned());
        CHECK(SingleInstance(unique_name()).owned());
        CHECK(quits == 0);
        // Asked, but it does not leave.
        const auto start = Clock::now();
        CHECK(!SingleInstance::quit(name, 200ms));
        CHECK(elapsed_ms(start) >= 190 && elapsed_ms(start) < 1000);
        CHECK(quits > 0);
        leave = true;
        CHECK(SingleInstance::quit(name, 5000ms));
    }
    // An earlier request does not hit the next instance.
    leave = false;
    quits = 0;
    {
        std::jthread thread(instance);
        CHECK(eventually([&] { return running.load(); }));
        Sleep(30);
        CHECK(quits == 0);
        leave = true;
    }
    CHECK(SingleInstance(name).owned());
}

void tray_tests() {
    section("menu");
    std::vector<Settings> saved;
    int ended = 0;
    Tray tray({}, {.status = [] { return std::wstring(L"測試"); },
                   .changed = [&](const Settings& settings) { saved.push_back(settings); },
                   .session_ends = [&] { ++ended; }});
    CHECK(tray.create());
    CHECK(!IsWindowVisible(tray.window()));
    CHECK(tray.tooltip() == L"近音糾錯：測試");
    const HMENU menu = tray.create_menu();
    CHECK(GetMenuItemCount(menu) == 7);
    CHECK(menu_text(menu, 0, MF_BYPOSITION) == L"開啟近音糾錯" && checked(menu, TrayCommand::Enabled));
    CHECK(menu_text(menu, 1, MF_BYPOSITION) == L"敏感度" && GetMenuItemCount(GetSubMenu(menu, 1)) == 3);
    CHECK(menu_text(menu, static_cast<UINT>(TrayCommand::Careful), MF_BYCOMMAND) == L"保守");
    CHECK(menu_text(menu, static_cast<UINT>(TrayCommand::Normal), MF_BYCOMMAND) == L"標準");
    CHECK(menu_text(menu, static_cast<UINT>(TrayCommand::Eager), MF_BYCOMMAND) == L"積極");
    CHECK(checked(menu, TrayCommand::Normal) && !checked(menu, TrayCommand::Careful));
    CHECK(menu_text(menu, 2, MF_BYPOSITION) == L"只用 CPU（不佔顯示卡）" && !checked(menu, TrayCommand::CpuOnly));
    CHECK(menu_text(menu, 4, MF_BYPOSITION) == L"左 Shift 不切換中英" && !checked(menu, TrayCommand::LeftShift));
    CHECK(menu_text(menu, 6, MF_BYPOSITION) == L"結束");
    DestroyMenu(menu);

    tray.execute(TrayCommand::Enabled);
    tray.execute(TrayCommand::Eager);
    tray.execute(TrayCommand::Eager);
    tray.execute(TrayCommand::CpuOnly);
    CHECK(saved.size() == 3 && saved.back() == Settings{false, Sensitivity::Eager, true});
    tray.execute(TrayCommand::LeftShift);
    CHECK(saved.size() == 4 && saved.back() == Settings{false, Sensitivity::Eager, true, true});
    const HMENU changed = tray.create_menu();
    CHECK(!checked(changed, TrayCommand::Enabled) && checked(changed, TrayCommand::Eager) && !checked(changed, TrayCommand::Normal) &&
          checked(changed, TrayCommand::CpuOnly) && checked(changed, TrayCommand::LeftShift));
    DestroyMenu(changed);

    section("end of the session and quitting");
    CHECK(SendMessageW(tray.window(), WM_QUERYENDSESSION, 0, 0) == TRUE);
    SendMessageW(tray.window(), WM_ENDSESSION, FALSE, 0);
    CHECK(ended == 0);
    SendMessageW(tray.window(), WM_ENDSESSION, TRUE, 0);
    CHECK(ended == 1);
    tray.run();  // returns: the loop was told to end
    std::jthread([&] { tray.refresh(); tray.quit(); }).join();
    tray.run();
    tray.execute(TrayCommand::Quit);
    tray.run();
    pump();

    section("icon");
    const DWORD before = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    for (const bool active : {false, true}) {
        for (const int size : {16, 20, 24, 32, 40, 48, 64}) {
            for (int round = 0; round < 10; ++round) {
                const HICON icon = draw_tray_icon(size, active);
                CHECK(icon != nullptr);
                ICONINFO info{};
                BITMAP bitmap{};
                CHECK(GetIconInfo(icon, &info));
                CHECK(GetObjectW(info.hbmColor, sizeof(bitmap), &bitmap) && bitmap.bmWidth == size && bitmap.bmHeight == size);
                DeleteObject(info.hbmColor);
                DeleteObject(info.hbmMask);
                DestroyIcon(icon);
            }
        }
    }
    CHECK(GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS) <= before + 4);
    CHECK(draw_tray_icon(0, true) == nullptr && draw_tray_icon(100'000, true) == nullptr);
}

void process_tests() {
    section("the whole program: serve, second start, --quit");
    {
        const auto name = unique_name();
        const Directory directory;
        CHECK(save_settings(directory.path / L"settings.ini", {true, Sensitivity::Careful, false}));
        const Child child(arguments_for(name, directory));
        TestClient client(llavon::ipc::session_pipe_name(name));
        CHECK(client.connected());
        CHECK(becomes_ready(client));
        CHECK(GetPriorityClass(child.handle()) == BELOW_NORMAL_PRIORITY_CLASS);
        CHECK(child.window() != nullptr && child.visible_windows() == 0);
        CHECK(TestClient(llavon::ipc::session_pipe_name(name + L"-hint")).connected());

        CHECK(Child(arguments_for(name, directory)).result(5000ms) == 0u);
        CHECK(client.ask(sample_request(2)).has_value());

        const auto start = Clock::now();
        CHECK(Child(L"--quit --pipe " + name).result(10'000ms) == 0u);
        CHECK(child.result(0ms) == 0u);
        std::printf("  --quit took %lld ms\n", elapsed_ms(start));
        CHECK(client.closed(100ms));
        CHECK(!TestClient(llavon::ipc::session_pipe_name(name), 0ms).connected());
        CHECK(Child(L"--quit --pipe " + name).result(5000ms) == 0u);

        const auto log = read_file(directory.path / L"log.txt");
        CHECK(log.find("started") != std::string::npos && log.find("model ready on Fake GPU") != std::string::npos);
        CHECK(log.find("stopped") != std::string::npos);
    }

    section("nothing that was typed is written down");
    {
        const auto name = unique_name();
        const Directory directory;
        const Child child(arguments_for(name, directory) + L" --cpu");
        TestClient client(llavon::ipc::session_pipe_name(name));
        CHECK(becomes_ready(client));
        auto request = sample_request(2);
        request.context = u"TOPSECRET密碼";
        request.entries.resize(1);  // makes the fake of the child throw
        CHECK(client.ask(request)->status == Status::Unavailable);
        CHECK(Child(L"--quit --pipe " + name).result(10'000ms) == 0u);
        bool failure_logged = false;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(directory.path)) {
            if (!entry.is_regular_file()) continue;
            const auto content = read_file(entry.path());
            failure_logged |= content.find("check failed on CPU") != std::string::npos;
            const std::u16string_view wide = u"TOPSECRET";
            CHECK(content.find("TOPSECRET") == std::string::npos && content.find("密碼") == std::string::npos);
            CHECK(content.find(std::string_view(reinterpret_cast<const char*>(wide.data()), wide.size() * 2)) == std::string::npos);
        }
        CHECK(failure_logged);
    }

    section("the end of the session");
    {
        const auto name = unique_name();
        const Directory directory;
        const Child child(arguments_for(name, directory));
        TestClient client(llavon::ipc::session_pipe_name(name));
        CHECK(becomes_ready(client));
        const HWND window = child.window();
        CHECK(SendMessageW(window, WM_QUERYENDSESSION, 0, 0) == TRUE);
        SendMessageW(window, WM_ENDSESSION, TRUE, 0);
        // Done when the message returns; Windows may not wait any longer.
        CHECK(read_file(directory.path / L"log.txt").find("the session ends") != std::string::npos);
        CHECK(client.closed(0ms));
        CHECK(child.result(5000ms) == 0u);
    }

    section("--quit while the model is loading for ages");
    {
        const auto name = unique_name();
        const Directory directory;
        SetEnvironmentVariableW(L"LLAVON_TYPO_TEST_SLOW", L"1");
        const Child child(arguments_for(name, directory));
        SetEnvironmentVariableW(L"LLAVON_TYPO_TEST_SLOW", nullptr);
        TestClient client(llavon::ipc::session_pipe_name(name));
        CHECK(client.ask(sample_request(1))->status == Status::Unavailable);
        const auto start = Clock::now();
        CHECK(Child(L"--quit --pipe " + name).result(10'000ms) == 0u);
        CHECK(elapsed_ms(start) < 5000);
        CHECK(child.result(0ms) == 0u);
        std::printf("  --quit took %lld ms\n", elapsed_ms(start));
    }

    section("switched off in the settings");
    {
        const auto name = unique_name();
        const Directory directory;
        CHECK(save_settings(directory.path / L"settings.ini", {false, Sensitivity::Normal, false}));
        const Child child(arguments_for(name, directory));
        TestClient client(llavon::ipc::session_pipe_name(name));
        for (int round = 0; round < 10; ++round) {
            CHECK(client.ask(sample_request(1))->status == Status::Unavailable);
            Sleep(10);
        }
        CHECK(Child(L"--quit --pipe " + name).result(10'000ms) == 0u);
        CHECK(read_file(directory.path / L"log.txt").find("model ready") == std::string::npos);
    }

    section("a killed instance does not block the next one");
    {
        const auto name = unique_name();
        const Directory directory;
        const Child first(arguments_for(name, directory));
        TestClient(llavon::ipc::session_pipe_name(name));
        TerminateProcess(first.handle(), 1);
        CHECK(first.result(5000ms) == 1u);
        const Child second(arguments_for(name, directory));
        TestClient client(llavon::ipc::session_pipe_name(name));
        CHECK(becomes_ready(client));
        CHECK(Child(L"--quit --pipe " + name).result(10'000ms) == 0u);
        CHECK(second.result(0ms) == 0u);
    }
}

// Suggests for the usual sample, and fails with the text in the message when
// there is only one entry.
class ChildChecker final : public Checker {
public:
    std::optional<Suggestion> check(const std::u16string& context, const std::vector<Entry>& entries, const Thresholds&) override {
        if (entries.size() == 1) {
            std::string quoted;
            for (const char16_t ch : context) quoted += static_cast<char>(ch);
            throw std::runtime_error(quoted);
        }
        return entries.size() == 3 ? std::optional(sample_suggestion()) : std::nullopt;
    }
};

}  // namespace

int app_child(std::span<const std::wstring> arguments) {
    auto options = parse_options(arguments);
    if (!options || (!options->quit && options->data.empty())) return 98;
    const bool slow = GetEnvironmentVariableW(L"LLAVON_TYPO_TEST_SLOW", nullptr, 0) != 0;
    return run(*options, [slow](bool cpu_only) -> LoadedChecker {
        if (slow) Sleep(60'000);
        return {std::make_unique<ChildChecker>(), cpu_only ? Device{"CPU", "", false} : Device{"Fake GPU", "", true}};
    });
}

void app_tests() {
    options_tests();
    instance_tests();
    tray_tests();
    process_tests();
}

}  // namespace test
