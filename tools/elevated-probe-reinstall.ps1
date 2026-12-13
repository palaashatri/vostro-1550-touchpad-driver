<#
    Probe reinstall (elevated): removes the previous Dll0508Filter
    package, then installs the current pkg-probe build.
    Log: tools\probe-reinstall.log
#>
$root = 'C:\Users\dellwithit\Documents\Default Project\dell-touchpad-driver'
$pkg  = "$root\tools\build-check\pkg-probe-build\pkg"

Start-Transcript -Path "$root\tools\probe-reinstall.log" -Force
Write-Host "Probe reinstall started $(Get-Date -Format o)"

$ours = Get-WindowsDriver -Online | Where-Object { $_.OriginalFileName -like '*Dll0508Filter*' }
foreach ($d in $ours) {
    Write-Host "Deleting $($d.Driver)"
    pnputil /delete-driver $d.Driver /uninstall
    Write-Host "delete exit: $LASTEXITCODE"
}

pnputil /add-driver "$pkg\Dll0508Filter.inf" /install
Write-Host "add exit: $LASTEXITCODE (3010 = reboot needed)"
Write-Host 'REBOOT now: probe v2 runs at boot with stage diagnostics.'
Write-Host "Probe reinstall finished $(Get-Date -Format o)"
Stop-Transcript
