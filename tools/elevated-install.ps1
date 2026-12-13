<#
    Elevated installer stage (run via UAC-approved PowerShell):
    VS2022 Build Tools (VCTools workload) + Windows SDK 26100 + WDK 26100.
    Logs to tools\install.log. Bootstrappers were downloaded and
    URL-verified non-elevated; this script only executes them.
#>
$root = 'C:\Users\dellwithit\Documents\Default Project\dell-touchpad-driver'
$dl  = Join-Path $root 'tools\downloads'
$log = Join-Path $root 'tools\install.log'

Start-Transcript -Path $log -Force
Write-Host "Elevated install started $(Get-Date -Format o) as $env:USERNAME"

Write-Host '--- VS 2022 Build Tools (VCTools) ---'
$p = Start-Process -FilePath (Join-Path $dl 'vs_BuildTools.exe') -Wait -PassThru `
    -ArgumentList '--quiet','--wait','--norestart','--add','Microsoft.VisualStudio.Workload.VCTools','--includeRecommended'
Write-Host "vs_BuildTools exit: $($p.ExitCode)"

Write-Host '--- Windows SDK 26100 (winsdksetup) ---'
$p = Start-Process -FilePath (Join-Path $dl 'winsdksetup.exe') -Wait -PassThru `
    -ArgumentList '/quiet','/norestart'
Write-Host "winsdksetup exit: $($p.ExitCode)"

Write-Host '--- WDK 26100 (wdksetup) ---'
$p = Start-Process -FilePath (Join-Path $dl 'wdksetup.exe') -Wait -PassThru `
    -ArgumentList '/quiet','/norestart'
Write-Host "wdksetup exit: $($p.ExitCode)"

Write-Host "Elevated install finished $(Get-Date -Format o)"
Stop-Transcript
