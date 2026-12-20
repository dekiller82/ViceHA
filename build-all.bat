@echo off
rem Builds everything for a release: ViceHook.dll from ViceHook's own source (pinned to v0.28.1), ViceHA.asi, the
rem release zip, and ViceHA Setup (the installer, which carries both files inside it).
rem Needs: Visual Studio 2022 or newer with "Desktop development with C++" (it brings CMake and Ninja), Git, and Rust.
setlocal
cd /d "%~dp0"
echo %CMDCMDLINE% | findstr /I /C:"/c " >nul && set "PAUSE_AT_END=1"
set "VH_REPO=https://github.com/0x000NULL/vicehook.git"
set "VH_TAG=v0.28.1"
set "VH_COMMIT=ee5d52a"

where cl >nul 2>&1 && goto have_cl
set "VCVARS="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto no_vswhere
setlocal EnableDelayedExpansion
for /f "usebackq delims=" %%I in (`""!VSWHERE!" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath"`) do if exist "%%I\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%I\VC\Auxiliary\Build\vcvars64.bat"
endlocal & set "VCVARS=%VCVARS%"
:no_vswhere
if not defined VCVARS (echo Visual Studio's C++ compiler was not found. & goto fail)
call "%VCVARS%" >nul
:have_cl

rem 1. ViceHook.dll, built from source (skipped when dist\ViceHook.dll is there: delete it to rebuild).
if exist dist\ViceHook.dll goto have_vicehook
where git >nul 2>&1 || (echo Git is needed to fetch ViceHook's source. & goto fail)
where cmake >nul 2>&1 || (echo CMake was not found: install it with Visual Studio's C++ workload. & goto fail)
if not exist build mkdir build
if not exist build\vicehook-src git clone --depth 1 --branch %VH_TAG% %VH_REPO% build\vicehook-src || goto fail
for /f %%C in ('git -C build\vicehook-src rev-parse --short^=7 HEAD') do set "GOT=%%C"
if /I not "%GOT%"=="%VH_COMMIT%" (echo ViceHook %VH_TAG% is commit %GOT%, expected %VH_COMMIT%. Stopping. & goto fail)
cmake -S build\vicehook-src -B build\vicehook-build -G Ninja -DCMAKE_BUILD_TYPE=Release || goto fail
cmake --build build\vicehook-build --target ViceHook || goto fail
if not exist dist mkdir dist
copy /y build\vicehook-build\ViceHook.dll dist\ViceHook.dll >nul || goto fail
>dist\ViceHook.version echo %VH_TAG:v=%
:have_vicehook
echo ViceHook.dll ready (dist\ViceHook.dll)

rem 2. ViceHA.asi and the release zip.
call "%~dp0package.bat" || goto fail

rem 3. The installer.
where cargo >nul 2>&1 || (echo Rust is needed for ViceHA Setup: rustup.rs & goto fail)
cargo build --release --manifest-path installer\Cargo.toml || goto fail
for /f tokens^=2^ delims^=^" %%V in ('findstr /C:"kVersion = " "%~dp0src\viceha.cpp"') do set "VER=%%V"
rem A fixed name, so github.com/.../releases/latest/download/ViceHA-Setup.exe always works and Setup can update itself.
copy /y installer\target\release\viceha-setup.exe release\ViceHA-Setup.exe >nul || goto fail
rem The checksum Setup's self-update checks. certutil comes with Windows (Get-FileHash can be missing).
set "SHA="
for /f "skip=1 delims=" %%L in ('certutil -hashfile release\ViceHA-Setup.exe SHA256') do if not defined SHA set "SHA=%%L"
set "SHA=%SHA: =%"
if "%SHA:~63,1%"=="" (echo No SHA-256 for ViceHA-Setup.exe. & goto fail)
if not "%SHA:~64,1%"=="" (echo No SHA-256 for ViceHA-Setup.exe. & goto fail)
> release\ViceHA-Setup.exe.sha256 echo %SHA%  ViceHA-Setup.exe
echo Built release\ViceHA-Setup.exe (ViceHA %VER%)
goto done
:fail
echo Build stopped.
set "FAILED=1"
:done
if defined PAUSE_AT_END pause
if defined FAILED exit /b 1
exit /b 0
