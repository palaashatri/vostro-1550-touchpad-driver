<#
.SYNOPSIS
    Prints identification evidence for the Dell Touchpad (ACPI\DLL0508):
    machine, PnP device, hardware/compatible IDs, device stack, signed
    driver, INF sections, and the vendor filter binary hash.

.DESCRIPTION
    Read-only. Mirrors the queries behind docs/HARDWARE.md so the
    evidence can be reproduced on any Vostro 1550 / DLL0508 machine.
    Run in a normal (non-elevated) PowerShell.

.EXAMPLE
    .\Get-TouchpadHardware.ps1
#>
$ErrorActionPreference = 'SilentlyContinue'

Write-Host '=== Machine ==='
Get-CimInstance Win32_ComputerSystem |
    Select-Object Manufacturer, Model, SystemType | Format-List
Get-CimInstance Win32_OperatingSystem |
    Select-Object Caption, Version, BuildNumber, OSArchitecture | Format-List

$tp = Get-PnpDevice | Where-Object { $_.InstanceId -like 'ACPI\DLL0508\*' } |
    Select-Object -First 1
if (-not $tp) { Write-Host 'No ACPI\DLL0508 device found.'; exit 1 }

Write-Host '=== Touchpad PnP device ==='
$tp | Format-List Status, Class, FriendlyName, InstanceId, Problem

Write-Host '=== IDs, service, stack ==='
Get-PnpDeviceProperty -InstanceId $tp.InstanceId -KeyName `
    DEVPKEY_Device_HardwareIds, DEVPKEY_Device_CompatibleIds, `
    DEVPKEY_Device_Service, DEVPKEY_Device_Manufacturer, `
    DEVPKEY_Device_Stack, DEVPKEY_Device_UpperFilters |
    Select-Object KeyName, Data | Format-List

Write-Host '=== Signed driver (vendor package) ==='
Get-CimInstance Win32_PnPSignedDriver |
    Where-Object { $_.DeviceID -like '*DLL0508*' } |
    Select-Object DeviceName, DriverProviderName, DriverVersion,
                  DriverDate, InfName, IsSigned, Manufacturer | Format-List

Write-Host '=== Vendor filter binary (Apfiltr.sys, if present) ==='
$sys = Join-Path $env:SystemRoot 'System32\drivers\Apfiltr.sys'
if (Test-Path $sys) {
    Get-Item $sys | Select-Object FullName, Length,
        @{n='FileVersion'; e={$_.VersionInfo.FileVersion}} | Format-List
    Get-FileHash $sys -Algorithm SHA256 | Format-List
    Get-AuthenticodeSignature $sys |
        Select-Object Status, @{n='Signer'; e={$_.SignerCertificate.Subject}} |
        Format-List
} else {
    Write-Host 'Apfiltr.sys not present (vendor filter not installed).'
}
