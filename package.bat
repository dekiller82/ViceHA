@echo off
rem Builds ViceHA.asi and makes release\ViceHA-<version>.zip, the manual install: a mods folder ready to copy
rem (ViceHA.asi, ViceHA.manifest.ini, ViceHA.ini, and ViceHook.dll when dist\ViceHook.dll was built by build-all.bat), the blueprints and
rem INSTALL.txt.
setlocal
cd /d "%~dp0"
call "%~dp0build.bat" < nul || exit /b 1
for /f tokens^=2^ delims^=^" %%V in ('findstr /C:"kVersion = " "%~dp0src\viceha.cpp"') do set "VER=%%V"
set "OUT=release\ViceHA-%VER%"
if exist "%OUT%" rmdir /s /q "%OUT%"
mkdir "%OUT%\mods" || exit /b 1
mkdir "%OUT%\blueprints" || exit /b 1
copy /y build\ViceHA.asi "%OUT%\mods\" >nul || exit /b 1
rem ViceHA.manifest.ini (read by ViceHook 0.21.0 and newer): the same text ViceHA Setup writes (installer\src\install.rs).
> "%OUT%\mods\ViceHA.manifest.ini" (
  echo ; Read by ViceHook ^(0.21.0 and newer^). Written by ViceHA Setup.
  echo [plugin]
  echo min_vicehook = 0.9.0
  echo version = %VER%
  echo github = dekiller82/ViceHA
  echo asset = ViceHA-Setup.exe
) || exit /b 1
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\ini-template.ps1" -Cpp "%~dp0src\viceha.cpp" -Out "%OUT%\mods\ViceHA.ini" || exit /b 1
if exist dist\ViceHook.dll (
  copy /y dist\ViceHook.dll "%OUT%\mods\" >nul
  copy /y installer\licenses\ViceHook-LICENSE.txt "%OUT%\mods\" >nul
) else (
  echo Note: dist\ViceHook.dll isn't built ^(build-all.bat does that^), so the zip has no ViceHook.dll.
)
copy /y INSTALL.md "%OUT%\INSTALL.txt" >nul
copy /y README.md "%OUT%\" >nul
copy /y LICENSE "%OUT%\" >nul
copy /y THIRD-PARTY.md "%OUT%\" >nul
copy /y blueprints\automation\viceha\*.yaml "%OUT%\blueprints\" >nul
if exist "%OUT%.zip" del "%OUT%.zip"
powershell -NoProfile -Command "Compress-Archive -Path '%OUT%\*' -DestinationPath '%OUT%.zip' -Force" || exit /b 1
echo Made %OUT%.zip
