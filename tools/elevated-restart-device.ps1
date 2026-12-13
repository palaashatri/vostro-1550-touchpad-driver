<#
    Tries a PnP device restart (no OS reboot) so the newly installed
    filter reloads and the probe runs. Log: tools\restart-device.log
#>
$root = 'C:\Users\dellwithit\Documents\Default Project\dell-touchpad-driver'
$id = 'ACPI\DLL0508\4&2FABCE83&0'

Start-Transcript -Path "$root\tools\restart-device.log" -Force
Write-Host "Restart-device started $(Get-Date -Format o)"
pnputil /restart-device $id
Write-Host "pnputil restart exit: $LASTEXITCODE"
Start-Sleep -Seconds 6
Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_Stack |
    Select-Object KeyName, Data | Format-List
Write-Host "Restart-device finished $(Get-Date -Format o)"
Stop-Transcript
