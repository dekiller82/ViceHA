@echo off
rem Publishes a GitHub release of ViceHA: builds everything (build-all.bat), then uploads ViceHA-Setup.exe, its
rem .sha256 (Setup's self-update checks it) and the manual-install zip as release v<version>.
rem Needs: everything build-all.bat needs, and the GitHub CLI (gh) logged in to an account that can push here.
setlocal
cd /d "%~dp0"
for /f tokens^=2^ delims^=^" %%V in ('findstr /C:"kVersion = " "%~dp0src\viceha.cpp"') do set "VER=%%V"
where gh >nul 2>&1 || (echo The GitHub CLI ^(gh^) is needed: https://cli.github.com & goto fail)
git diff --quiet HEAD -- || (echo There are uncommitted changes. Commit them first. & goto fail)
git fetch -q origin || goto fail
for /f %%H in ('git rev-parse HEAD') do set "HEAD_SHA=%%H"
for /f %%H in ('git rev-parse origin/main') do set "REMOTE_SHA=%%H"
if not "%HEAD_SHA%"=="%REMOTE_SHA%" (echo Push main first: the release is made from what's on GitHub. & goto fail)
gh release view v%VER% >nul 2>&1 && (echo Release v%VER% exists already. Raise the version in src\viceha.cpp and installer\Cargo.toml. & goto fail)
if not exist "docs\release-notes\%VER%.md" (echo Write docs\release-notes\%VER%.md first ^(the release's text^). & goto fail)

call "%~dp0build-all.bat" < nul || goto fail

echo.
echo Ready to publish ViceHA %VER% on GitHub (release v%VER%, from commit %HEAD_SHA:~0,7%):
echo   release\ViceHA-Setup.exe, release\ViceHA-Setup.exe.sha256, release\ViceHA-%VER%.zip
echo Everyone with Setup will be offered this update. Close this window to stop.
pause
gh release create v%VER% --target %HEAD_SHA% --title "ViceHA %VER%" --notes-file "docs\release-notes\%VER%.md" ^
  release\ViceHA-Setup.exe release\ViceHA-Setup.exe.sha256 "release\ViceHA-%VER%.zip" || goto fail
echo Published.
goto done
:fail
echo Not published.
set "FAILED=1"
:done
pause
if defined FAILED exit /b 1
exit /b 0
