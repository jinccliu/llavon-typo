// The setup program: one file that carries the install package and runs its
// scripts, so that nothing has to be unpacked first.
//
//   setup.exe                         asks what to do, then for administrator rights
//   setup.exe --install <user SID>    the elevated part, started by the first one
//   setup.exe --uninstall <user SID>
//   setup.exe --extract <directory>   only unpacks, into a new directory
//
// The elevated part unpacks into a new directory that only administrators can
// write to. Otherwise a program of the user could change the scripts in between.

#include <windows.h>
#include <combaseapi.h>
#include <commctrl.h>
#include <compressapi.h>
#include <sddl.h>
#include <shellapi.h>
#include <wtsapi32.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "version.h"

namespace fs = std::filesystem;

namespace {

constexpr wchar_t title[] = L"拉風糾錯版（非官方）" SETUP_VERSION_TEXT;
// The exit codes of the scripts are 0 and 1.
constexpr DWORD not_started = 2;

struct Failure : std::runtime_error {
    Failure(const char* what, DWORD error = GetLastError()) : std::runtime_error(what), code(error) {}
    DWORD code;
};

struct HandleCloser {
    void operator()(HANDLE handle) const noexcept {
        if (handle && handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
    }
};
using Handle = std::unique_ptr<void, HandleCloser>;

std::wstring own_path() {
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) throw Failure("own path");
    path.resize(length);
    return path;
}

Handle own_token() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) throw Failure("token");
    return Handle(token);
}

bool elevated() {
    TOKEN_ELEVATION value{};
    DWORD size = 0;
    if (!GetTokenInformation(own_token().get(), TokenElevation, &value, sizeof(value), &size)) throw Failure("elevation");
    return value.TokenIsElevated != 0;
}

std::wstring sid_text(PSID sid) {
    wchar_t* text = nullptr;
    if (!ConvertSidToStringSidW(sid, &text)) throw Failure("SID");
    std::wstring result(text);
    LocalFree(text);
    return result;
}

// The account that is signed in to this session; empty if Windows does not say.
std::wstring session_sid() {
    const auto query = [](WTS_INFO_CLASS what) {
        wchar_t* text = nullptr;
        DWORD bytes = 0;
        std::wstring result;
        if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, what, &text, &bytes)) {
            result = text;
            WTSFreeMemory(text);
        }
        return result;
    };
    const std::wstring user = query(WTSUserName);
    if (user.empty()) return {};
    const std::wstring account = query(WTSDomainName) + L"\\" + user;
    std::byte sid[SECURITY_MAX_SID_SIZE];
    wchar_t domain[256];
    DWORD sid_size = sizeof(sid);
    DWORD domain_size = ARRAYSIZE(domain);
    SID_NAME_USE use{};
    if (!LookupAccountNameW(nullptr, account.c_str(), sid, &sid_size, domain, &domain_size, &use)) return {};
    return sid_text(sid);
}

// The account that uses the input method. Windows may ask for the password of
// another one, an administrator, for the elevated part. When the program was
// started as administrator right away, that has already happened.
std::wstring user_sid() {
    if (elevated()) {
        if (std::wstring sid = session_sid(); !sid.empty()) return sid;
    }
    std::vector<std::byte> buffer(sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE);
    DWORD size = 0;
    if (!GetTokenInformation(own_token().get(), TokenUser, buffer.data(), static_cast<DWORD>(buffer.size()), &size)) {
        throw Failure("user");
    }
    return sid_text(reinterpret_cast<const TOKEN_USER*>(buffer.data())->User.Sid);
}

// It becomes part of a command line.
bool is_sid(std::wstring_view text) {
    return text.starts_with(L"S-1-") && text.size() < 200 &&
           text.find_first_not_of(L"0123456789-", 4) == std::wstring_view::npos;
}

