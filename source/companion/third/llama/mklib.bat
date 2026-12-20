@echo off
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" -vcvars_ver=14.44 >nul
cd /d "%~dp0"
for %%n in (llama ggml ggml-base) do (
  dumpbin /nologo /exports rt\%%n.dll > %%n.exp.txt
  powershell -NoProfile -Command "$l=Get-Content '%%n.exp.txt'; $o=@('LIBRARY %%n.dll','EXPORTS'); foreach($x in $l){ if($x -match '^\s+\d+\s+[0-9A-F]+\s+[0-9A-F]{8}\s+(\S+)'){ $o+=('  '+$Matches[1]) } }; $o | Set-Content -Encoding ascii '%%n.def'"
  lib /nologo /def:%%n.def /machine:x64 /out:%%n.lib >nul
)
for %%n in (llama ggml ggml-base) do find /c "  " %%n.def
dumpbin /nologo /dependents rt\llama.dll | findstr /i dll
dumpbin /nologo /dependents rt\ggml-vulkan.dll | findstr /i dll
dumpbin /nologo /dependents rt\ggml.dll | findstr /i dll
