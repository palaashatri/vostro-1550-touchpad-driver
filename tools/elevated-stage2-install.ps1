<#
    Stage 2 (elevated, AFTER reboot with test signing on):
    install Dll0508Filter.inf and verify the touchpad stack.
    Log: tools\stage2.log
#>
$root = 'C:\Users\dellwithit\Documents\Default Project\dell-touchpad-driver'
$pkg  = "$root\tools\build-check\pkg"
$id   = 'ACPI\DLL0508\4&2FABCE83&0'

Start-Transcript -Path "$root\tools\stage2.log" -Force
Write-Host "Stage2 started $(Get-Date -Format o)"
bcdedit /enum '{current}' | Select-String 'testsigning'

Write-Host '--- pnputil /add-driver /install ---'
pnputil /add-driver "$pkg\Dll0508Filter.inf" /install
Write-Host "pnputil exit: $LASTEXITCODE"

Write-Host '--- stack after install (expect Dll0508Filter) ---'
Get-PnpDeviceProperty -InstanceId $id -KeyName `
    DEVPKEY_Device_Stack, DEVPKEY_Device_UpperFilters, DEVPKEY_Device_Service |
    Select-Object KeyName, Data | Format-List
Get-PnpDevice -InstanceId $id | Format-List Status, FriendlyName, Problem

Write-Host '--- our driver package (oem name for rollback) ---'
Get-WindowsDriver -Online | Where-Object { $_.OriginalFileName -like '*Dll0508Filter*' -or $_.ProviderName -like '*Dell0508*' } |
    Select-Object Driver, OriginalFileName, ProviderName, Date, Version | Format-List

Write-Host 'NOW: move your finger on the touchpad and click. If input works, run the rollback script when told.'
Write-Host "Stage2 finished $(Get-Date -Format o)"
Stop-Transcript
