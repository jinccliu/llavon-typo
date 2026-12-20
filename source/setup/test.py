# test.py <setup.exe> <test build of it> <package directory> <installer test directory>
#
# The last one is the directory that checks/installer-scenarios.ps1 describes.
# Needs no administrator; the registry is only written below
# HKCU\Software\LlavonTypoInstallTest. Console windows appear for a moment.
import ctypes, os, re, pathlib, shutil, subprocess, sys, tempfile, time, winreg
from ctypes import wintypes as w

setup, test_setup, package, root = (pathlib.Path(a).resolve() for a in sys.argv[1:5])
bad = 0
def check(what, ok, more=""):
    global bad; bad += not ok; print("PASS" if ok else "FAIL", what, more if not ok else "")

# unpacking gives exactly the package
with tempfile.TemporaryDirectory() as t:
    out = pathlib.Path(t) / "有 空白 (1)"
    check("extract", subprocess.run([setup, "--extract", out]).returncode == 0)
    files = lambda d: {p.relative_to(d): p.read_bytes() for p in d.rglob("*") if p.is_file() and p.suffix != ".cmd"}
    check("the same files as the package", files(out) == files(package) and len(files(out)) > 40)

k = ctypes.WinDLL("kernel32", use_last_error=True)
class Coord(ctypes.Structure): _fields_ = [("x", w.SHORT), ("y", w.SHORT)]
class Info(ctypes.Structure): _fields_ = [("size", Coord), ("cursor", Coord), ("attributes", w.WORD), ("window", w.SMALL_RECT), ("maximum", Coord)]
class Key(ctypes.Structure): _fields_ = [("type", w.WORD), ("down", w.BOOL), ("repeat", w.WORD), ("key", w.WORD), ("scan", w.WORD), ("char", w.WCHAR), ("state", w.DWORD)]
k.CreateFileW.restype = w.HANDLE; k.CreateFileW.argtypes = [w.LPCWSTR, w.DWORD, w.DWORD, w.LPVOID, w.DWORD, w.DWORD, w.HANDLE]
k.ReadConsoleOutputCharacterW.argtypes = [w.HANDLE, w.LPWSTR, w.DWORD, Coord, ctypes.POINTER(w.DWORD)]
k.GetConsoleScreenBufferInfo.argtypes = [w.HANDLE, ctypes.POINTER(Info)]; k.WriteConsoleInputW.argtypes = [w.HANDLE, ctypes.POINTER(Key), w.DWORD, ctypes.POINTER(w.DWORD)]; k.CloseHandle.argtypes = [w.HANDLE]

def screen(pid):
    """What the console window of that process shows."""
    k.FreeConsole()
    if not k.AttachConsole(pid): return ""
    h = k.CreateFileW("CONOUT$", 0xC0000000, 3, None, 3, 0, None); i = Info(); text = ""
    if k.GetConsoleScreenBufferInfo(h, ctypes.byref(i)):
        for y in range(i.cursor.y + 1):
            line = ctypes.create_unicode_buffer(i.size.x + 1); n = w.DWORD()
            k.ReadConsoleOutputCharacterW(h, line, i.size.x, Coord(0, y), ctypes.byref(n)); text += line.value.rstrip() + "\n"
    k.CloseHandle(h); return text
def ctrl_c(pid):
    k.FreeConsole(); k.AttachConsole(pid); k.SetConsoleCtrlHandler(None, 1); k.GenerateConsoleCtrlEvent(0, 0); time.sleep(0.3); k.FreeConsole(); k.SetConsoleCtrlHandler(None, 0)
def enter():
    h = k.CreateFileW("CONIN$", 0xC0000000, 3, None, 3, 0, None); n = w.DWORD()
    for down in (1, 0): k.WriteConsoleInputW(h, ctypes.byref(Key(1, down, 1, 13, 28, "\r", 0)), 1, ctypes.byref(n))
    k.CloseHandle(h)

BASE = r"Software\LlavonTypoInstallTest"
def delete(key):
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, key, 0, winreg.KEY_ALL_ACCESS) as h: names = [winreg.EnumKey(h, i) for i in range(winreg.QueryInfoKey(h)[0])]
    except FileNotFoundError: return
    for n in names: delete(key + "\\" + n)
    winreg.DeleteKey(winreg.HKEY_CURRENT_USER, key)
def server(arch):
    try: return winreg.QueryValue(winreg.HKEY_CURRENT_USER, rf"{BASE}\{arch}\Software\Classes\CLSID\{{FECE27BA-CD28-4B7B-A7A5-1E3D57A2E473}}\InprocServer32")
    except FileNotFoundError: return None

