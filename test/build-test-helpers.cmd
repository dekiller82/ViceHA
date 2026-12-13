@echo off
rem Builds the fake ViceHook.dll and host.exe used by the offline tests.
cd /d "%~dp0"
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
cl /nologo /std:c++17 /O2 /EHsc /MT /LD /I..\sdk\vicehook\inc fakevh.cpp /Fe:ViceHook.dll /link /NOLOGO >nul || exit /b 1
cl /nologo /O2 /EHsc /MT host.cpp ViceHook.lib /Fe:host.exe /link /NOLOGO >nul || exit /b 1
echo test helpers built
