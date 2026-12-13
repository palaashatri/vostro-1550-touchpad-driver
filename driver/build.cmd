@echo off
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat" x64 10.0.26100.0
if errorlevel 1 exit /b 10
set KITS=C:\Program Files (x86)\Windows Kits\10
set VER=10.0.26100.0
set KMDF=1.31
set ROOT=%~dp0..
set OUT=%ROOT%\tools\build-check
set EXTRA=
if "%DLL0508_PROBE%"=="1" (
  set EXTRA=/DDLL0508_ENABLE_PROBE=1
  set OUT=%ROOT%\tools\build-check\pkg-probe-build
)
if not exist "%KITS%\Lib\wdf\kmdf\x64\%KMDF%\WdfDriverEntry.lib" echo MISSING WdfDriverEntry.lib & exit /b 11
if not exist "%KITS%\Include\wdf\kmdf\%KMDF%\wdf.h" echo MISSING wdf.h & exit /b 12
if not exist "%OUT%\pkg" mkdir "%OUT%\pkg"

cl.exe /c /nologo /W4 /O2 /GR- /kernel /GS /Zp8 /GF /Gy /Oi ^
  /D_WIN64 /D_AMD64_ /DAMD64 /DWINNT=1 /D_WIN32_WINNT=0x0A00 ^
  /DNTDDI_VERSION=0x0A000008 /DKMDF_VERSION_MAJOR=1 /DKMDF_VERSION_MINOR=31 %EXTRA% ^
  /I"%KITS%\Include\%VER%\km" /I"%KITS%\Include\%VER%\km\crt" ^
  /I"%KITS%\Include\%VER%\shared" /I"%KITS%\Include\wdf\kmdf\%KMDF%" ^
  /Fo"%OUT%\Dll0508Filter.obj" "%ROOT%\driver\src\Dll0508Filter.c"
if errorlevel 1 exit /b 20

link.exe /nologo /DRIVER /KERNEL /SUBSYSTEM:NATIVE /MACHINE:X64 ^
  /ENTRY:FxDriverEntry /MANIFEST:NO /INCREMENTAL:NO /OPT:REF /OPT:ICF ^
  /NODEFAULTLIB /SECTION:INIT,d /MERGE:_TEXT=.text;_PAGE=PAGE /VERSION:10.0 ^
  /DEBUG /PDB:"%OUT%\Dll0508Filter.pdb" /OUT:"%OUT%\pkg\Dll0508Filter.sys" ^
  "%OUT%\Dll0508Filter.obj" ^
  /LIBPATH:"%KITS%\Lib\%VER%\km\x64" /LIBPATH:"%KITS%\Lib\wdf\kmdf\x64\%KMDF%" ^
  ntoskrnl.lib hal.lib wmilib.lib BufferOverflowFastFailK.lib ^
  WdfDriverEntry.lib WdfLdr.lib
if errorlevel 1 exit /b 21
echo BUILD_OK
dir "%OUT%\pkg\Dll0508Filter.sys"
