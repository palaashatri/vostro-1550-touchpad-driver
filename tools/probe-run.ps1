<#
    Arm and run the Phase 2a identification probe exactly once.

    Preconditions:
      - The probe build is already installed AND loaded, i.e.
        tools\build-check\pkg-probe-build\pkg was installed with
        tools\elevated-probe-safe-cycle.ps1 and the machine rebooted
        with test signing enabled.
      - Elevated PowerShell.
      - A USB mouse is attached (fallback pointer).

    Safety:
      - EvtDeviceAdd reads ProbeOnConnect, clears it, and flushes the key
        to disk BEFORE any command is sent. If probing bugchecks, the
        next boot loads the same driver with the probe disarmed, so the
        boot loop cannot repeat.
      - The probe never enables packet transform; the device is put back
        into stock PS/2 mode with F4 on every path.

    Log: tools\probe-run.log (survives a bugcheck / reboot)
#>
Write-Warning 'probe-run.ps1 is obsolete (it assumed AddDevice consumes the arm). Use tools\manual-bringup.ps1 instead.'
exit 1

$ErrorActionPreference = 'Stop'
$root = 'C:\Users\dellwithit\Documents\Default Project\dell-touchpad-driver'
$id   = 'ACPI\DLL0508\4&2FABCE83&0'
$key  = 'HKLM:\SYSTEM\CurrentControlSet\Services\Dll0508Filter\Parameters'
$names = @('Dll0508ProbeE6', 'Dll0508ProbeE7', 'Dll0508ProbeEC',
           'Dll0508ProbeClass', 'Dll0508ProbeE6Valid',
           'Dll0508ProbeStage', 'Dll0508ProbeStatus', 'Dll0508ProbeResult')

Start-Transcript -Path "$root\tools\probe-run.log" -Force
Write-Host "Probe run started $(Get-Date -Format o) as $env:USERNAME"

$admin = ([Security.Principal.WindowsPrincipal] `
    [Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $admin) {
    Write-Host 'ERROR: run this from an elevated PowerShell.'
    Stop-Transcript
    exit 1
}

$dev = Get-PnpDevice -InstanceId $id -ErrorAction SilentlyContinue
if (-not $dev) {
    Write-Host "ERROR: device $id not found."
    Stop-Transcript
    exit 2
}
Write-Host "Device status: $($dev.Status)"

if (-not (Test-Path $key)) {
    Write-Host "ERROR: $key missing - is the probe build installed and loaded?"
    Stop-Transcript
    exit 3
}

Write-Host '--- clearing previous results ---'
foreach ($n in $names) {
    Remove-ItemProperty -Path $key -Name $n -ErrorAction SilentlyContinue
}

Write-Host '--- arming one-shot probe ---'
Set-ItemProperty -Path $key -Name ProbeOnConnect -Value 1 -Type DWord
Write-Host 'ProbeOnConnect=1 (driver clears and flushes it before sending)'

Write-Host '--- restarting the touchpad device ---'
pnputil /restart-device "$id"
Write-Host "pnputil exit: $LASTEXITCODE"

# EvtDeviceAdd consumes the arm and the work item writes stage=done last.
$deadline = (Get-Date).AddSeconds(20)
do {
    Start-Sleep -Milliseconds 500
    $p = Get-ItemProperty -Path $key -ErrorAction SilentlyContinue
} while ((Get-Date) -lt $deadline -and $p.Dll0508ProbeStage -ne 'done')

Write-Host '--- results ---'
$p = Get-ItemProperty -Path $key -ErrorAction SilentlyContinue
if ($p.ProbeOnConnect -eq 1) {
    Write-Host 'WARNING: ProbeOnConnect is still 1 - EvtDeviceAdd did not run.'
    Write-Host 'Check test signing (bcdedit), device status, and that the probe build is installed.'
} elseif ($p.Dll0508ProbeStage -ne 'done') {
    Write-Host "WARNING: probe did not finish (stage=$($p.Dll0508ProbeStage))."
    Write-Host 'A reboot is safe: the arm was already cleared before any command.'
} else {
    foreach ($n in $names) {
        $v = $p.$n
        if ($null -ne $v) { Write-Host ("{0} = {1}" -f $n, $v) }
    }
}
Write-Host 'The probe leaves the device in stock PS/2 mode; the touchpad must keep working.'
Write-Host "Probe run finished $(Get-Date -Format o)"
Stop-Transcript