t = root / "setup t"; shutil.rmtree(t, ignore_errors=True); delete(BASE)
llavon = t / "Llavon IME"; (llavon / "bin/x86").mkdir(parents=True); (llavon / "tables").mkdir(); (t / "startup").mkdir()
for n in ("bin/llavon-ime-service.exe", "tables/bopomofo_char.json", "tables/tokenizer-v2.json"): (llavon / n).write_text("{}")
for arch, dll in (("x64", "bin/llavon-ime.dll"), ("x86", "bin/x86/llavon-ime.dll")):
    shutil.copy(root / "fix" / arch / "orig.dll", llavon / dll)
    winreg.SetValue(winreg.HKEY_CURRENT_USER, rf"{BASE}\{arch}\Software\Classes\CLSID\{{C262415B-2D5F-4DA8-A7F5-0798802ECFAC}}\InprocServer32", winreg.REG_SZ, str(llavon / dll))
winreg.CreateKey(winreg.HKEY_CURRENT_USER, BASE + r"\user\Software")
os.environ["LLAVON_SETUP_TEST_ARGUMENTS"] = f'-App "{t}\\Llavon Typo" -Ime "{t}\\Llavon Typo IME" -Startup "{t}\\startup" -TestRoot "{root}"'
# A module and a profiler of the user's must not get into the elevated PowerShell.
evil = t / "modules" / "evil"; evil.mkdir(parents=True); loaded = t / "loaded.txt"
(evil / "evil.psm1").write_text(f"'x' | Out-File '{loaded}'; function Get-FileHash {{ }}; Export-ModuleMember Get-FileHash")
(evil / "evil.psd1").write_text("@{ ModuleVersion = '1.0'; RootModule = 'evil.psm1'; FunctionsToExport = @('Get-FileHash') }")
os.environ["PSModulePath"] = str(t / "modules") + ";" + os.environ.get("PSModulePath", "")

folders = []
def act(action, sid="S-1-5-21-1-2-3-1001"):
    p = subprocess.Popen([test_setup, action, sid]); text = ""; end = time.time() + 120
    # Users cannot list that directory, but they can ask for a known name.
    line = subprocess.run(["powershell", "-NoProfile", "-Command", f"for ($i = 0; $i -lt 100; $i++) {{ $c = Get-CimInstance Win32_Process -Filter 'ParentProcessId={p.pid}' | Where-Object Name -eq powershell.exe; if ($c) {{ $c.CommandLine; break }}; Start-Sleep -Milliseconds 50 }}"], capture_output=True, text=True, stdin=subprocess.DEVNULL).stdout
    found = re.search(r'-File "([^"]+)\\\w+\.ps1"', line); folders.append(pathlib.Path(found[1]) if found else None)
    check("  it runs from a directory of its own", bool(found) and folders[-1].is_dir(), line)
    # Ctrl+C in the middle and, below, at the end: both go to everything in that console.
    ctrl_c(p.pid)
    while time.time() < end and "按 Enter" not in text and p.poll() is None: time.sleep(0.3); text = screen(p.pid)
    time.sleep(0.3)
    if p.poll() is None: ctrl_c(p.pid); check("  Ctrl+C at the end does not close it", p.poll() is None)
    if p.poll() is None: screen(p.pid); enter()
    k.FreeConsole()
    try: code = p.wait(15)
    except subprocess.TimeoutExpired: p.kill(); code = "did not end"
    print("    | " + "\n    | ".join(l for l in text.splitlines() if l.strip())); return code, text

code, text = act("--install")
check("install", code == 0 and "完成。請登出" in text, code)
check("both registered", all(server(a) and pathlib.Path(server(a)).is_file() for a in ("x64", "x86")))
check("the companion and the startup link are there", (t / "Llavon Typo/llavon-typo.exe").is_file() and any((t / "startup").iterdir()))
check("nothing of the user's was loaded", not loaded.exists())
code, text = act("--install"); check("install again", code == 0, code)
code, text = act("--uninstall"); check("uninstall", code == 0 and not server("x64") and not server("x86") and not (t / "Llavon Typo").exists() and not (t / "Llavon Typo IME").exists(), code)
(llavon / "bin/llavon-ime-service.exe").unlink()
code, text = act("--install"); check("without the official one it stops and says so", code == 1 and "找不到拉風輸入法" in text and not server("x64"), code)
check("nothing is left in the Windows temp directory", len(folders) == 4 and not [p for p in folders if not p or p.exists()])
shutil.rmtree(t, ignore_errors=True); delete(BASE)
print("failures:", bad); sys.exit(bad != 0)
