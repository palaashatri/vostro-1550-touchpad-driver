<#
    Probe install (elevated, AFTER testsigning-on reboot):
    installs the Phase 2a probe package (pkg-probe). The probe runs
    once at device connect (first boot after install) and writes
    Dll0508Probe* values to the device registry key.
    Log: tools\probe-install.log
#>
$root = 'C:\Users\dellwithit\Documents\Default Project\dell-touchpad-driver'
$pkg  = "$root\tools\build-check\pkg-probe-build\pkg"
$id   = 'ACPI\DLL0508\4&2FABCE83&0'

Start-Transcript -Path "$root\tools\probe-install.log" -Force
Write-Host "Probe install started $(Get-Date -Format o)"
bcdedit /enum '{current}' | Select-String 'testsigning'

pnputil /add-driver "$pkg\Dll0508Filter.inf" /install
Write-Host "pnputil exit: $LASTEXITCODE (3010 = reboot needed, expected)"

Get-PnpDeviceProperty -InstanceId $id -KeyName `
    DEVPKEY_Device_UpperFilters |
    Select-Object KeyName, Data | Format-List
Write-Host 'REBOOT now: on boot the probe runs once and records results in the device registry key.'
Write-Host "Probe install finished $(Get-Date -Format o)"
Stop-Transcript
