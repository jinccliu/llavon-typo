@echo off
rem Asks for administrator rights, then runs install.ps1 next to this file.
if not exist "%~dp0install.ps1" (
  echo Please extract the whole zip file first, then run this file again.
  pause
  exit /b 1
)
set "HERE=%~dp0"
powershell -NoProfile -Command "$sid = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value; Start-Process powershell -Verb RunAs -ArgumentList ('-NoExit -NoProfile -ExecutionPolicy Bypass -File \"' + $env:HERE + 'install.ps1\" -UserSid ' + $sid)" || pause