std::vector<std::byte> payload() {
    const HRSRC resource = FindResourceW(nullptr, L"PAYLOAD", RT_RCDATA);
    const HGLOBAL loaded = resource ? LoadResource(nullptr, resource) : nullptr;
    const void* packed = loaded ? LockResource(loaded) : nullptr;
    if (!packed) throw Failure("payload");
    const DWORD packed_size = SizeofResource(nullptr, resource);

    DECOMPRESSOR_HANDLE raw = nullptr;
    if (!CreateDecompressor(COMPRESS_ALGORITHM_LZMS, nullptr, &raw)) throw Failure("decompressor");
    const std::unique_ptr<std::remove_pointer_t<DECOMPRESSOR_HANDLE>, decltype(&CloseDecompressor)> decompressor(
        raw, CloseDecompressor);
    SIZE_T size = 0;
    // Asks for the size only, and fails with ERROR_INSUFFICIENT_BUFFER.
    Decompress(raw, packed, packed_size, nullptr, 0, &size);
    if (size == 0 || size > 512u * 1024 * 1024) throw Failure("payload size");
    std::vector<std::byte> data(size);
    if (!Decompress(raw, packed, packed_size, data.data(), data.size(), &size) || size != data.size()) {
        throw Failure("payload data");
    }
    return data;
}

// The format of pack.py: for each file the length of its path in UTF-16 units
// and its size, both 32 bits, then the path and the contents.
void extract(const fs::path& directory) {
    const auto data = payload();
    std::size_t at = 0;
    const auto take = [&](std::size_t size) {
        if (size > data.size() - at) throw Failure("payload format", ERROR_INVALID_DATA);
        const std::byte* start = data.data() + at;
        at += size;
        return start;
    };
    const auto number = [&] {
        std::uint32_t value = 0;
        std::memcpy(&value, take(sizeof(value)), sizeof(value));
        return value;
    };
    while (at < data.size()) {
        const std::uint32_t length = number();
        const std::uint32_t size = number();
        std::wstring name(length, L'\0');
        const std::size_t name_bytes = name.size() * sizeof(wchar_t);
        std::memcpy(name.data(), take(name_bytes), name_bytes);
        const std::byte* contents = take(size);
        const fs::path path = directory / name;
        fs::create_directories(path.parent_path());
        const Handle file(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
        DWORD written = 0;
        if (file.get() == INVALID_HANDLE_VALUE || !WriteFile(file.get(), contents, size, &written, nullptr) ||
            written != size) {
            throw Failure("write");
        }
    }
}

// Removed again at the end, with everything in it.
class PrivateDirectory {
public:
    PrivateDirectory() {
        wchar_t windows[MAX_PATH]{};
        if (!GetSystemWindowsDirectoryW(windows, MAX_PATH)) throw Failure("Windows directory");
        GUID id{};
        wchar_t name[40]{};
        if (FAILED(CoCreateGuid(&id)) || StringFromGUID2(id, name, ARRAYSIZE(name)) == 0) throw Failure("name");
        path_ = fs::path(windows) / L"Temp" / (std::wstring(L"llavon-typo-") + name);
        SECURITY_ATTRIBUTES security{sizeof(security), nullptr, FALSE};
        // Administrators as the owner too: an owner can always change the rights.
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(PRIVATE_DIRECTORY_SDDL, SDDL_REVISION_1,
                                                                  &security.lpSecurityDescriptor, nullptr)) {
            throw Failure("rights");
        }
        // Fails when the name exists.
        const BOOL created = CreateDirectoryW(path_.c_str(), &security);
        const DWORD error = GetLastError();
        LocalFree(security.lpSecurityDescriptor);
        if (!created) throw Failure("directory", error);
    }
    ~PrivateDirectory() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }
    PrivateDirectory(const PrivateDirectory&) = delete;
    PrivateDirectory& operator=(const PrivateDirectory&) = delete;
    const fs::path& path() const { return path_; }

private:
    fs::path path_;
};

