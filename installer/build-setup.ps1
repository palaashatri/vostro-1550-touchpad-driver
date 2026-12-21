<#
.SYNOPSIS
    Builds the single-file combined installer (Setup.exe): driver + settings app.

.DESCRIPTION
    Embeds a SIGNED driver package (.inf/.sys/.cat), the settings app and the
    test certificate into installer\src\Setup.cs (compiled with the in-box
    .NET Framework csc). The package must already be signed with the project
    test certificate (docs\BUILD.md): CI builds are unsigned, so the final
    installer is assembled locally, never in CI.

.EXAMPLE
    .\installer\build-setup.ps1 -PkgDir C:\ProgramData\ClaudeDev\pkg-1.1.10.0 `
        -AppExe C:\ProgramData\ClaudeDev\artifact-50631001412\app\TouchpadSettings.exe
#>
param(
    [Parameter(Mandatory)][string]$PkgDir,
    [string]$AppExe = '',
    [string]$Out = ''
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if (-not $AppExe) { $AppExe = Join-Path $root 'tools\build-check\app\TouchpadSettings.exe' }
$cer = Join-Path $PSScriptRoot 'Dell0508Filter-Test.cer'

foreach ($f in 'Dll0508Filter.inf', 'Dll0508Filter.sys', 'Dll0508Filter.cat') {
    if (-not (Test-Path (Join-Path $PkgDir $f))) { throw "Missing $f in $PkgDir (package must be built + signed first)." }
}
foreach ($f in $AppExe, $cer) { if (-not (Test-Path $f)) { throw "Missing $f" } }

# Refuse an unsigned package: Setup.exe would install nothing usable.
foreach ($f in 'Dll0508Filter.sys', 'Dll0508Filter.cat') {
    $sig = Get-AuthenticodeSignature (Join-Path $PkgDir $f)
    if (-not $sig.SignerCertificate) { throw "$f is not signed; sign the package first." }
}

$ver = ([regex]::Match((Get-Content (Join-Path $PkgDir 'Dll0508Filter.inf') -Raw), 'DriverVer\s*=\s*[^,]+,\s*(\d+\.\d+\.\d+\.\d+)')).Groups[1].Value
if (-not $ver) { throw 'Could not read DriverVer from the INF.' }
if (-not $Out) { $Out = Join-Path $root "release\Dell0508-Touchpad-Setup-$ver.exe" }
if (-not [IO.Path]::IsPathRooted($Out)) { $Out = Join-Path (Get-Location).Path $Out }
$Out = [IO.Path]::GetFullPath($Out)
New-Item -ItemType Directory -Force -Path (Split-Path $Out -Parent) | Out-Null

$fw = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319'
$csc = Join-Path $fw 'csc.exe'
if (-not (Test-Path $csc)) { throw "csc.exe not found at $csc" }

$cscArgs = @(
    '/nologo', '/target:exe', '/platform:x64', '/optimize+',
    "/out:$Out",
    "/win32manifest:$(Join-Path $PSScriptRoot 'src\setup.manifest')",
    "/reference:$fw\System.dll", "/reference:$fw\System.Management.dll", "/reference:$fw\System.Core.dll",
    "/resource:$cer,cert/Dell0508Filter-Test.cer",
    "/resource:$AppExe,app/TouchpadSettings.exe"
)
foreach ($f in Get-ChildItem $PkgDir -File) {
    # normalise the logical name so lookups are case-stable
    $name = if ($f.Extension -eq '.cat') { 'Dll0508Filter.cat' } else { $f.Name }
    $cscArgs += "/resource:$($f.FullName),pkg/$name"
}
$cscArgs += (Join-Path $PSScriptRoot 'src\Setup.cs')

& $csc @cscArgs
if ($LASTEXITCODE -ne 0) { throw "csc failed ($LASTEXITCODE)" }
Write-Host "Built $Out (driver $ver)"
Get-Item $Out | Select-Object Name, Length

