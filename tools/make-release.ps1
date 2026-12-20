<#
.SYNOPSIS
    Builds the release zip: installer scripts + signed driver package
    + docs. Used locally and by the GitLab `package-release` job.

.EXAMPLE
    .\tools\make-release.ps1 -Version v0.1.0
#>
param([string]$Version = 'v0.1.0', [string]$PkgDir = '')

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
# Combined probe+transform build (the one the settings app talks to),
# staged by CI (pkg-combined-test, with catalog) and signed as in docs\BUILD.md. Override with -PkgDir.
$pkgSrc = if ($PkgDir) { $PkgDir } else { Join-Path $root 'tools\build-check\pkg-combined-test' }
$stage = Join-Path $root "release\staging-$Version"
$zip = Join-Path $root "release\vostro-1550-touchpad-driver-$Version.zip"

if (-not (Test-Path (Join-Path $pkgSrc 'Dll0508Filter.cat'))) {
    throw "Driver package not built/signed first: $pkgSrc (run driver\build.cmd + signing, see docs\BUILD.md)"
}
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Force -Path `
    (Join-Path $stage 'installer'), (Join-Path $stage 'driver-pkg'), `
    (Join-Path $stage 'docs') | Out-Null

Copy-Item (Join-Path $root 'installer\*') (Join-Path $stage 'installer') -Force
Copy-Item (Join-Path $pkgSrc '*') (Join-Path $stage 'driver-pkg') -Force
$appExe = Join-Path $root 'tools\build-check\app\TouchpadSettings.exe'
if (Test-Path $appExe) {
    New-Item -ItemType Directory -Force -Path (Join-Path $stage 'app') | Out-Null
    Copy-Item $appExe (Join-Path $stage 'app') -Force
    Write-Host 'Included settings app (app\TouchpadSettings.exe)'
} else {
    Write-Warning 'Settings app not built - run app\build-settings.cmd first (zip will lack app\).'
}
Copy-Item (Join-Path $root 'docs\*') (Join-Path $stage 'docs') -Force
Copy-Item (Join-Path $root 'README.md'), (Join-Path $root 'LICENSE') $stage -Force

New-Item -ItemType Directory -Force -Path (Split-Path $zip -Parent) | Out-Null
if (Test-Path $zip) { Remove-Item $zip -Force }
tar.exe -a -cf $zip -C $stage .
Write-Host "Release package: $zip"
Get-Item $zip | Select-Object Name, Length
