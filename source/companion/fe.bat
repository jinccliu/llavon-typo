@echo off
setlocal enabledelayedexpansion
set ARCH=%1
set NAME=%2
set VC=vcvars64.bat
if "%ARCH%"=="x86" set VC=vcvarsamd64_x86.bat
set VS=C:\Program Files\Microsoft Visual Studio\18\Community
call "%VS%\VC\Auxiliary\Build\%VC%" -vcvars_ver=14.44 >nul 2>nul
set PATH=%VS%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%VS%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%
set ROOT=%~dp0..\build\
set P=%ROOT%prefix-%ARCH%
set T=
shift
:more
shift
if not "%1"=="" (set T=!T! %1& goto more)
cmake -S "%~dp0..\ime_typo" -B "%ROOT%%NAME%-%ARCH%" -G Ninja -DCMAKE_BUILD_TYPE=Release -DLLAVON_IME_FRONTEND_ONLY=ON -DVCPKG_TARGET_TRIPLET=%ARCH%-windows-static -DBUILD_TESTING=ON "-DCMAKE_PREFIX_PATH=%P%" "-Dcppwinrt_DIR=%ROOT%shim\cppwinrt" >"%ROOT%%NAME%-%ARCH%.cfg.txt" 2>&1 || (type "%ROOT%%NAME%-%ARCH%.cfg.txt" & exit /b 1)
cmake --build "%ROOT%%NAME%-%ARCH%" --target %T% || exit /b 1
echo BUILD OK %ARCH% %T%