void print(std::wstring_view text) {
    DWORD written = 0;
    WriteConsoleW(GetStdHandle(STD_OUTPUT_HANDLE), text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
}

void wait_for_enter() {
    const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    // Now the text may be selected and copied.
    SetConsoleMode(input, ENABLE_EXTENDED_FLAGS | ENABLE_QUICK_EDIT_MODE | ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT);
    FlushConsoleInputBuffer(input);
    print(L"\r\n按 Enter 關閉這個視窗。");
    // Ctrl+C can end a read without a line.
    for (std::wstring line; line.find_first_of(L"\r\n") == std::wstring::npos;) {
        wchar_t part[16];
        DWORD count = 0;
        SetLastError(ERROR_SUCCESS);
        if (!ReadConsoleW(input, part, ARRAYSIZE(part), &count, nullptr) && GetLastError() != ERROR_OPERATION_ABORTED) {
            return;
        }
        line.append(part, count);
    }
}

// Started as administrator, but by a program of the user: nothing of the user's
// may be loaded, neither PowerShell modules nor a profiler for .NET.
void clean_environment(const fs::path& modules, const fs::path& temporary) {
    SetEnvironmentVariableW(L"PSModulePath", modules.c_str());
    SetEnvironmentVariableW(L"TEMP", temporary.c_str());
    SetEnvironmentVariableW(L"TMP", temporary.c_str());
    for (const wchar_t* name : {L"COR_ENABLE_PROFILING", L"COR_PROFILER", L"COR_PROFILER_PATH", L"COR_PROFILER_PATH_32",
                                L"COR_PROFILER_PATH_64"}) {
        SetEnvironmentVariableW(name, nullptr);
    }
}

DWORD run_script(const wchar_t* script, const std::wstring& sid) {
    const PrivateDirectory directory;
    print(L"正在準備檔案……\r\n");
    extract(directory.path());

    wchar_t system[MAX_PATH]{};
    if (!GetSystemDirectoryW(system, MAX_PATH)) throw Failure("system directory");
    const fs::path home = fs::path(system) / L"WindowsPowerShell" / L"v1.0";
    const fs::path powershell = home / L"powershell.exe";
    const fs::path temporary = directory.path() / L"temp";
    fs::create_directory(temporary);
    clean_environment(home / L"Modules", temporary);
    std::wstring command = L"\"" + powershell.wstring() + L"\" -NoProfile -ExecutionPolicy Bypass -File \"" +
                           (directory.path() / script).wstring() + L"\" -UserSid " + sid + SCRIPT_ARGUMENTS;
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(powershell.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, system, &startup,
                        &process)) {
        throw Failure("PowerShell");
    }
    const Handle running(process.hProcess);
    const Handle thread(process.hThread);
    WaitForSingleObject(running.get(), INFINITE);
    DWORD code = not_started;
    GetExitCodeProcess(running.get(), &code);
    return code;
}

// The scripts write what they do, in a console window that stays open.
DWORD run_elevated(const wchar_t* script, const std::wstring& sid) {
    if (!AllocConsole()) throw Failure("console");
    SetConsoleTitleW(title);
    // Ending it in the middle would leave half an installation. PowerShell
    // inherits that Ctrl+C is ignored.
    SetConsoleCtrlHandler(nullptr, TRUE);
    if (const HMENU menu = GetSystemMenu(GetConsoleWindow(), FALSE)) DeleteMenu(menu, SC_CLOSE, MF_BYCOMMAND);
    // A click into the window would start a selection, and that stops the script.
    SetConsoleMode(GetStdHandle(STD_INPUT_HANDLE),
                   ENABLE_EXTENDED_FLAGS | ENABLE_PROCESSED_INPUT | ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT);
    const HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (CONSOLE_FONT_INFOEX font{sizeof(font)};
        GetConsoleOutputCP() != 950 && GetCurrentConsoleFontEx(output, FALSE, &font)) {
        // The usual font of other languages shows Chinese as boxes.
        font.dwFontSize.X = 0;
        font.FontFamily = FF_MODERN | TMPF_VECTOR | TMPF_TRUETYPE;
        wcscpy_s(font.FaceName, L"NSimSun");
        SetCurrentConsoleFontEx(output, FALSE, &font);
    }
    DWORD code = not_started;
    try {
        code = run_script(script, sid);
    } catch (const Failure& failure) {
        print(L"沒有完成：" + std::wstring(failure.what(), failure.what() + std::strlen(failure.what())) + L"，錯誤 " +
              std::to_wstring(failure.code) + L"。沒有做任何修改，請把這個訊息貼到 https://github.com/jinccliu/llavon-typo/issues\r\n");
    } catch (const std::exception&) {
        print(L"沒有完成，可能是磁碟空間不夠。沒有做任何修改。\r\n");
    }
    wait_for_enter();
    return code;
}

