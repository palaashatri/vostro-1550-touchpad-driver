<#
.SYNOPSIS
    Manual on-demand Dll0508Filter bring-up trigger (Phase 2).

.DESCRIPTION
    Run from an ELEVATED PowerShell, well after boot (device stable -
    never during the first minute after logon). Steps:
      1. Creates a System Restore point.
      2. Resets the brake (TransformStatus=0) and arms the one-shot
         probe (ProbeOnConnect=1). EnableTransform stays 0 unless
         -Full is passed (ident-only first, register writes second).
      3. Clears diagnostic history values.
      4. Fires the driver control-device IOCTL (\\.\Dll0508Bringup),
         which enqueues the bring-up work item on the stable, running
         device.
      5. Polls the registry diagnostics and prints the outcome.

    The driver never sends PS/2 commands at boot any more (boot-time
    device recreation wedged/crashed the machine repeatedly on
    2026-12-16). If this crashes the machine, System Restore to the
    point created above (or the Dll0508Filter uninstaller) recovers.

.PARAMETER Full
    Also enable the v3 register-init + transform (gestures). Without
    it, only identification runs and results are reported.
#>
param(
    [switch]$Full,
    [switch]$ResetBrake,
    [int]$PointerSpeed = -1,
    [int]$PointerAccel = -1,
    [int]$ScrollStep = -1,
    [int]$ScrollFlags = -1,
    [int]$TapEnabled = -1,
    [int]$TapMoveMax = -1,
    [int]$TapTimeMs = -1
)

$ErrorActionPreference = 'Continue'
$mech = 'HKLM:\SYSTEM\CurrentControlSet\Services\Dll0508Filter\Parameters'
$ioctl = 0x222000  # CTL_CODE(FILE_DEVICE_UNKNOWN=0x22, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)

$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Write-Host 'ERROR: run this script from an elevated (Administrator) PowerShell.' -ForegroundColor Red
    exit 1
}
if (-not (Test-Path $mech)) {
    Write-Host 'ERROR: Dll0508Filter service Parameters key missing - driver not installed?' -ForegroundColor Red
    exit 1
}

Start-Transcript -Path (Join-Path $PSScriptRoot 'manual-bringup.log') -Force
Write-Host "MANUAL_BRINGUP_START $(Get-Date -Format o) Full=$([bool]$Full)"

$brakeStatus = 0
try { $brakeStatus = [int](Get-ItemProperty $mech -Name 'TransformStatus' -ErrorAction Stop).TransformStatus } catch { $brakeStatus = 0 }
if ($brakeStatus -ne 0 -and -not $ResetBrake) {
    Write-Host "ABORT: boot-loop brake is set (TransformStatus=$brakeStatus). A previous attempt may have crashed or the transform is still active. Re-run with -ResetBrake if you are sure." -ForegroundColor Red
    Stop-Transcript | Out-Null
    exit 2
}

Write-Host '--- restore point ---'
$srKey = 'HKLM:\Software\Microsoft\Windows NT\CurrentVersion\SystemRestore'
$hadFreq = $null -ne (Get-ItemProperty $srKey -Name 'SystemRestorePointCreationFrequency' -ErrorAction SilentlyContinue)
$oldFreq = if ($hadFreq) { (Get-ItemProperty $srKey -Name 'SystemRestorePointCreationFrequency').SystemRestorePointCreationFrequency } else { $null }
try {
    New-ItemProperty -Path $srKey -Name 'SystemRestorePointCreationFrequency' -Value 0 -PropertyType DWord -Force | Out-Null
    Checkpoint-Computer -Description ("Before manual Dll0508 bring-up ({0})" -f ($(if ($Full) { 'FULL v3 init' } else { 'ident only' }))) -ErrorAction Stop
    Write-Host 'RESTORE_POINT=created'
} catch {
    Write-Host "RESTORE_POINT_FAILED=$($_.Exception.Message) - aborting (restore point required)"
    if ($hadFreq) { New-ItemProperty -Path $srKey -Name 'SystemRestorePointCreationFrequency' -Value $oldFreq -PropertyType DWord -Force | Out-Null }
    else { Remove-ItemProperty -Path $srKey -Name 'SystemRestorePointCreationFrequency' -ErrorAction SilentlyContinue }
    exit 1
}
if ($hadFreq) { New-ItemProperty -Path $srKey -Name 'SystemRestorePointCreationFrequency' -Value $oldFreq -PropertyType DWord -Force | Out-Null }
else { Remove-ItemProperty -Path $srKey -Name 'SystemRestorePointCreationFrequency' -ErrorAction SilentlyContinue }

