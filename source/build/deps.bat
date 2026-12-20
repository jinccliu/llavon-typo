@echo off
setlocal
rem Static libraries for fe.bat and co.bat: deps.bat x64, then deps.bat x86
set ARCH=%1
set VC=vcvars64.bat
if "%ARCH%"=="x86" set VC=vcvarsamd64_x86.bat
set VS=C:\Program Files\Microsoft Visual Studio\18\Community
call "%VS%\VC\Auxiliary\Build\%VC%" -vcvars_ver=14.44 >nul 2>nul
set PATH=%VS%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%VS%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%
set ROOT=%~dp0
set D=%ROOT%..\dl
set P=%ROOT%prefix-%ARCH%
set C=-G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded -DCMAKE_POLICY_DEFAULT_CMP0091=NEW -DBUILD_SHARED_LIBS=OFF "-DCMAKE_INSTALL_PREFIX=%P%" "-DCMAKE_PREFIX_PATH=%P%" -DCMAKE_POLICY_VERSION_MINIMUM=3.5
call :dep ctre "-DCTRE_BUILD_TESTS=OFF -DCTRE_BUILD_PACKAGE=OFF" || exit /b 1
call :dep utfcpp "" || exit /b 1
call :dep yyjson "-DYYJSON_BUILD_TESTS=OFF -DYYJSON_BUILD_MISC=OFF" || exit /b 1
call :dep reflectcpp "-DREFLECTCPP_INSTALL=ON -DREFLECTCPP_USE_VCPKG=OFF -DREFLECTCPP_BUILD_SHARED=OFF -DREFLECTCPP_USE_BUNDLED_DEPENDENCIES=OFF" || exit /b 1
echo BUILD OK %ARCH%
exit /b 0
:dep
echo == %1 %ARCH%
cmake -S "%D%\src_%1" -B "%ROOT%dep-%ARCH%\%1" %C% %~2 >"%ROOT%log-%ARCH%-%1.txt" 2>&1 && cmake --build "%ROOT%dep-%ARCH%\%1" --target install >>"%ROOT%log-%ARCH%-%1.txt" 2>&1
if errorlevel 1 (powershell -NoProfile -Command "Get-Content -LiteralPath '%ROOT%log-%ARCH%-%1.txt' -Tail 25" & exit /b 1)
exit /b 0
