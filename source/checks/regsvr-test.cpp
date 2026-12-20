// Stands in for regsvr32 in the installer tests: the same arguments, but the
// DLL registers itself below HKCU\Software\LlavonTypoInstallTest\<arch> in the
// place of HKEY_LOCAL_MACHINE. Needs no administrator and changes nothing real.
#include <windows.h>
#include <msctf.h>
#include <cstdio>
#include <string>
#include <string_view>
int wmain(int argc, wchar_t** argv) {
    bool remove = false; std::wstring library;
    for (int i = 1; i < argc; ++i) { const std::wstring_view a = argv[i]; if (a == L"/u") remove = true; else if (a != L"/s") library = a; }
    const wchar_t* arch = sizeof(void*) == 8 ? L"x64" : L"x86";
    wchar_t fail[32]{}; GetEnvironmentVariableW(L"LLAVON_TEST_REGSVR_FAIL", fail, 32);
    if (!remove && std::wstring_view(fail) == arch) return 5;
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 2;
    // Keeps msctf and its classes loaded: they cannot be looked up any more below.
    ITfInputProcessorProfiles* profiles = nullptr; ITfCategoryMgr* categories = nullptr;
    if (FAILED(CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&profiles))) ||
        FAILED(CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&categories)))) return 2;
    const HMODULE module = LoadLibraryExW(library.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!module) return 3;
    using Entry = HRESULT(STDAPICALLTYPE*)();
    const auto entry = reinterpret_cast<Entry>(GetProcAddress(module, remove ? "DllUnregisterServer" : "DllRegisterServer"));
    if (!entry) return 4;
    HKEY key = nullptr; const std::wstring name = std::wstring(L"Software\\LlavonTypoInstallTest\\") + arch;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, name.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &key, nullptr) != ERROR_SUCCESS ||
        RegOverridePredefKey(HKEY_LOCAL_MACHINE, key) != ERROR_SUCCESS) return 2;
    const HRESULT result = entry();
    RegOverridePredefKey(HKEY_LOCAL_MACHINE, nullptr); RegCloseKey(key);
    if (FAILED(result)) { std::printf("%s 0x%08lX\n", remove ? "unregister" : "register", static_cast<unsigned long>(result)); return 5; }
    return 0;
}
