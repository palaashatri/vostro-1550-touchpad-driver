<#
.SYNOPSIS
    Roll back the M1 capture-check installation: restores ApfiltrService as the
    only upper filter on ACPI\DLL0508, stops/deletes the Dll0508Capture service,
    and removes the copied driver file. Run elevated; reboot afterwards.
#>
$ErrorActionPreference = 'Stop'
$devKey = 'HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\DLL0508\4&2fabce83&0'
Set-ItemProperty -Path $devKey -Name UpperFilters -Value @('ApfiltrService') -Type MultiString
Write-Host "UpperFilters restored to: $((Get-ItemProperty $devKey).UpperFilters -join ',')"
sc.exe stop Dll0508Capture 2>$null | Out-Null
sc.exe delete Dll0508Capture 2>$null | Out-Null
$target = 'C:\Windows\System32\drivers\Dll0508Capture.sys'
if (Test-Path $target) { Remove-Item $target -Force }
Write-Host 'Capture service and binary removed. Reboot to restore the clean vendor stack.'
