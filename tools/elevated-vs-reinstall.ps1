<#
    VS clean reinstall (elevated): uninstall the broken registered
    BuildTools instance (files wiped by checkpoint restore, registry
    still says Present), then fresh bootstrapper install.
    Log: tools\vs-reinstall.log
#>
$root = 'C:\Users\dellwithit\Documents\Default Project\dell-touchpad-driver'
$setup = 'C:\Program Files (x86)\Microsoft Visual Studio\Installer\setup.exe'
$installPath = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools'

Start-Transcript -Path "$root\tools\vs-reinstall.log" -Force
Write-Host "VS uninstall/reinstall started $(Get-Date -Format o)"

Write-Host '--- uninstall broken instance ---'
$p = Start-Process -FilePath $setup -Wait -PassThru `
    -ArgumentList 'uninstall','--installPath',("`"$installPath`""),'--quiet','--norestart'
Write-Host "setup uninstall exit: $($p.ExitCode)"

Write-Host '--- fresh bootstrapper install ---'
$p = Start-Process -FilePath 'C:\TempVS\vs_BuildTools.exe' -Wait -PassThru `
    -ArgumentList '--quiet','--wait','--norestart','--add','Microsoft.VisualStudio.Workload.VCTools','--includeRecommended'
Write-Host "vs_BuildTools exit: $($p.ExitCode)"
Write-Host "cl.exe: $((Get-ChildItem 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC\*\bin\Hostx64\x64\cl.exe' -ErrorAction SilentlyContinue | Select-Object -First 1).FullName)"
Write-Host "VS uninstall/reinstall finished $(Get-Date -Format o)"
Stop-Transcript
