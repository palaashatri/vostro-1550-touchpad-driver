<#
    VS repair attempt (elevated): recreate the deleted install folder
    (registered instance pre-check requires it), then re-run the
    bootstrapper in modify mode.
    Log: tools\vs-repair.log
#>
$root = 'C:\Users\dellwithit\Documents\Default Project\dell-touchpad-driver'

Start-Transcript -Path "$root\tools\vs-repair.log" -Force
Write-Host "VS repair started $(Get-Date -Format o)"

$target = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools'
if (-not (Test-Path $target)) {
    New-Item -ItemType Directory -Force -Path $target | Out-Null
    Write-Host "Recreated: $target"
}

$p = Start-Process -FilePath 'C:\TempVS\vs_BuildTools.exe' -Wait -PassThru `
    -ArgumentList '--quiet','--wait','--norestart','--add','Microsoft.VisualStudio.Workload.VCTools','--includeRecommended'
Write-Host "vs_BuildTools exit: $($p.ExitCode)"
Write-Host "cl.exe: $((Get-ChildItem 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC\*\bin\Hostx64\x64\cl.exe' -ErrorAction SilentlyContinue | Select-Object -First 1).FullName)"
Write-Host "VS repair finished $(Get-Date -Format o)"
Stop-Transcript
