@echo off
rem Builds ViceHA.asi and makes release\ViceHA-<version>.zip.
setlocal
cd /d "%~dp0"
call "%~dp0build.bat" < nul || exit /b 1
for /f tokens^=2^ delims^=^" %%V in ('findstr /C:"kVersion = " "%~dp0src\viceha.cpp"') do set "VER=%%V"
set "OUT=release\ViceHA-%VER%"
if exist "%OUT%" rmdir /s /q "%OUT%"
mkdir "%OUT%\blueprints"
copy /y build\ViceHA.asi "%OUT%\" >nul
copy /y README.md "%OUT%\" >nul
copy /y LICENSE "%OUT%\" >nul
copy /y THIRD-PARTY.md "%OUT%\" >nul
copy /y blueprints\automation\viceha\*.yaml "%OUT%\blueprints\" >nul
powershell -NoProfile -Command "Compress-Archive -Path '%OUT%\*' -DestinationPath '%OUT%.zip' -Force"
echo Made %OUT%.zip
