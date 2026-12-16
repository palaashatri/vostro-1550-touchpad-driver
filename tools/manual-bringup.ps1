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
      4. Fires the driver device-interface IOCTL, which enqueues the
         bring-up work item on the stable, running device.
      5. Polls the registry diagnostics and prints the outcome.

    The driver never sends PS/2 commands at boot any more (boot-time
    device recreation wedged/crashed the machine repeatedly on
    2026-12-16). If this crashes the machine, System Restore to the
    point created above (or the Dll0508Filter uninstaller) recovers.

.PARAMETER Full
    Also enable the v3 register-init + transform (gestures). Without
    it, only identification runs and results are reported.
#>
param([switch]$Full)

$ErrorActionPreference = 'Continue'
$mech = 'HKLM:\SYSTEM\CurrentControlSet\Services\Dll0508Filter\Parameters'
$guidStr = '{6D9A4C21-8F3E-4B7A-9C1D-52E84703B592}'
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
foreach ($hn in @('Dll0508HistNext','Dll0508BringupSeq','Dll0508StatusWriteStatus','Dll0508AttemptBoot','Dll0508ProbeE6','Dll0508ProbeE7','Dll0508ProbeEC','Dll0508ProbeClass','Dll0508ProbeResult','Dll0508ProbeE6Valid','Dll0508TransformState') + (0..15 | ForEach-Object { 'Dll0508Hist{0:D2}' -f $_ })) {
    Remove-ItemProperty -Path $mech -Name $hn -ErrorAction SilentlyContinue
}
New-ItemProperty -Path $mech -Name 'TransformStatus' -Value 0 -PropertyType DWord -Force | Out-Null
New-ItemProperty -Path $mech -Name 'EnableTransform' -Value ($(if ($Full) { 1 } else { 0 })) -PropertyType DWord -Force | Out-Null
New-ItemProperty -Path $mech -Name 'ProbeOnConnect' -Value 1 -PropertyType DWord -Force | Out-Null
if (-not (Get-ItemProperty $mech -Name 'ScrollStep' -ErrorAction SilentlyContinue)) {
    New-ItemProperty -Path $mech -Name 'ScrollStep' -Value 30 -PropertyType DWord -Force | Out-Null
}
Write-Host "ARMED enableTransform=$(if ($Full) { 1 } else { 0 }) probeOnConnect=1 transformStatus=0"

