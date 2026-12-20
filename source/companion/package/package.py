# package.py <out-dir> <x64 dll> <x86 dll> <companion exe> <runtime dir>
# released.json lists the DLLs that earlier packages put in the place of the official ones.
import hashlib, json, pathlib, shutil, sys
here = pathlib.Path(__file__).resolve().parent; out, x64, x86, exe, rt = map(pathlib.Path, sys.argv[1:6])
sha = lambda p: hashlib.sha256(p.read_bytes()).hexdigest().upper()
for d in ("app", "x64", "x86"): (out / d).mkdir(parents=True, exist_ok=True)
shutil.copy2(x64, out / "x64/llavon-typo-ime.dll"); shutil.copy2(x86, out / "x86/llavon-typo-ime.dll"); shutil.copy2(exe, out / "app/llavon-typo.exe")
for p in rt.glob("*.dll"): shutil.copy2(p, out / "app" / p.name)
common = (here / "common.ps1.in").read_text(encoding="utf-8").replace("@X64@", sha(x64)).replace("@X86@", sha(x86)).rstrip()
old = json.loads((here / "released.json").read_text(encoding="utf-8"))
for arch in ("64", "86"): common = common.replace(f"@OLD{arch}@", ", ".join(f"'{h}'" for h in old[f"x{arch}"]))
files = "\n".join(f"    '{p.name}' = '{sha(p)}'" for p in sorted((out / "app").iterdir()))
for name in ("install", "uninstall"):
    text = (here / f"{name}.ps1.in").read_text(encoding="utf-8").replace("@COMMON@", common).replace("@FILES@", files)
    (out / f"{name}.ps1").write_bytes(b"\xef\xbb\xbf" + text.replace("\r\n", "\n").replace("\n", "\r\n").encode("utf-8"))
    cmd = (here / "launcher.cmd.in").read_text(encoding="ascii").replace("@NAME@", name)
    (out / f"{name}.cmd").write_bytes(cmd.replace("\r\n", "\n").replace("\n", "\r\n").encode("ascii"))
shutil.copy2(here / "readme.txt", out / "請先看我.txt")
print("x64", sha(x64), "\nx86", sha(x86), "\nexe", sha(exe))
