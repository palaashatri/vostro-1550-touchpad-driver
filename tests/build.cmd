@echo off
setlocal enabledelayedexpansion

rem Build and run the portable ALPS decoder tests with MSVC (no WDK needed).
set "VSPATH="
if defined VSINSTALLDIR set "VSPATH=%VSINSTALLDIR%"
if not defined VSPATH (
    set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
    if exist "!VSWHERE!" (
        for /f "usebackq tokens=*" %%i in (`"!VSWHERE!" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
    )
)
if not defined VSPATH (
    echo VS2022_NOT_FOUND
    exit /b 10
)
call "!VSPATH!\VC\Auxiliary\Build\vcvarsall.bat" x64
if errorlevel 1 exit /b 10

cl /nologo /W4 /WX /std:c11 /Fe:"%~dp0packet_tests.exe" "%~dp0packet_tests.c"
if errorlevel 1 exit /b 20
"%~dp0packet_tests.exe"
if errorlevel 1 exit /b 21

cl /nologo /W4 /WX /std:c11 /Fe:"%~dp0core_tests.exe" "%~dp0core_tests.c" "%~dp0..\driver\shared\alps_core.c"
if errorlevel 1 exit /b 22
"%~dp0core_tests.exe"
if errorlevel 1 exit /b 23

cl /nologo /W4 /WX /std:c11 /Fe:"%~dp0replay_tests.exe" "%~dp0replay_tests.c" "%~dp0..\driver\shared\alps_core.c"
if errorlevel 1 exit /b 24
"%~dp0replay_tests.exe"
if errorlevel 1 exit /b 25
rem Recorded-capture bounds (objective only, see replay_tests.c --check).
"%~dp0replay_tests.exe" --check --vendor "%~dp0fixtures\gestures.bin"
if errorlevel 1 exit /b 26
echo TESTS_OK
