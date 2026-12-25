@echo off
setlocal enabledelayedexpansion

rem Optional arguments / environment switches (one or two args):
rem   probe      -> /DDLL0508_ENABLE_PROBE=1   (one-shot identification probe)
rem   transform  -> probe + /DDLL0508_ENABLE_TRANSFORM=1 (v3 gestures;
rem                   transform reuses the probe workset, so it implies probe)
rem   combined   -> same as transform
rem   capture    -> /DDLL0508_ENABLE_CAPTURE=1 (read-only timestamped byte log,
rem                   no command-sending code; M1 of docs/PARITY-PLAN.md)
if /i "%~1"=="probe" set "DLL0508_PROBE=1"
if /i "%~1"=="transform" (set "DLL0508_PROBE=1" & set "DLL0508_TRANSFORM=1")
if /i "%~1"=="combined" (set "DLL0508_PROBE=1" & set "DLL0508_TRANSFORM=1")
if /i "%~1"=="capture" set "DLL0508_CAPTURE=1"
if /i "%~2"=="probe" set "DLL0508_PROBE=1"
if /i "%~2"=="transform" (set "DLL0508_PROBE=1" & set "DLL0508_TRANSFORM=1")
if /i "%~2"=="combined" (set "DLL0508_PROBE=1" & set "DLL0508_TRANSFORM=1")
if /i "%~2"=="capture" set "DLL0508_CAPTURE=1"

rem Locate any VS2022 edition (BuildTools, Enterprise, Professional, Community).
set "VSPATH="
if defined VSINSTALLDIR set "VSPATH=%VSINSTALLDIR%"
if not defined VSPATH (
    set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
    if exist "!VSWHERE!" (
        for /f "usebackq tokens=*" %%i in (`"!VSWHERE!" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
    )
)
if not defined VSPATH if exist "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools" set "VSPATH=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools"
if not defined VSPATH if exist "C:\Program Files\Microsoft Visual Studio\2022\Enterprise" set "VSPATH=C:\Program Files\Microsoft Visual Studio\2022\Enterprise"
if not defined VSPATH if exist "C:\Program Files\Microsoft Visual Studio\2022\Professional" set "VSPATH=C:\Program Files\Microsoft Visual Studio\2022\Professional"
if not defined VSPATH if exist "C:\Program Files\Microsoft Visual Studio\2022\Community" set "VSPATH=C:\Program Files\Microsoft Visual Studio\2022\Community"
if not defined VSPATH (
    echo VS2022_NOT_FOUND
    exit /b 10
)
call "!VSPATH!\VC\Auxiliary\Build\vcvarsall.bat" x64 10.0.26100.0
if errorlevel 1 exit /b 10

rem WDK 26100 headers/libs (the SDK/VS may install a newer patch dir).
set "KITS=C:\Program Files (x86)\Windows Kits\10"
set "VER="
for /f "delims=" %%d in ('dir /b /ad "%KITS%\Include\10.0.26100.*" 2^>nul') do set "VER=%%d"
if not defined VER (
    echo WDK_26100_NOT_FOUND
    exit /b 11
)
set "KMDF=1.31"
set "ROOT=%~dp0.."
set "OUT=%ROOT%\tools\build-check"
set "EXTRA="
if "%DLL0508_PROBE%%DLL0508_TRANSFORM%"=="11" (
    set "EXTRA=!EXTRA! /DDLL0508_ENABLE_PROBE=1 /DDLL0508_ENABLE_TRANSFORM=1"
    set "OUT=%ROOT%\tools\build-check\pkg-combined-build"
)
if "%DLL0508_PROBE%"=="1" if not "%DLL0508_TRANSFORM%"=="1" (
    set "EXTRA=!EXTRA! /DDLL0508_ENABLE_PROBE=1"
    set "OUT=%ROOT%\tools\build-check\pkg-probe-build"
)
if "%DLL0508_TRANSFORM%"=="1" if not "%DLL0508_PROBE%"=="1" (
    set "EXTRA=!EXTRA! /DDLL0508_ENABLE_TRANSFORM=1"
    set "OUT=%ROOT%\tools\build-check\pkg-transform-build"
)
if "%DLL0508_CAPTURE%"=="1" (
    set "EXTRA=!EXTRA! /DDLL0508_ENABLE_CAPTURE=1"
    set "OUT=%ROOT%\tools\build-check\pkg-capture-build"
)

if not exist "%KITS%\Lib\wdf\kmdf\x64\%KMDF%\WdfDriverEntry.lib" (
    echo MISSING WdfDriverEntry.lib
    exit /b 11
)
if not exist "%KITS%\Include\wdf\kmdf\%KMDF%\wdf.h" (
    echo MISSING wdf.h
    exit /b 12
)
if not exist "%OUT%\pkg" mkdir "%OUT%\pkg"

echo WDK=%VER% KMDF=%KMDF% OUT=%OUT% EXTRA=%EXTRA%
cl.exe /c /nologo /W4 /O2 /GR- /kernel /GS /Zp8 /GF /Gy /Oi ^
  /D_WIN64 /D_AMD64_ /DAMD64 /DWINNT=1 /D_WIN32_WINNT=0x0A00 ^
  /DNTDDI_VERSION=0x0A000008 /DKMDF_VERSION_MAJOR=1 /DKMDF_VERSION_MINOR=31 %EXTRA% ^
  /I"%KITS%\Include\%VER%\km" /I"%KITS%\Include\%VER%\km\crt" ^
  /I"%KITS%\Include\%VER%\shared" /I"%KITS%\Include\wdf\kmdf\%KMDF%" ^
  /Fo"%OUT%\\" "%ROOT%\driver\src\Dll0508Filter.c" "%ROOT%\driver\shared\alps_core.c"
if errorlevel 1 exit /b 20

link.exe /nologo /DRIVER /KERNEL /SUBSYSTEM:NATIVE /MACHINE:X64 ^
  /ENTRY:FxDriverEntry /MANIFEST:NO /INCREMENTAL:NO /OPT:REF /OPT:ICF ^
  /NODEFAULTLIB /SECTION:INIT,d /MERGE:_TEXT=.text;_PAGE=PAGE /VERSION:10.0 ^
  /DEBUG /PDB:"%OUT%\Dll0508Filter.pdb" /OUT:"%OUT%\pkg\Dll0508Filter.sys" ^
  "%OUT%\Dll0508Filter.obj" "%OUT%\alps_core.obj" ^
  /LIBPATH:"%KITS%\Lib\%VER%\km\x64" /LIBPATH:"%KITS%\Lib\wdf\kmdf\x64\%KMDF%" ^
  ntoskrnl.lib hal.lib wmilib.lib BufferOverflowFastFailK.lib ^
  WdfDriverEntry.lib WdfLdr.lib
if errorlevel 1 exit /b 21
echo BUILD_OK
dir "%OUT%\pkg\Dll0508Filter.sys"
