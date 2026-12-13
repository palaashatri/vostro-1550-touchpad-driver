@echo off
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat" x64 10.0.26100.0
if errorlevel 1 exit /b 10
set ROOT=%~dp0..
set OUT=%ROOT%\tools\build-check\app
if not exist "%OUT%" mkdir "%OUT%"
set CSC="%VSINSTALLDIR%MSBuild\Current\Bin\Roslyn\csc.exe"
set REFDIR=C:\Program Files (x86)\Reference Assemblies\Microsoft\Framework\.NETFramework\v4.8
if not exist "%REFDIR%\System.Windows.Forms.dll" set REFDIR=C:\Windows\Microsoft.NET\Framework64\v4.0.30319
%CSC% /nologo /target:winexe /langversion:7.3 /optimize+ ^
  /out:"%OUT%\TouchpadSettings.exe" ^
  /reference:"%REFDIR%\System.dll" ^
  /reference:"%REFDIR%\System.Windows.Forms.dll" ^
  /reference:"%REFDIR%\System.Drawing.dll" ^
  "%ROOT%\app\src\TouchpadSettings.cs"
if errorlevel 1 exit /b 20
echo APP_BUILD_OK
dir "%OUT%\TouchpadSettings.exe"
