<#
.SYNOPSIS
    Removes the Dell0508Filter driver and restores the vendor
    ApfiltrService touchpad stack.

.DESCRIPTION
    Run from an ELEVATED PowerShell. Deletes our driver package,
    reinstalls the vendor package from the driver store if the stack
    did not fall back automatically, and (with -DisableTestSigning)
    turns test signing off - a reboot is required afterwards in that
    case.
#>
param([switch]$DisableTestSigning)

$ErrorActionPreference = 'Continue'
$id = 'ACPI\DLL0508\4&2FABCE83&0'

$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Write-Host 'ERROR: run this script from an elevated (Administrator) PowerShell.' -ForegroundColor Red
    exit 1
}

Write-Host '--- removing Dll0508Filter package(s) ---'
$ours = Get-WindowsDriver -Online | Where-Object { $_.OriginalFileName -like '*Dll0508Filter*' }
if (-not $ours) { Write-Host 'No Dll0508Filter package found (already removed?).' }
foreach ($d in $ours) {
    Write-Host "Deleting $($d.Driver) ($($d.OriginalFileName))"
    pnputil /delete-driver $d.Driver /uninstall
}

Start-Sleep -Seconds 3
$stack = (Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_Stack).Data -join ' '
Write-Host "Stack now: $stack"
if ($stack -notlike '*ApfiltrService*') {
    $dellInf = Get-ChildItem 'C:\Windows\System32\DriverStore\FileRepository\apfiltr.inf_*\Apfiltr.inf' |
        Select-Object -First 1
    if ($dellInf) {
        Write-Host "Reinstalling vendor INF: $($dellInf.FullName)"
        pnputil /add-driver $dellInf.FullName /install
    } else {
        Write-Warning 'Vendor Apfiltr.inf not in driver store; reinstall the Dell Touchpad driver manually.'
    }
}

Write-Host '--- final stack (expect ApfiltrService) ---'
Get-PnpDeviceProperty -InstanceId $id -KeyName `
    DEVPKEY_Device_Stack, DEVPKEY_Device_UpperFilters, DEVPKEY_Device_Service |
    Select-Object KeyName, Data | Format-List

if ($DisableTestSigning) {
    bcdedit /set testsigning off
    Write-Host 'Test signing OFF - reboot required to leave test mode.'
} else {
    Write-Host 'Test signing left unchanged (use -DisableTestSigning to turn it off + reboot).'
}
$finalStack = (Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_Stack -ErrorAction SilentlyContinue).Data -join ' '
if ($finalStack -like '*ApfiltrService*') {
    Write-Host 'Done. Touchpad should behave stock again (a reboot may be needed if the old driver was still loaded).'
} else {
    Write-Host "WARNING: ApfiltrService is not in the stack ($finalStack). Reboot and re-check, or restore via System Restore." -ForegroundColor Yellow
    exit 3
}