Write-Host '--- registry gates ---'
foreach ($hn in @('Dll0508HistNext','Dll0508BringupSeq','Dll0508StatusWriteStatus','Dll0508AttemptBoot','Dll0508ProbeE6','Dll0508ProbeE7','Dll0508ProbeEC','Dll0508ProbeClass','Dll0508ProbeResult','Dll0508ProbeE6Valid','Dll0508TransformState','Dll0508SendFailStage','Dll0508SendFailStatus','Dll0508SendFailCmd','Dll0508SendAckBefore','Dll0508SendAckAfter') + (0..15 | ForEach-Object { 'Dll0508Hist{0:D2}' -f $_ })) {
    Remove-ItemProperty -Path $mech -Name $hn -ErrorAction SilentlyContinue
}
if ($brakeStatus -ne 0) {
    Write-Host "BRAKE_RESET: TransformStatus was $brakeStatus; -ResetBrake given, clearing."
}
New-ItemProperty -Path $mech -Name 'TransformStatus' -Value 0 -PropertyType DWord -Force | Out-Null
New-ItemProperty -Path $mech -Name 'EnableTransform' -Value ($(if ($Full) { 1 } else { 0 })) -PropertyType DWord -Force | Out-Null
New-ItemProperty -Path $mech -Name 'ProbeOnConnect' -Value 1 -PropertyType DWord -Force | Out-Null
if (-not (Get-ItemProperty $mech -Name 'ScrollStep' -ErrorAction SilentlyContinue)) {
    New-ItemProperty -Path $mech -Name 'ScrollStep' -Value 80 -PropertyType DWord -Force | Out-Null
}
if (-not (Get-ItemProperty $mech -Name 'PointerSpeed' -ErrorAction SilentlyContinue)) {
    New-ItemProperty -Path $mech -Name 'PointerSpeed' -Value 25 -PropertyType DWord -Force | Out-Null
}
if (-not (Get-ItemProperty $mech -Name 'PointerAccel' -ErrorAction SilentlyContinue)) {
    New-ItemProperty -Path $mech -Name 'PointerAccel' -Value 40 -PropertyType DWord -Force | Out-Null
}
if (-not (Get-ItemProperty $mech -Name 'TapEnabled' -ErrorAction SilentlyContinue)) {
    New-ItemProperty -Path $mech -Name 'TapEnabled' -Value 1 -PropertyType DWord -Force | Out-Null
}
if (-not (Get-ItemProperty $mech -Name 'TapMoveMax' -ErrorAction SilentlyContinue)) {
    New-ItemProperty -Path $mech -Name 'TapMoveMax' -Value 30 -PropertyType DWord -Force | Out-Null
}
if (-not (Get-ItemProperty $mech -Name 'TapTimeMs' -ErrorAction SilentlyContinue)) {
    New-ItemProperty -Path $mech -Name 'TapTimeMs' -Value 250 -PropertyType DWord -Force | Out-Null
}
if (-not (Get-ItemProperty $mech -Name 'ScrollFlags' -ErrorAction SilentlyContinue)) {
    New-ItemProperty -Path $mech -Name 'ScrollFlags' -Value 0 -PropertyType DWord -Force | Out-Null
}
if ($PointerSpeed -ge 0) { New-ItemProperty -Path $mech -Name 'PointerSpeed' -Value $PointerSpeed -PropertyType DWord -Force | Out-Null }
if ($PointerAccel -ge 0) { New-ItemProperty -Path $mech -Name 'PointerAccel' -Value $PointerAccel -PropertyType DWord -Force | Out-Null }
if ($ScrollStep -ge 0) { New-ItemProperty -Path $mech -Name 'ScrollStep' -Value $ScrollStep -PropertyType DWord -Force | Out-Null }
if ($ScrollFlags -ge 0) { New-ItemProperty -Path $mech -Name 'ScrollFlags' -Value $ScrollFlags -PropertyType DWord -Force | Out-Null }
if ($TapEnabled -ge 0) { New-ItemProperty -Path $mech -Name 'TapEnabled' -Value $TapEnabled -PropertyType DWord -Force | Out-Null }
if ($TapMoveMax -ge 0) { New-ItemProperty -Path $mech -Name 'TapMoveMax' -Value $TapMoveMax -PropertyType DWord -Force | Out-Null }
if ($TapTimeMs -ge 0) { New-ItemProperty -Path $mech -Name 'TapTimeMs' -Value $TapTimeMs -PropertyType DWord -Force | Out-Null }
$sv = Get-ItemProperty $mech
Write-Host "ARMED enableTransform=$(if ($Full) { 1 } else { 0 }) probeOnConnect=1 transformStatus=0 pointerSpeed=$($sv.PointerSpeed) pointerAccel=$($sv.PointerAccel) scrollStep=$($sv.ScrollStep) scrollFlags=$($sv.ScrollFlags) tapEnabled=$($sv.TapEnabled) tapMoveMax=$($sv.TapMoveMax) tapTimeMs=$($sv.TapTimeMs)"

