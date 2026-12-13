<#
    Rollback (elevated, run after Stage 2 validation):
    remove Dll0508Filter, restore the vendor ApfiltrService stack,
    turn test signing off. REQUIRES A REBOOT afterwards.
    Log: tools\rollback.log
#>
$root = 'C:\Users\dellwithit\Documents\Default Project\dell-touchpad-driver'
$id   = 'ACPI\DLL0508\4&2FABCE83&0'

Start-Transcript -Path "$root\tools\rollback.log" -Force
Write-Host "Rollback started $(Get-Date -Format o)"

Write-Host '--- find + delete our driver package ---'
$ours = Get-WindowsDriver -Online |
    Where-Object { $_.OriginalFileName -like '*Dll0508Filter*' }
foreach ($d in $ours) {
    Write-Host "Deleting $($d.Driver) ($($d.OriginalFileName))"
    pnputil /delete-driver $d.Driver /uninstall
    Write-Host "pnputil exit: $LASTEXITCODE"
}

Write-Host '--- ensure vendor package active (reinstall from store if needed) ---'
Start-Sleep -Seconds 3
$stack = (Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_Stack).Data -join ' '
Write-Host "Stack now: $stack"
if ($stack -notlike '*ApfiltrService*') {
    $dellInf = Get-ChildItem 'C:\Windows\System32\DriverStore\FileRepository\apfiltr.inf_*\Apfiltr.inf' |
        Select-Object -First 1
    if ($dellInf) {
        Write-Host "Reinstalling vendor INF: $($dellInf.FullName)"
        pnputil /add-driver $dellInf.FullName /install
        Write-Host "pnputil exit: $LASTEXITCODE"
    } else {
        Write-Warning 'Vendor Apfiltr.inf not found in DriverStore; reinstall Dell Touchpad driver manually.'
    }
}

Write-Host '--- stack after rollback (expect ApfiltrService) ---'
Get-PnpDeviceProperty -InstanceId $id -KeyName `
    DEVPKEY_Device_Stack, DEVPKEY_Device_UpperFilters, DEVPKEY_Device_Service |
    Select-Object KeyName, Data | Format-List
Get-PnpDevice -InstanceId $id | Format-List Status, FriendlyName, Problem

Write-Host '--- test signing off ---'
bcdedit /set testsigning off
Write-Host "bcdedit exit: $LASTEXITCODE"
Write-Host 'REBOOT REQUIRED to leave test mode.'
Write-Host "Rollback finished $(Get-Date -Format o)"
Stop-Transcript
