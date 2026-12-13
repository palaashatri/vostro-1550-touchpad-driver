<#
    Clean-slate VS Build Tools install (elevated):
    removes restore-remnant skeleton dirs + bootstrapper cache, then
    runs a fresh bootstrapper copy from C:\TempVS.
    Log: tools\vs-clean-install.log
#>
$root = 'C:\Users\dellwithit\Documents\Default Project\dell-touchpad-driver'

Start-Transcript -Path "$root\tools\vs-clean-install.log" -Force
Write-Host "Clean VS install started $(Get-Date -Format o)"

$targets = @(
    'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools',
    'C:\Program Files (x86)\Microsoft Visual Studio\Installer',
    'C:\ProgramData\Microsoft\VisualStudio\Packages\_bootstrapper'
)
foreach ($t in $targets) {
    if (Test-Path $t) {
        Write-Host "Removing remnant: $t"
        Remove-Item $t -Recurse -Force -ErrorAction Continue
    }
}

Write-Host '--- running bootstrapper from C:\TempVS ---'
$p = Start-Process -FilePath 'C:\TempVS\vs_BuildTools.exe' -Wait -PassThru `
    -ArgumentList '--quiet','--wait','--norestart','--add','Microsoft.VisualStudio.Workload.VCTools','--includeRecommended'
Write-Host "vs_BuildTools exit: $($p.ExitCode)"
Write-Host "cl.exe: $((Get-ChildItem 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC\*\bin\Hostx64\x64\cl.exe' -ErrorAction SilentlyContinue | Select-Object -First 1).FullName)"
Write-Host "Clean VS install finished $(Get-Date -Format o)"
Stop-Transcript
