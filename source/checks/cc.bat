@echo off
setlocal
set ARCH=%1
set OUT=%2
set VC=vcvars64.bat
if "%ARCH%"=="x86" set VC=vcvarsamd64_x86.bat
set VS=C:\Program Files\Microsoft Visual Studio\18\Community
call "%VS%\VC\Auxiliary\Build\%VC%" -vcvars_ver=14.44 >nul 2>nul
set S=%~dp0..
if not exist "%~dp0o-%ARCH%" mkdir "%~dp0o-%ARCH%"
cd /d "%~dp0o-%ARCH%"
set INC=/I"%S%\ime_typo\frontend\src" /I"%S%\ime_typo\debugger\include" /I"%S%\ime_typo\ipc\include" /external:I"C:\Program Files (x86)\Windows Kits\10\Include\10.0.26100.0\cppwinrt" /external:I"%S%\build\prefix-%ARCH%\include" /external:I"%S%\build\prefix-%ARCH%\include\utf8cpp" /external:W0
set DEF=/DWIN32 /D_WINDOWS /DNOMINMAX /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /DWINVER=0x0A00 /D_WIN32_WINNT=0x0A00 /DNDEBUG
cl /nologo /EHsc /O1 /std:c++latest /MT /W3 /utf-8 %EXTRA% %DEF% %INC% %3 %4 /Fe:%OUT%.exe /link advapi32.lib ole32.lib oleaut32.lib uuid.lib user32.lib WindowsApp.lib shell32.lib gdi32.lib || exit /b 1
echo OK %OUT%
