@echo off
rem Builds build\KronosTrueTraffic.asi. "build.bat test" also builds and runs the tests (no game needed).
setlocal
cd /d "%~dp0"

where cl >nul 2>&1 && goto have_cl
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto no_cl
for /f "usebackq delims=" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%I"
if not defined VSDIR goto no_cl
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul
:have_cl

if not exist build mkdir build
set "SDK=sdk\vicehook"
set "FLAGS=/nologo /std:c++17 /O2 /EHsc /MT /utf-8 /W3 /D_CRT_SECURE_NO_WARNINGS /Iinclude /I%SDK%\inc /Isrc"

lib /nologo /machine:x64 /def:%SDK%\ViceHook.def /out:build\ViceHook.lib >nul || goto fail
cl %FLAGS% /LD /Fobuild\ src\addon.cpp src\traffic.cpp src\lanes.cpp src\sound.cpp /Fe:build\KronosTrueTraffic.asi /link /NOLOGO build\ViceHook.lib || goto fail
echo Built build\KronosTrueTraffic.asi

if /i not "%~1"=="test" exit /b 0
rem The tests stand in for ViceHook (VICEHOOK_BUILDING exports its functions), Kerosene and the lane module.
if not exist build\test mkdir build\test
cl %FLAGS% /DVICEHOOK_BUILDING /Fobuild\test\ tests\test_traffic.cpp src\addon.cpp src\traffic.cpp /Fe:build\test\tests.exe /link /NOLOGO || goto fail
build\test\tests.exe || goto fail
exit /b 0

:no_cl
echo Visual Studio's C++ compiler was not found: install "Desktop development with C++".
:fail
exit /b 1
