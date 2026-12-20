#include "single_instance.hpp"

#include <algorithm>
#include <format>
#include <stdexcept>
#include <string>

namespace llavon::typo {
namespace {

using ipc::detail::UniqueHandle;

struct Names {
    explicit Names(std::wstring_view name)
        : mutex(std::format(L"Local\\LlavonTypo-{}", name)), process(mutex + L"-process"), quit(mutex + L"-quit") {}

    std::wstring mutex;
    std::wstring process;
    std::wstring quit;
};

bool acquired(DWORD wait) noexcept { return wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED; }

struct UnmapView {
    void operator()(void* view) const noexcept { UnmapViewOfFile(view); }
};
using View = std::unique_ptr<void, UnmapView>;

UniqueHandle open_process(const std::wstring& name) noexcept {
    const UniqueHandle mapping(OpenFileMappingW(FILE_MAP_READ, FALSE, name.c_str()));
    if (!mapping) return {};
    const View view(MapViewOfFile(mapping.get(), FILE_MAP_READ, 0, 0, sizeof(DWORD)));
    if (!view) return {};
    const DWORD process = *static_cast<const DWORD*>(view.get());
    if (process == 0 || process == GetCurrentProcessId()) return {};
    return UniqueHandle(OpenProcess(SYNCHRONIZE, FALSE, process));
}

}  // namespace

SingleInstance::SingleInstance(std::wstring_view name) {
    const Names names(name);
    mutex_.reset(ipc::create_shared_mutex(names.mutex.c_str()));
    // Not the existence but the ownership counts: quit() holds a handle as
    // well, and for a moment the mutex itself.
    if (!mutex_ || !acquired(WaitForSingleObject(mutex_.get(), 100))) return;
    owned_ = true;

    // An elevated installer of another account must be able to use these.
    ipc::SharedObjectSecurity security(ipc::SharedObject::Mutex);
    process_.reset(CreateFileMappingW(INVALID_HANDLE_VALUE, security.attributes(), PAGE_READWRITE, 0, sizeof(DWORD),
                                      names.process.c_str()));
    if (process_) {
        const View view(MapViewOfFile(process_.get(), FILE_MAP_WRITE, 0, 0, sizeof(DWORD)));
        if (view) *static_cast<DWORD*>(view.get()) = GetCurrentProcessId();
    }
    quit_.reset(CreateEventW(security.attributes(), TRUE, FALSE, names.quit.c_str()));
    if (!quit_) {
        ReleaseMutex(mutex_.get());
        throw std::runtime_error("creating the quit event failed");
    }
    ResetEvent(quit_.get());
}

SingleInstance::~SingleInstance() {
    if (owned_) ReleaseMutex(mutex_.get());
}

bool SingleInstance::quit(std::wstring_view name, std::chrono::milliseconds limit) {
    const Names names(name);
    const UniqueHandle mutex(OpenMutexW(SYNCHRONIZE, FALSE, names.mutex.c_str()));
    if (!mutex) return GetLastError() == ERROR_FILE_NOT_FOUND;

    const auto end = GetTickCount64() + static_cast<ULONGLONG>(limit.count());
    const auto left = [end] {
        const auto now = GetTickCount64();
        return static_cast<DWORD>(end > now ? end - now : 0);
    };
    UniqueHandle process;
    bool asked = false;
    for (;;) {
        if (!asked) {
            // Missing for a moment while the instance is still starting.
            const UniqueHandle event(OpenEventW(EVENT_MODIFY_STATE, FALSE, names.quit.c_str()));
            if (event) {
                process = open_process(names.process);
                asked = SetEvent(event.get()) != FALSE;
            }
        }
        if (acquired(WaitForSingleObject(mutex.get(), asked ? left() : std::min<DWORD>(left(), 50)))) break;
        if (left() == 0) return false;
    }
    ReleaseMutex(mutex.get());
    // Its files are in use until the process has really ended.
    return !process || WaitForSingleObject(process.get(), left()) == WAIT_OBJECT_0;
}

}  // namespace llavon::typo
