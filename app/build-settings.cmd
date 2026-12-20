@echo off
setlocal
set "ROOT=%~dp0.."
set "OUT=%ROOT%\tools\build-check\app"
if not exist "%OUT%" mkdir "%OUT%"

rem Prefer the VS2022 Roslyn compiler when present; otherwise fall back to
rem the in-box .NET Framework 4.x C# compiler (the app is C# 5 compatible).
set "CSC="
set "REFDIR="
if exist "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat" (
    call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat" x64 10.0.26100.0 >nul 2>&1
    if not errorlevel 1 (
        if exist "%VSINSTALLDIR%\MSBuild\Current\Bin\Roslyn\csc.exe" set "CSC=%VSINSTALLDIR%\MSBuild\Current\Bin\Roslyn\csc.exe"
    )
)
if not defined CSC (
    if exist "%WINDIR%\Microsoft.NET\Framework64\v4.0.30319\csc.exe" (
        set "CSC=%WINDIR%\Microsoft.NET\Framework64\v4.0.30319\csc.exe"
        set "REFDIR=%WINDIR%\Microsoft.NET\Framework64\v4.0.30319"
    )
)
if not defined CSC (
    echo CSC_NOT_FOUND
    exit /b 10
)
if not defined REFDIR set "REFDIR=C:\Program Files (x86)\Reference Assemblies\Microsoft\Framework\.NETFramework\v4.8"
if not exist "%REFDIR%\System.Windows.Forms.dll" set "REFDIR=%WINDIR%\Microsoft.NET\Framework64\v4.0.30319"

"%CSC%" /nologo /target:winexe /optimize+ ^
  /out:"%OUT%\TouchpadSettings.exe" ^
  /win32manifest:"%ROOT%\app\src\app.manifest" ^
  /reference:"%REFDIR%\System.dll" ^
  /reference:"%REFDIR%\System.Windows.Forms.dll" ^
  /reference:"%REFDIR%\System.Drawing.dll" ^
  "%ROOT%\app\src\TouchpadSettings.cs"
if errorlevel 1 exit /b 20
echo APP_BUILD_OK
dir "%OUT%\TouchpadSettings.exe"
