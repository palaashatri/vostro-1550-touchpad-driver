<#
.SYNOPSIS
    Record timestamped raw PS/2 bytes from the capture-only Dll0508Filter build
    (M1 of docs/PARITY-PLAN.md). Does NOT send any commands to the pad.

.DESCRIPTION
    Load the capture build BELOW Dell's driver:
      UpperFilters = Dll0508Filter, ApfiltrService
    (untested pairing; create a System Restore point first and keep the
    ApfiltrService rollback available). Then run this script elevated while
    performing scripted touchpad movements; press Ctrl-C to stop.

    Output: a binary file of 16-byte records [uint64 KeQueryInterruptTime ticks,
    byte data, 7 pad bytes] plus a .json manifest with count and duration.
#>
param(
    [string]$Output = 'tests\fixtures\capture.bin',
    [int]$DurationSeconds = 60
)

$ErrorActionPreference = 'Stop'

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class Dll0508Capture {
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    public static extern IntPtr CreateFile(string lpFileName, uint dwDesiredAccess,
        uint dwShareMode, IntPtr lpSecurityAttributes, uint dwCreationDisposition,
        uint dwFlagsAndAttributes, IntPtr hTemplateFile);
    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool DeviceIoControl(IntPtr hDevice, uint dwIoControlCode,
        IntPtr lpInBuffer, uint nInBufferSize, IntPtr lpOutBuffer, uint nOutBufferSize,
        out uint lpBytesReturned, IntPtr lpOverlapped);
    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool CloseHandle(IntPtr hObject);
    public const uint GENERIC_READ = 0x80000000;
    public const uint OPEN_EXISTING = 3;
    public const uint IOCTL_READ_CAPTURE = 0x00226008; // CTL_CODE(0x22, 0x802, METHOD_BUFFERED, FILE_READ_DATA)
}
'@

$path = '\\.\Dll0508Capture'
$h = [Dll0508Capture]::CreateFile($path, [Dll0508Capture]::GENERIC_READ, 0,
    [IntPtr]::Zero, [Dll0508Capture]::OPEN_EXISTING, 0, [IntPtr]::Zero)
if ($h -eq [IntPtr]::new(-1)) {
    throw "Cannot open $path (is the elevated capture build installed? error $([Runtime.InteropServices.Marshal]::GetLastWin32Error()))"
}

$entrySize = 16
$entriesPerRead = 4096
$buf = [Runtime.InteropServices.Marshal]::AllocHGlobal($entrySize * $entriesPerRead)
$outDir = Split-Path $Output -Parent
if ($outDir -and -not (Test-Path $outDir)) { New-Item -ItemType Directory -Force $outDir | Out-Null }
$fullOutput = if ($outDir) { Join-Path (Resolve-Path $outDir).Path (Split-Path $Output -Leaf) } else { (Join-Path (Get-Location).Path (Split-Path $Output -Leaf)) }
$fs = [System.IO.File]::Create($fullOutput)
# Drain any stale bytes accumulated in the ring since boot before recording.
$drainRet = [uint32]0
[void][Dll0508Capture]::DeviceIoControl($h, [Dll0508Capture]::IOCTL_READ_CAPTURE,
    [IntPtr]::Zero, 0, $buf, [uint32]($entrySize * $entriesPerRead), [ref]$drainRet, [IntPtr]::Zero)

$sw = [Diagnostics.Stopwatch]::StartNew()
$total = 0L
# Pad bytes 9..12 of each record hold the driver's cumulative lost-byte count
# (little-endian uint32). The baseline comes from the drain, so bytes lost
# before the first saved read are counted too. An empty drain gives none.
$baseLost = $null
if ($drainRet -ge $entrySize) {
    $baseLost = [uint32]([Runtime.InteropServices.Marshal]::ReadInt32($buf, [int]$drainRet - $entrySize + 9) -band 0xFFFFFFFFL)
}
$lastLost = if ($null -ne $baseLost) { $baseLost } else { [uint32]0 }
try {
    Write-Host "Recording from $path for up to ${DurationSeconds}s -> $Output (Ctrl-C to stop)"
    while ($sw.Elapsed.TotalSeconds -lt $DurationSeconds) {
        $ret = [uint32]0
        $ok = [Dll0508Capture]::DeviceIoControl($h, [Dll0508Capture]::IOCTL_READ_CAPTURE,
            [IntPtr]::Zero, 0, $buf, [uint32]($entrySize * $entriesPerRead), [ref]$ret, [IntPtr]::Zero)
        if (-not $ok) { throw "DeviceIoControl failed: $([Runtime.InteropServices.Marshal]::GetLastWin32Error())" }
        $n = [int]($ret / $entrySize)
        if ($n -gt 0) {
            $bytes = New-Object byte[] ($n * $entrySize)
            [Runtime.InteropServices.Marshal]::Copy($buf, $bytes, 0, $bytes.Length)
            $fs.Write($bytes, 0, $bytes.Length)
            $total += $n
            $lastLost = [BitConverter]::ToUInt32($bytes, ($n - 1) * $entrySize + 9)
        } else {
            Start-Sleep -Milliseconds 20
        }
    }
} finally {
    $sw.Stop()
    $fs.Dispose()
    [Runtime.InteropServices.Marshal]::FreeHGlobal($buf)
    [void][Dll0508Capture]::CloseHandle($h)
}

# Without a baseline only a counter still at 0 proves that nothing was lost.
$lostBytes = $null
if ($null -ne $baseLost) { $lostBytes = [int64]$lastLost - [int64]$baseLost }
elseif ($total -gt 0 -and $lastLost -eq 0) { $lostBytes = 0L }
if ($null -eq $lostBytes) {
    Write-Host 'WARNING: lost bytes unknown (no reading before the recording started); do not assume it is complete.'
} elseif ($lostBytes -gt 0) {
    Write-Host "WARNING: driver reports $lostBytes bytes lost during this recording; do not use it as complete."
} else {
    Write-Host "Lost bytes during recording: $lostBytes"
}

$manifest = [ordered]@{
    output = [System.IO.Path]::GetFileName($fullOutput)
    records = $total
    duration_s = [math]::Round($sw.Elapsed.TotalSeconds, 2)
    lost_bytes = $lostBytes
    record_format = 'uint64 ticks (100ns), uint8 byte, 7 pad bytes; pad[0..3] = cumulative lost bytes (LE uint32)'
    note = 'Raw pad bytes only; no keystrokes logged.'
}
$manifestPath = [System.IO.Path]::ChangeExtension($Output, '.json')
$manifest | ConvertTo-Json | Set-Content $manifestPath -Encoding UTF8
Write-Host "Saved $total records ($($sw.Elapsed.TotalSeconds.ToString('F1'))s) to $Output and $manifestPath"