Write-Host '--- firing device-interface IOCTL ---'
$cs = @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class Dll0508Trigger {
    [DllImport("setupapi.dll", SetLastError=true)]
    static extern IntPtr SetupDiGetClassDevs(ref Guid info, string enumerator, IntPtr hwndParent, uint flags);
    [DllImport("setupapi.dll", SetLastError=true)]
    static extern bool SetupDiEnumDeviceInterfaces(IntPtr devs, IntPtr devInfo, ref Guid info, uint memberIndex, ref SP_DEVICE_INTERFACE_DATA data);
    [DllImport("setupapi.dll", SetLastError=true, CharSet=CharSet.Unicode)]
    static extern bool SetupDiGetDeviceInterfaceDetail(IntPtr devs, ref SP_DEVICE_INTERFACE_DATA data, IntPtr detail, uint size, out uint required, ref SP_DEVINFO_DATA info);
    [DllImport("setupapi.dll", SetLastError=true)]
    static extern bool SetupDiDestroyDeviceInfoList(IntPtr devs);
    [DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)]
    static extern IntPtr CreateFile(string name, uint access, uint shareMode, IntPtr sec, uint creation, uint flags, IntPtr template);
    [DllImport("kernel32.dll", SetLastError=true)]
    static extern bool DeviceIoControl(IntPtr dev, uint code, IntPtr inBuf, uint inSize, IntPtr outBuf, uint outSize, out uint returned, IntPtr overlapped);
    [DllImport("kernel32.dll", SetLastError=true)]
    static extern bool CloseHandle(IntPtr h);
    [StructLayout(LayoutKind.Sequential)]
    struct SP_DEVICE_INTERFACE_DATA { public uint cbSize; public Guid InterfaceClassGuid; public uint Flags; public IntPtr Reserved; }
    [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)]
    struct SP_DEVINFO_DATA { public uint cbSize; public Guid ClassGuid; public uint DevInst; public IntPtr Reserved; }
    public static string GetPath(string guidText) {
        Guid g = new Guid(guidText);
        IntPtr devs = SetupDiGetClassDevs(ref g, null, IntPtr.Zero, 0x12); // DIGCF_PRESENT|DIGCF_DEVICEINTERFACE
        if (devs == IntPtr.Zero || devs == new IntPtr(-1)) return null;
        try {
            SP_DEVICE_INTERFACE_DATA data = new SP_DEVICE_INTERFACE_DATA();
            data.cbSize = (uint)Marshal.SizeOf(data);
            if (!SetupDiEnumDeviceInterfaces(devs, IntPtr.Zero, ref g, 0, ref data)) return null;
            uint required = 0;
            SP_DEVINFO_DATA info0 = new SP_DEVINFO_DATA();
            info0.cbSize = (uint)Marshal.SizeOf(info0);
            SetupDiGetDeviceInterfaceDetail(devs, ref data, IntPtr.Zero, 0, out required, ref info0);
            byte[] buf = new byte[required];
            GCHandle h = GCHandle.Alloc(buf, GCHandleType.Pinned);
            try {
                SP_DEVINFO_DATA info = new SP_DEVINFO_DATA();
                info.cbSize = (uint)Marshal.SizeOf(info);
                // first 4 bytes of detail buffer = cbSize field
                Marshal.WriteInt32(h.AddrOfPinnedObject(), (int)Marshal.SizeOf(typeof(uint)));
                if (!SetupDiGetDeviceInterfaceDetail(devs, ref data, h.AddrOfPinnedObject(), required, out required, ref info)) return null;
                return Marshal.PtrToStringUni(IntPtr.Add(h.AddrOfPinnedObject(), 4));
            } finally { h.Free(); }
        } finally { SetupDiDestroyDeviceInfoList(devs); }
    }
    public static bool Fire(string path, uint code, out int gle) {
        IntPtr h = CreateFile(path, 0x40000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero); // GENERIC_WRITE (READ denied by interface ACL), share all, OPEN_EXISTING
        gle = Marshal.GetLastWin32Error();
        if (h == new IntPtr(-1)) return false;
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
# Device path from the registry DeviceClasses key (deterministic;
# SetupDi enumeration proved unreliable here).
$dcKey = "HKLM:\SYSTEM\CurrentControlSet\Control\DeviceClasses\$guidStr"
$entry = Get-ChildItem $dcKey -ErrorAction SilentlyContinue | Select-Object -First 1
$path = $null
if ($entry) {
    $raw = $entry.PSChildName
    if ($raw.StartsWith('##?#')) { $path = '\\?\' + $raw.Substring(4) }
}
if (-not $path) {
    Write-Host 'ERROR: Dll0508 device interface not found (driver installed? started?)' -ForegroundColor Red
    exit 1
}
Write-Host "DEVICE_PATH=$path"
$gle = 0
$ok = [Dll0508Trigger]::Fire($path, [uint32]$ioctl, [ref]$gle)
Write-Host "IOCTL_OK=$ok WIN32=$gle"
if (-not $ok) { exit 1 }

Write-Host '--- waiting for bring-up outcome (up to 60s) ---'
$terminal = @('done','transform-active','v3-init-failed','braked-transform-status','f5-failed','status-write-failed')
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
    'Dll0508ProbeStage','Dll0508ProbeStatus','Dll0508TransformState','TransformStatus','Dll0508ProbeClass','Dll0508ProbeResult','Dll0508ProbeE6','Dll0508ProbeE7','Dll0508ProbeEC','Dll0508ProbeE6Valid','ProbeOnConnect' | ForEach-Object {
        if ($null -ne $v.$_) { "$_=$($v.$_)" }
    }
    Write-Host '--- history (slot order may interleave across incarnations; @N = seconds since boot) ---'
    0..15 | ForEach-Object { $n = 'Dll0508Hist{0:D2}' -f $_; if ($null -ne $v.$n) { "$n=$($v.$n)" } }
}
Write-Host 'NEXT=If state=active: test 1-finger move/click, then 2-finger scroll. If failed/braked: read history stages above before retrying.'
