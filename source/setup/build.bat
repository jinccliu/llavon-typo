@echo off
rem build.bat <package directory> <output.exe> [test]
setlocal
set VS=C:\Program Files\Microsoft Visual Studio\18\Community
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" -vcvars_ver=14.44 >nul 2>nul
set DEF=
if "%3"=="test" set DEF=/DSETUP_TEST
set OUT=%~f2
set PACKAGE=%~f1
cd /d "%~dp0"
python pack.py "%PACKAGE%" payload.bin || exit /b 1
rc /nologo /c65001 /fo setup.res setup.rc || exit /b 1
cl /nologo /std:c++latest /EHsc /O1 /MT /W4 /WX /utf-8 /permissive- /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN /D_CRT_SECURE_NO_WARNINGS /DWINVER=0x0A00 /D_WIN32_WINNT=0x0A00 %DEF% setup.cpp setup.res /Fe:"%OUT%" /link /SUBSYSTEM:WINDOWS /DEPENDENTLOADFLAG:0x800 advapi32.lib cabinet.lib comctl32.lib ole32.lib shell32.lib user32.lib wtsapi32.lib || exit /b 1
del setup.obj setup.res payload.bin
echo OK %OUT%
