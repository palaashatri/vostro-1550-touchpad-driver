<#
.SYNOPSIS
    Installs the Dell0508Filter touchpad filter driver (test-signed).

.DESCRIPTION
    Run from an ELEVATED PowerShell. Prerequisites:
      - Windows 10 x64 (build 19041+) on a machine with the Dell
        Touchpad (ACPI\DLL0508), e.g. Dell Vostro 1550.
      - Test signing enabled:  bcdedit /set testsigning on  + reboot.
        (This driver is test-signed for development machines only;
        production use requires Hardware Dev Center signing.)
      - A USB mouse attached while testing input drivers.

    The script trusts the bundled test certificate (public key only),
    installs the driver package with pnputil, and prints the device
    stack for verification. The filter is observe-only in v0.1: it
    does not change pointer behavior.
#>
$ErrorActionPreference = 'Continue'
$here = $PSScriptRoot
$pkg  = Join-Path $here '..\driver-pkg'
$cer  = Join-Path $here 'Dell0508Filter-Test.cer'
$id   = 'ACPI\DLL0508\4&2FABCE83&0'

# --- must be elevated ---
$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Write-Host 'ERROR: run this script from an elevated (Administrator) PowerShell.' -ForegroundColor Red
    exit 1
}

# --- test signing must be on ---
$ts = (bcdedit /enum '{current}' | Select-String 'testsigning').Line
Write-Host "Boot config: $ts"
if ($ts -notmatch 'Yes') {
    Write-Host 'ERROR: test signing is OFF. Run:  bcdedit /set testsigning on   then REBOOT, then re-run this installer.' -ForegroundColor Red
    exit 1
}

# --- trust test certificate (public key) ---
if (Test-Path $cer) {
    Import-Certificate -FilePath $cer -CertStoreLocation Cert:\LocalMachine\Root | Out-Null
    Import-Certificate -FilePath $cer -CertStoreLocation Cert:\LocalMachine\TrustedPublisher | Out-Null
    Write-Host 'Test certificate trusted (LocalMachine Root + TrustedPublisher).'
} else {
    Write-Warning "Certificate file not found ($cer); continuing - install will fail if the cert is untrusted."
}

# --- install ---
Write-Host 'Installing driver package...'
pnputil /add-driver (Join-Path $pkg 'Dll0508Filter.inf') /install
if ($LASTEXITCODE -ne 0) { Write-Host "pnputil failed ($LASTEXITCODE)." -ForegroundColor Red; exit $LASTEXITCODE }

Start-Sleep -Seconds 2
Write-Host '--- device stack (expect Dll0508Filter above i8042prt) ---'
Get-PnpDeviceProperty -InstanceId $id -KeyName `
    DEVPKEY_Device_Stack, DEVPKEY_Device_UpperFilters, DEVPKEY_Device_Service |
    Select-Object KeyName, Data | Format-List
Get-PnpDevice -InstanceId $id | Format-List Status, FriendlyName, Problem

Write-Host ''
Write-Host 'Installed. Now move your finger on the touchpad and click - input should behave exactly as before (observe-only v0.1).' -ForegroundColor Green
Write-Host 'To remove it, run uninstall-driver.ps1 in this folder.'