void message(const wchar_t* text, UINT icon) { MessageBoxW(nullptr, text, title, MB_OK | icon); }

int ask() {
    const TASKDIALOG_BUTTON buttons[] = {
        {100, L"安裝或更新\n官方的拉風輸入法要先裝好，build 272 以後都可以。"},
        {101, L"移除\n只移除糾錯版，官方的拉風會留著。"},
    };
    TASKDIALOGCONFIG config{sizeof(config)};
    config.hInstance = GetModuleHandleW(nullptr);
    config.dwFlags = TDF_USE_COMMAND_LINKS | TDF_ALLOW_DIALOG_CANCELLATION;
    config.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    config.pszWindowTitle = title;
    config.pszMainInstruction = L"拉風糾錯版（非官方）";
    config.pszContent =
        L"打錯相近的音時會跳出提示，按 Tab 就改好。它是另外一個輸入法，和官方的拉風輸入法並排，不會改到官方的檔案。\n\n"
        L"這不是官方版本，是 Jin 拿拉風輸入法（llavon-ime，BSD 2-Clause 授權）的原始碼另外改的，官方沒有參與。\n\n"
        L"請先存檔，完成後要登出 Windows 再登入。";
    config.pButtons = buttons;
    config.cButtons = ARRAYSIZE(buttons);
    config.nDefaultButton = 100;
    int button = IDCANCEL;
    if (FAILED(TaskDialogIndirect(&config, &button, nullptr, nullptr))) throw Failure("dialog");
    return button;
}

DWORD start_elevated(const wchar_t* action) {
    const std::wstring path = own_path();
    const std::wstring arguments = std::wstring(action) + L" " + user_sid();
    SHELLEXECUTEINFOW info{sizeof(info)};
    info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    info.lpVerb = L"runas";
    info.lpFile = path.c_str();
    info.lpParameters = arguments.c_str();
    info.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&info)) {
        if (GetLastError() != ERROR_CANCELLED) throw Failure("start");
        message(L"沒有取得系統管理員權限，沒有做任何修改。", MB_ICONINFORMATION);
        return not_started;
    }
    const Handle process(info.hProcess);
    return 0;
}

DWORD run(int count, wchar_t** arguments) {
    const std::wstring_view action = count > 1 ? arguments[1] : L"";
    if (action == L"--extract" && count == 3) {
        const fs::path directory = fs::absolute(arguments[2]);
        if (!CreateDirectoryW(directory.c_str(), nullptr)) throw Failure("directory");
        extract(directory);
        return 0;
    }
    if ((action == L"--install" || action == L"--uninstall") && count == 3 && is_sid(arguments[2]) && MAY_RUN_SCRIPTS) {
        return run_elevated(action == L"--install" ? L"install.ps1" : L"uninstall.ps1", arguments[2]);
    }
    if (count != 1) {
        message(L"不認得的參數。", MB_ICONWARNING);
        return not_started;
    }
    switch (ask()) {
        case 100: return start_elevated(L"--install");
        case 101: return start_elevated(L"--uninstall");
        default: return not_started;
    }
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    // Only Windows' own libraries, not files next to the downloaded program.
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    SetDllDirectoryW(L"");
    try {
        return static_cast<int>(run(__argc, __wargv));
    } catch (const Failure& failure) {
        message((L"沒有完成（" + std::wstring(failure.what(), failure.what() + std::strlen(failure.what())) + L"，錯誤 " +
                 std::to_wstring(failure.code) + L"）。沒有做任何修改。").c_str(), MB_ICONERROR);
    } catch (const std::exception&) {
        message(L"沒有完成，沒有做任何修改。", MB_ICONERROR);
    }
    return static_cast<int>(not_started);
}
