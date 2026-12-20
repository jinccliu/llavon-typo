// live <dll> [gone]: types one sentence into a private document of this process
// with that input method, which need not be registered. Never commits.
//
// Its requests reach the real service through a relay that answers for the
// input mode itself, as that one is shared with everything the user types, and
// that keeps commits back. With "gone" there is no service at all.
#include <windows.h>
#include <msctf.h>
#include <winrt/base.h>
#include <chrono>
#include <cstdio>
#include <functional>
#include <stdexcept>
#include <atomic>
#include <thread>
#include <vector>
#include <llavon-ipc/pipe_security.hpp>
#include <string>
using namespace std::chrono_literals; using Clock = std::chrono::steady_clock;
static std::string u8(std::wstring_view t) { std::string o(t.size() * 4 + 1, 0); o.resize(WideCharToMultiByte(CP_UTF8, 0, t.data(), (int)t.size(), o.data(), (int)o.size(), nullptr, nullptr)); return o; }
static void check(HRESULT hr, const char* what) { if (FAILED(hr)) { char b[200]; std::snprintf(b, 200, "%s 0x%08lX", what, hr); throw std::runtime_error(b); } }
static void pump() { MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); } }
static bool until(const std::function<bool()>& done, std::chrono::milliseconds limit) { const auto end = Clock::now() + limit; for (;;) { pump(); if (done()) return true; if (Clock::now() > end) return false; MsgWaitForMultipleObjects(0, nullptr, FALSE, 5, QS_ALLINPUT); } }
struct Edit : winrt::implements<Edit, ITfEditSession> { std::function<void(TfEditCookie)> f; STDMETHODIMP DoEditSession(TfEditCookie c) override { f(c); return S_OK; } };
struct Owner : winrt::implements<Owner, ITfContextOwner> {
    HWND window = nullptr;
    STDMETHODIMP GetACPFromPoint(const POINT*, DWORD, LONG*) override { return E_NOTIMPL; }
    STDMETHODIMP GetTextExt(LONG a, LONG b, RECT* r, BOOL* c) override { *r = {300 + a * 20, 400, 300 + b * 20, 424}; *c = FALSE; return S_OK; }
    STDMETHODIMP GetScreenExt(RECT* r) override { *r = {0, 0, 1000, 1000}; return S_OK; }
    STDMETHODIMP GetStatus(TF_STATUS* s) override { *s = {}; return S_OK; }
    STDMETHODIMP GetWnd(HWND* w) override { *w = window; return S_OK; }
    STDMETHODIMP GetAttribute(REFGUID, VARIANT* v) override { VariantInit(v); return S_OK; }
};
struct Keys : winrt::implements<Keys, ITfKeystrokeMgr> {
    STDMETHODIMP AdviseKeyEventSink(TfClientId, ITfKeyEventSink*, BOOL) override { return S_OK; } STDMETHODIMP UnadviseKeyEventSink(TfClientId) override { return S_OK; }
    STDMETHODIMP GetForeground(CLSID*) override { return E_NOTIMPL; } STDMETHODIMP TestKeyDown(WPARAM, LPARAM, BOOL*) override { return E_NOTIMPL; } STDMETHODIMP TestKeyUp(WPARAM, LPARAM, BOOL*) override { return E_NOTIMPL; }
    STDMETHODIMP KeyDown(WPARAM, LPARAM, BOOL*) override { return E_NOTIMPL; } STDMETHODIMP KeyUp(WPARAM, LPARAM, BOOL*) override { return E_NOTIMPL; } STDMETHODIMP GetPreservedKey(ITfContext*, const TF_PRESERVEDKEY*, GUID*) override { return E_NOTIMPL; }
    STDMETHODIMP IsPreservedKey(REFGUID, const TF_PRESERVEDKEY*, BOOL*) override { return E_NOTIMPL; } STDMETHODIMP PreserveKey(TfClientId, REFGUID, const TF_PRESERVEDKEY*, const WCHAR*, ULONG) override { return E_NOTIMPL; }
    STDMETHODIMP UnpreserveKey(REFGUID, const TF_PRESERVEDKEY*) override { return E_NOTIMPL; } STDMETHODIMP SetPreservedKeyDescription(REFGUID, const WCHAR*, ULONG) override { return E_NOTIMPL; }
    STDMETHODIMP GetPreservedKeyDescription(REFGUID, BSTR*) override { return E_NOTIMPL; } STDMETHODIMP SimulatePreservedKey(ITfContext*, REFGUID, BOOL*) override { return E_NOTIMPL; }
};
struct Threads : winrt::implements<Threads, ITfThreadMgr> {
    winrt::com_ptr<ITfThreadMgrEx> r; winrt::com_ptr<Keys> k = winrt::make_self<Keys>(); explicit Threads(winrt::com_ptr<ITfThreadMgrEx> x) : r(std::move(x)) {}
    STDMETHODIMP Activate(TfClientId* c) override { return r->Activate(c); } STDMETHODIMP Deactivate() override { return r->Deactivate(); } STDMETHODIMP CreateDocumentMgr(ITfDocumentMgr** d) override { return r->CreateDocumentMgr(d); }
    STDMETHODIMP EnumDocumentMgrs(IEnumTfDocumentMgrs** a) override { return r->EnumDocumentMgrs(a); } STDMETHODIMP GetFocus(ITfDocumentMgr** f) override { return r->GetFocus(f); } STDMETHODIMP SetFocus(ITfDocumentMgr* f) override { return r->SetFocus(f); }
    STDMETHODIMP AssociateFocus(HWND w, ITfDocumentMgr* f, ITfDocumentMgr** p) override { return r->AssociateFocus(w, f, p); } STDMETHODIMP IsThreadFocus(BOOL* f) override { return r->IsThreadFocus(f); }
    STDMETHODIMP GetFunctionProvider(REFCLSID i, ITfFunctionProvider** p) override { return r->GetFunctionProvider(i, p); } STDMETHODIMP EnumFunctionProviders(IEnumTfFunctionProviders** a) override { return r->EnumFunctionProviders(a); }
    STDMETHODIMP GetGlobalCompartment(ITfCompartmentMgr** c) override { return r->GetGlobalCompartment(c); }
    std::int32_t query_interface_tearoff(const winrt::guid& i, void** o) const noexcept override { if (i == winrt::guid_of<ITfKeystrokeMgr>()) return k->QueryInterface(i, o); return r->QueryInterface(i, o); }
};
static std::wstring relay_name, service_name; static bool gone = false; static int predictions = 0; static std::atomic<int> toggles = 0;
static bool all(HANDLE h, bool write, void* data, DWORD size) { auto* p = static_cast<char*>(data); while (size) { DWORD n = 0; if (!(write ? WriteFile(h, p, size, &n, nullptr) : ReadFile(h, p, size, &n, nullptr)) || !n) return false; p += n; size -= n; } return true; }
static void relay(HANDLE client) {
    const HANDLE service = CreateFileW(service_name.c_str(), llavon::ipc::pipe_client_read_write_access, 0, nullptr, OPEN_EXISTING, llavon::ipc::pipe_client_security_flags, nullptr);
    std::vector<char> buffer(1 << 16); DWORD n = 0;
    const auto pass = [&](void* data, DWORD size) { return all(service, false, data, size) && all(client, true, data, size); };
    while (service != INVALID_HANDLE_VALUE && ReadFile(client, buffer.data(), (DWORD)buffer.size(), &n, nullptr) && n) {
        const char command = buffer[0];
        if (command == 2 || command == 3) { toggles += command == 2; char chinese = 0; if (!all(client, true, &chinese, 1)) break; continue; }
        if (command == 5 || command == 6) { std::puts("  (a commit was kept back)"); continue; }
        if (!all(service, true, buffer.data(), n)) break;
        if (command == 4) { char ok; if (!pass(&ok, 1)) break; }
        if (command == 1) { ++predictions; std::uint32_t count = 0; bool good = pass(&count, 4); for (; good && count; --count) { std::uint32_t c = 0; good = pass(&c, 4) && c <= 4096; std::vector<char32_t> v(c); good = good && (!c || pass(v.data(), c * 4)); } if (!good) break; }
    }
    if (service != INVALID_HANDLE_VALUE) CloseHandle(service); DisconnectNamedPipe(client); CloseHandle(client);
}
static void serve() { for (;;) { const HANDLE h = CreateNamedPipeW(relay_name.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_REJECT_REMOTE_CLIENTS, PIPE_UNLIMITED_INSTANCES, 1 << 16, 1 << 16, 0, nullptr); if (h == INVALID_HANDLE_VALUE) return; if (ConnectNamedPipe(h, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED) std::thread(relay, h).detach(); else CloseHandle(h); } }
static HANDLE WINAPI open(LPCWSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD how, DWORD flags, HANDLE t) {
    if (_wcsicmp(name, service_name.c_str()) == 0) { if (gone) { SetLastError(ERROR_FILE_NOT_FOUND); return INVALID_HANDLE_VALUE; } for (int i = 0; i < 100; ++i) { const HANDLE h = CreateFileW(relay_name.c_str(), access, share, sa, how, flags, t); if (h != INVALID_HANDLE_VALUE) return h; Sleep(5); } return INVALID_HANDLE_VALUE; }
    return CreateFileW(name, access, share, sa, how, flags, t);
}
static void redirect(HMODULE m) {
    auto* base = reinterpret_cast<BYTE*>(m); const auto& d = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew)->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT]; int done = 0;
    for (auto* i = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + d.VirtualAddress); i->Name; ++i) for (auto *n = reinterpret_cast<IMAGE_THUNK_DATA*>(base + i->OriginalFirstThunk), *f = reinterpret_cast<IMAGE_THUNK_DATA*>(base + i->FirstThunk); n->u1.AddressOfData; ++n, ++f)
        if (!IMAGE_SNAP_BY_ORDINAL(n->u1.Ordinal) && !strcmp(reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + n->u1.AddressOfData)->Name, "CreateFileW")) { DWORD old; VirtualProtect(f, sizeof(*f), PAGE_READWRITE, &old); f->u1.Function = reinterpret_cast<ULONG_PTR>(&open); VirtualProtect(f, sizeof(*f), old, &old); ++done; }
    if (!done) throw std::runtime_error("the relay cannot be put in between");
}
static HWND hint() { const HWND w = FindWindowW(L"LlavonTypoHintWindow", nullptr); return w && IsWindowVisible(w) ? w : nullptr; }
int wmain(int argc, wchar_t** argv) try {
    if (argc < 2) return 2;
    gone = argc > 2; service_name = llavon::ipc::session_pipe_name(L"llavon-ime"); relay_name = L"\\\\.\\pipe\\llavon-live-" + std::to_wstring(GetCurrentProcessId()); std::thread(serve).detach();
    if (gone) SetEnvironmentVariableW(L"LLAVON_IME_SERVICE_PATH", L"C:\\does not exist\\x.exe");
    SetConsoleOutputCP(CP_UTF8); CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    winrt::com_ptr<ITfThreadMgrEx> threads; TfClientId app = 0;
    check(CoCreateInstance(CLSID_TF_ThreadMgr, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(threads.put())), "thread manager");
    check(threads->ActivateEx(&app, TF_TMAE_NOACTIVATETIP), "ActivateEx");
    winrt::com_ptr<ITfDocumentMgr> manager; winrt::com_ptr<ITfContext> context; TfEditCookie cookie = 0; DWORD sink = 0;
    check(threads->CreateDocumentMgr(manager.put()), "document"); check(manager->CreateContext(app, 0, nullptr, context.put(), &cookie), "context"); check(manager->Push(context.get()), "push");
    const auto owner = winrt::make_self<Owner>(); check(context.as<ITfSource>()->AdviseSink(IID_ITfContextOwner, owner.get(), &sink), "owner");
    check(threads->SetFocus(manager.get()), "focus");
    const GUID clsid = {0xFECE27BA, 0xCD28, 0x4B7B, {0xA7, 0xA5, 0x1E, 0x3D, 0x57, 0xA2, 0xE4, 0x73}};
    winrt::com_ptr<ITfTextInputProcessorEx> service; TfClientId client = 0;
    const HMODULE module = LoadLibraryExW(argv[1], nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32); if (!module) throw std::runtime_error("the DLL cannot be loaded"); redirect(module);
    winrt::com_ptr<IClassFactory> factory; using Get = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, void**);
    check(reinterpret_cast<Get>(GetProcAddress(module, "DllGetClassObject"))(clsid, IID_PPV_ARGS(factory.put())), "class object"); check(factory->CreateInstance(nullptr, IID_PPV_ARGS(service.put())), "the input method");
    check(threads.as<ITfClientId>()->GetClientId(clsid, &client), "client id");
    check(service->ActivateEx(winrt::make<Threads>(threads).get(), client, 0), "activating it");
    until([] { return false; }, 1500ms);
    std::printf("official DLL in this process: %d\n", GetModuleHandleW(L"llavon-ime.dll") != nullptr);
    winrt::com_ptr<ITfCompartment> open; VARIANT value; VariantInit(&value);
    if (SUCCEEDED(threads.as<ITfCompartmentMgr>()->GetCompartment(GUID_COMPARTMENT_KEYBOARD_OPENCLOSE, open.put())) && open->GetValue(&value) == S_OK) std::printf("Chinese mode: %ld\n", value.lVal);
    const auto keys = service.as<ITfKeyEventSink>();
    const auto key = [&](WPARAM k) { const LPARAM l = 1 | (LPARAM(MapVirtualKeyW((UINT)k, MAPVK_VK_TO_VSC)) << 16); BOOL t = FALSE, e = FALSE; check(keys->OnTestKeyDown(context.get(), k, l, &t), "TestKeyDown"); if (t) check(keys->OnKeyDown(context.get(), k, l, &e), "KeyDown"); pump(); return e != FALSE; };
    const auto text = [&] {
        std::wstring out; const auto session = winrt::make_self<Edit>(); session->f = [&](TfEditCookie c) { winrt::com_ptr<ITfRange> a, b; context->GetStart(c, a.put()); context->GetEnd(c, b.put()); a->ShiftEndToRange(c, b.get(), TF_ANCHOR_END); wchar_t buffer[256]; ULONG n = 0; a->GetText(c, 0, buffer, 256, &n); out.assign(buffer, n); };
        HRESULT r = 0; context->RequestEditSession(app, session.get(), TF_ES_SYNC | TF_ES_READ, &r); return out; };
    for (int round = 0; round < (gone ? 1 : 3); ++round) {
        int eaten = 0, sent = 0;
        for (const int k : std::initializer_list<int>{'J', 'I', '3', 'R', 'U', 'P', ' ', 'W', 'U', '0', ' ', 'A', 'O', '4', 'U', int{VK_OEM_PERIOD}, '3', 'D', 'J', int{VK_OEM_2}, '4'}) { ++sent; eaten += key(k); until([] { return false; }, 40ms); }
        const auto last = Clock::now();
        const bool shown = until([] { return hint() != nullptr; }, gone ? 1s : 12s);
        const double waited = std::chrono::duration<double, std::milli>(Clock::now() - last).count();
        std::printf("round %d: %d of %d keys taken, text %s, hint %s after %.0f ms\n", round + 1, eaten, sent, u8(text()).c_str(), shown ? "shown" : "NOT shown", waited);
        until([] { return false; }, 400ms);
        bool took = key(VK_TAB); until([] { return false; }, 300ms); std::printf("  Tab (%d): %s, hint gone %d\n", took, u8(text()).c_str(), !hint());
        took = key(VK_TAB); until([] { return false; }, 300ms); std::printf("  Tab again (%d): %s\n", took, u8(text()).c_str());
        key(VK_ESCAPE); until([] { return false; }, 200ms); std::printf("  Esc: \"%s\"\n", u8(text()).c_str());
    }
    // Asks for the user's real setting; the relay answers, so nothing switches.
    for (const auto& [name, scan] : {std::pair{"left", 0x2A}, std::pair{"right", 0x36}}) {
        const int before = toggles; const LPARAM down = 1 | (LPARAM(scan) << 16), up = down | LPARAM(0xC0000000); BOOL t = FALSE, e = FALSE;
        keys->OnTestKeyDown(context.get(), VK_SHIFT, down, &t); if (t) keys->OnKeyDown(context.get(), VK_SHIFT, down, &e); pump();
        keys->OnTestKeyUp(context.get(), VK_SHIFT, up, &t); if (t) keys->OnKeyUp(context.get(), VK_SHIFT, up, &e); until([] { return false; }, 400ms);
        std::printf("a tap of the %s Shift asks to switch: %d\n", name, toggles - before);
    }
    std::printf("conversions by the service: %d\n", predictions); std::fflush(stdout);
    manager->Pop(TF_POPF_ALL); service->Deactivate(); service = nullptr; threads->Deactivate(); return 0;
} catch (const std::exception& e) { std::printf("failed: %s\n", e.what()); return 1; }
