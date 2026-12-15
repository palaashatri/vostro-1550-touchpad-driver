<#
    One elevated step for the hardened probe test:
      1. System Restore checkpoint (best effort)
      2. Trust bundled test certificate
      3. Enable test signing (effective next reboot)
      4. Install the hardened probe package (replaces any prior filter)
    Log: tools\probe-safe-cycle.log
#>
$root = 'C:\Users\dellwithit\Documents\Default Project\dell-touchpad-driver'
$pkg  = "$root\tools\build-check\pkg-probe-build\pkg"
$cer  = "$root\installer\Dell0508Filter-Test.cer"
$id   = 'ACPI\DLL0508\4&2FABCE83&0'

Start-Transcript -Path "$root\tools\probe-safe-cycle.log" -Force
Write-Host "Probe safe cycle started $(Get-Date -Format o) as $env:USERNAME"

Write-Host '--- 1. restore checkpoint (best effort) ---'
try {
    Checkpoint-Computer -Description 'Before Dll0508Filter hardened probe' -RestorePointType 'MODIFY_SETTINGS' -ErrorAction Stop
    Write-Host 'Checkpoint created.'
} catch {
    Write-Host "Checkpoint skipped/failed: $($_.Exception.Message)"
}

Write-Host '--- 2. trust test certificate ---'
if (Test-Path $cer) {
    Import-Certificate -FilePath $cer -CertStoreLocation Cert:\LocalMachine\Root | Out-Null
    Import-Certificate -FilePath $cer -CertStoreLocation Cert:\LocalMachine\TrustedPublisher | Out-Null
    Write-Host 'Certificate trusted.'
} else { Write-Warning "Certificate missing: $cer" }

Write-Host '--- 3. test signing ---'
bcdedit /set testsigning on 2>&1
Write-Host "bcdedit exit: $LASTEXITCODE"
bcdedit /enum '{current}' 2>&1 | Select-String 'testsigning'

Write-Host '--- 4. install hardened probe package ---'
$ours = Get-WindowsDriver -Online | Where-Object { $_.OriginalFileName -like '*Dll0508Filter*' }
foreach ($d in $ours) {
    Write-Host "Deleting previous $($d.Driver)"
    pnputil /delete-driver $d.Driver /uninstall 2>&1 | Out-String | Write-Host
}
pnputil /add-driver "$pkg\Dll0508Filter.inf" /install 2>&1 | Out-String | Write-Host
Write-Host "add exit: $LASTEXITCODE (3010 = reboot needed)"

Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_UpperFilters |
    Select-Object KeyName, Data | Format-List
Write-Host 'REBOOT now; after boot run tools\probe-run.ps1 to arm the probe exactly once.'
Write-Host "Probe safe cycle finished $(Get-Date -Format o)"
Stop-Transcript
