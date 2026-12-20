@echo off
setlocal enabledelayedexpansion
set NAME=%1
set VS=C:\Program Files\Microsoft Visual Studio\18\Community
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" -vcvars_ver=14.44 >nul 2>nul
set PATH=%VS%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%VS%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%
set T=
:more
shift
if not "%1"=="" (set T=!T! %1& goto more)
cmake -S "%~dp0." -B "%~dp0build\%NAME%" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=%~dp0..\build\prefix-x64" >"%~dp0%NAME%.cfg.txt" 2>&1 || (type "%~dp0%NAME%.cfg.txt" & exit /b 1)
cmake --build "%~dp0build\%NAME%" --target %T% || exit /b 1
echo BUILD OK %T%
