// Lists what Windows offers for Chinese (Taiwan) and which one is active. Reads only.
#include <windows.h>
#include <msctf.h>
#include <cstdio>
#include <string>
static std::string u8(const wchar_t* s) { char b[512]{}; WideCharToMultiByte(CP_UTF8, 0, s, -1, b, 512, nullptr, nullptr); return b; }
int main() {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ITfInputProcessorProfiles* p = nullptr; ITfInputProcessorProfileMgr* m = nullptr;
    if (FAILED(CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&p))) || FAILED(p->QueryInterface(&m))) return 1;
    IEnumTfInputProcessorProfiles* e = nullptr; if (FAILED(m->EnumProfiles(0x0404, &e))) return 2;
    TF_INPUTPROCESSORPROFILE x; ULONG n = 0;
    while (e->Next(1, &x, &n) == S_OK && n) { if (x.dwProfileType != TF_PROFILETYPE_INPUTPROCESSOR) continue;
        BSTR d = nullptr; p->GetLanguageProfileDescription(x.clsid, x.langid, x.guidProfile, &d); wchar_t c[64]; StringFromGUID2(x.clsid, c, 64);
        IUnknown* o = nullptr; const HRESULT hr = (x.dwFlags & TF_IPP_FLAG_ENABLED) ? CoCreateInstance(x.clsid, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&o)) : S_FALSE;
        std::printf("%s %s enabled=%d active=%d create=0x%08lX\n", u8(c).c_str(), d ? u8(d).c_str() : "?", !!(x.dwFlags & TF_IPP_FLAG_ENABLED), !!(x.dwFlags & TF_IPP_FLAG_ACTIVE), hr); if (o) o->Release(); }
    return 0;
}
