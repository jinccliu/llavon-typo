// Whether the programs in an AppContainer that run right now may read the
// setting for the left Shift: the access check of Windows with their own token.
#include <windows.h>
#include <tlhelp32.h>
#include <aclapi.h>
#include <cstdio>
int wmain() {
    HKEY k = nullptr; if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Llavon Typo", 0, READ_CONTROL, &k)) { std::puts("no key"); return 1; }
    PSECURITY_DESCRIPTOR sd = nullptr; if (GetSecurityInfo(k, SE_REGISTRY_KEY, OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION | LABEL_SECURITY_INFORMATION, nullptr, nullptr, nullptr, nullptr, &sd)) return 2;
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0); PROCESSENTRY32W e{sizeof(e)}; GENERIC_MAPPING map{KEY_READ, KEY_WRITE, KEY_EXECUTE, KEY_ALL_ACCESS};
    for (BOOL more = Process32FirstW(snap, &e); more; more = Process32NextW(snap, &e)) {
        const HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID); HANDLE t = nullptr, i = nullptr; DWORD boxed = 0, n = 0;
        if (p && OpenProcessToken(p, TOKEN_QUERY | TOKEN_DUPLICATE, &t) && GetTokenInformation(t, TokenIsAppContainer, &boxed, 4, &n) && boxed && DuplicateToken(t, SecurityImpersonation, &i)) {
            PRIVILEGE_SET ps; DWORD pn = sizeof(ps), granted = 0; BOOL ok = FALSE; const BOOL ran = AccessCheck(sd, i, KEY_QUERY_VALUE, &map, &ps, &pn, &granted, &ok);
            DWORD lpac = 0, m = 0; BYTE il[64]; GetTokenInformation(t, (TOKEN_INFORMATION_CLASS)46, &lpac, 4, &m); GetTokenInformation(t, TokenIntegrityLevel, il, 64, &m); const PSID sid = ((TOKEN_MANDATORY_LABEL*)il)->Label.Sid;
            std::printf("%lu (parent %lu) lpac=%lu restricted=%d integrity=0x%lX %ls: %s\n", e.th32ProcessID, e.th32ParentProcessID, lpac, IsTokenRestricted(t), *GetSidSubAuthority(sid, 0), e.szExeFile, !ran ? "check failed" : ok ? "may read" : "DENIED");
        }
        if (i) CloseHandle(i); if (t) CloseHandle(t); if (p) CloseHandle(p);
    }
}