Write-Host '--- firing device-interface IOCTL ---'
$cs = @'
using System;
using System.Runtime.InteropServices;
public static class Dll0508Trigger {
    [DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)]
    static extern IntPtr CreateFile(string name, uint access, uint shareMode, IntPtr sec, uint creation, uint flags, IntPtr template);
    [DllImport("kernel32.dll", SetLastError=true)]
    static extern bool DeviceIoControl(IntPtr dev, uint code, IntPtr inBuf, uint inSize, IntPtr outBuf, uint outSize, out uint returned, IntPtr overlapped);
    [DllImport("kernel32.dll", SetLastError=true)]
    static extern bool CloseHandle(IntPtr h);
    public static bool Fire(string path, uint code, out int gle) {
        IntPtr h = CreateFile(path, 0x40000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero); // GENERIC_WRITE, share all, OPEN_EXISTING
        if (h == new IntPtr(-1)) { gle = Marshal.GetLastWin32Error(); return false; }
        try {
            uint ret;
            bool ok = DeviceIoControl(h, code, IntPtr.Zero, 0, IntPtr.Zero, 0, out ret, IntPtr.Zero);
            gle = Marshal.GetLastWin32Error();
            return ok;
        } finally { CloseHandle(h); }
    }
}
'@
try {
    Add-Type -TypeDefinition $cs -Language CSharp -ErrorAction Stop
} catch {
    Write-Host "ERROR compiling trigger helper: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
}
# Control device symlink created in DriverEntry (see Dll0508Filter.c).
$path = '\\.\Dll0508Bringup'
Write-Host "DEVICE_PATH=$path"
$gle = 0
$ok = [Dll0508Trigger]::Fire($path, [uint32]$ioctl, [ref]$gle)
Write-Host "IOCTL_OK=$ok WIN32=$gle"
if (-not $ok) {
    # Nothing consumed the arm: disarm so a later driver reload cannot act on it.
    New-ItemProperty -Path $mech -Name 'ProbeOnConnect' -Value 0 -PropertyType DWord -Force | Out-Null
    New-ItemProperty -Path $mech -Name 'EnableTransform' -Value 0 -PropertyType DWord -Force | Out-Null
    Stop-Transcript | Out-Null
    exit 1
}

Write-Host '--- waiting for bring-up outcome (up to 60s) ---'
$terminal = @('done','transform-active','v3-init-failed','braked-transform-status','f5-failed','status-write-failed','idle-no-arm','wi-superseded','wi-superseded-mid','wi-duplicate-silent','wi-stopped-mid-init')
$lastStage = ''
for ($i = 0; $i -lt 60; $i++) {
    Start-Sleep -Seconds 1
    $v = Get-ItemProperty $mech -ErrorAction SilentlyContinue
    if ($v) {
        $lastStage = $v.Dll0508ProbeStage
        if ($terminal -contains $lastStage) { break }
    }
}
$v = Get-ItemProperty $mech -ErrorAction SilentlyContinue
if ($v) {
    'Dll0508ProbeStage','Dll0508ProbeStatus','Dll0508TransformState','TransformStatus','Dll0508ProbeClass','Dll0508ProbeResult','Dll0508ProbeE6','Dll0508ProbeE7','Dll0508ProbeEC','Dll0508ProbeE6Valid','ProbeOnConnect','PointerSpeed','PointerAccel','ScrollStep','ScrollFlags','TapEnabled','TapMoveMax','TapTimeMs' | ForEach-Object {
        if ($null -ne $v.$_) { "$_=$($v.$_)" }
    }
    Write-Host '--- history (slot order may interleave across incarnations; @N = seconds since boot) ---'
    0..15 | ForEach-Object { $n = 'Dll0508Hist{0:D2}' -f $_; if ($null -ne $v.$n) { "$n=$($v.$n)" } }
    if ($null -ne $v.Dll0508SendFailStage) {
        "SEND_FAIL stage=$($v.Dll0508SendFailStage) status=0x{0:X8} cmd=0x{1:X2} ackBefore=$($v.Dll0508SendAckBefore) ackAfter=$($v.Dll0508SendAckAfter)" -f ([uint32]$v.Dll0508SendFailStatus), ([uint32]$v.Dll0508SendFailCmd)
    }
}
Write-Host 'NEXT=If state=active: test 1-finger move/click, 2-finger scroll (V+H), 1/2/3-finger taps. Live tuning: use TouchpadSettings.exe (writes Parameters + reload IOCTL) or retrigger -Full with -PointerSpeed (5..50 %), -PointerAccel (0..100), -ScrollStep (5..500), -ScrollFlags (bit0 V invert, bit1 H invert), -TapEnabled (0/1), -TapMoveMax (5..200 raw counts), -TapTimeMs (100..600 ms).'

Stop-Transcript | Out-Null
