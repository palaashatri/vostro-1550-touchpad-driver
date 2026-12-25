<#
.SYNOPSIS
    Guided M1 gesture capture: shows a live on-screen cue overlay while
    recording timestamped raw pad bytes from the capture-only filter.
    No keystrokes are logged.
#>
param([int]$DurationSeconds = 90, [string]$Output = 'tests\fixtures\gestures.bin')

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if (-not [System.IO.Path]::IsPathRooted($Output)) { $Output = Join-Path $root $Output }
$outDir = Split-Path $Output -Parent
if (-not (Test-Path $outDir)) { New-Item -ItemType Directory -Force $outDir | Out-Null }
$manifestPath = [System.IO.Path]::ChangeExtension($Output, '.json')
$logPath = Join-Path $root 'evidence\guided-capture.log'

Add-Type -AssemblyName System.Windows.Forms
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class CapDev {
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    public static extern IntPtr CreateFile(string name, uint access, uint share,
        IntPtr sec, uint disp, uint flags, IntPtr tmpl);
    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool DeviceIoControl(IntPtr h, uint code, IntPtr inBuf, uint inLen,
        IntPtr outBuf, uint outLen, out uint ret, IntPtr ovl);
    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool CloseHandle(IntPtr h);
    // Same clock as the driver's KeQueryInterruptTime timestamps.
    [DllImport("kernelbase.dll")]
    public static extern void QueryInterruptTime(out ulong ticks);
    public const uint GENERIC_READ = 0x80000000;
    public const uint OPEN_EXISTING = 3;
    public const uint IOCTL_READ = 0x00226008;
}
'@

$cues = @(
    'SEGMENT 1/6 (0-15s): Slow single-finger moves across the pad; lift and re-touch a few times',
    'SEGMENT 2/6 (15-30s): Fast single-finger swipes + 10 quick lift/re-touches',
    'SEGMENT 3/6 (30-45s): 10x 1-finger taps, 10x 2-finger taps, 10x 3-finger taps',
    'SEGMENT 4/6 (45-60s): 10x SHORT 2-finger swipes (no clicks), then vertical & horizontal scrolling',
    'SEGMENT 5/6 (60-75s): 3-finger flick up/down, 3-finger press-and-hold, 2-finger pinch open/close',
    'SEGMENT 6/6 (75-90s): Rest palm on pad ~5s, then type briefly on the keyboard'
)

$form = New-Object System.Windows.Forms.Form
$form.FormBorderStyle = 'None'
$form.TopMost = $true
$form.StartPosition = 'Manual'
$form.Size = New-Object System.Drawing.Size(900, 130)
$form.BackColor = [System.Drawing.Color]::FromArgb(20, 24, 32)
$wa = [System.Windows.Forms.Screen]::PrimaryScreen.WorkingArea
$x = [int]([Math]::Max(0, ($wa.Width - 900) / 2))
$y = [int]([Math]::Max(0, $wa.Bottom - 160))
$form.Location = New-Object System.Drawing.Point($x, $y)
$label = New-Object System.Windows.Forms.Label
$label.Dock = 'Fill'
$label.ForeColor = [System.Drawing.Color]::White
$label.Font = New-Object System.Drawing.Font('Segoe UI', 13, [System.Drawing.FontStyle]::Bold)
$label.TextAlign = [System.Drawing.ContentAlignment]::MiddleCenter
$label.Padding = New-Object System.Windows.Forms.Padding(20)
$form.Controls.Add($label)
$label.Text = 'STARTING CAPTURE... get your fingers ready on the Dell touchpad'
$form.Show()

$h = [CapDev]::CreateFile('\\.\Dll0508Capture', [CapDev]::GENERIC_READ, 0,
    [IntPtr]::Zero, [CapDev]::OPEN_EXISTING, 0, [IntPtr]::Zero)
if ($h -eq [IntPtr]::new(-1)) {
    $label.Text = 'ERROR: cannot open \\.\Dll0508Capture (is capture build installed?)'
    Start-Sleep -Seconds 5
    $form.Close()
    throw 'Capture device unavailable'
}

$entrySize = 16
$buf = [Runtime.InteropServices.Marshal]::AllocHGlobal($entrySize * 4096)
$drain = [uint32]0
[void][CapDev]::DeviceIoControl($h, [CapDev]::IOCTL_READ, [IntPtr]::Zero, 0,
    $buf, [uint32]($entrySize * 4096), [ref]$drain, [IntPtr]::Zero)

$fs = [System.IO.File]::Create($Output)
$startTicks = [uint64]0
[CapDev]::QueryInterruptTime([ref]$startTicks)
$sw = [Diagnostics.Stopwatch]::StartNew()
$total = 0L
$segment = -1
$readFailed = $false
$segmentStarts = New-Object System.Collections.Generic.List[double]
# Pad bytes 9..12 of each record hold the driver's cumulative lost-byte count
# (little-endian uint32). The baseline comes from the drain, so bytes lost
# before the first saved read are counted too. An empty drain gives none.
$baseLost = $null
if ($drain -ge $entrySize) {
    $baseLost = [uint32]([Runtime.InteropServices.Marshal]::ReadInt32($buf, [int]$drain - $entrySize + 9) -band 0xFFFFFFFFL)
}
$lastLost = if ($null -ne $baseLost) { $baseLost } else { [uint32]0 }
$log = @("GUIDED_CAPTURE_START $(Get-Date -Format o) -> $(Split-Path $Output -Leaf)")
try {
    while ($sw.Elapsed.TotalSeconds -lt $DurationSeconds) {
        $elapsed = $sw.Elapsed.TotalSeconds
        $seg = [Math]::Min([int][Math]::Floor($elapsed / 15), 5)
        if ($seg -ne $segment) {
            $segment = $seg
            $segmentStarts.Add([math]::Round($elapsed, 2))
            $label.Text = $cues[$seg] + "   [$( [int]$elapsed )s / ${DurationSeconds}s]"
            $log += ("SEG {0} @ {1:F1}s: {2}" -f ($seg + 1), $elapsed, $cues[$seg])
        }
        $ret = [uint32]0
        $ok = [CapDev]::DeviceIoControl($h, [CapDev]::IOCTL_READ, [IntPtr]::Zero, 0,
            $buf, [uint32]($entrySize * 4096), [ref]$ret, [IntPtr]::Zero)
        if (-not $ok) {
            $log += "ERROR DeviceIoControl $([Runtime.InteropServices.Marshal]::GetLastWin32Error())"
            $readFailed = $true
            break
        }
        $n = [int]($ret / $entrySize)
        if ($n -gt 0) {
            $bytes = New-Object byte[] ($n * $entrySize)
            [Runtime.InteropServices.Marshal]::Copy($buf, $bytes, 0, $bytes.Length)
            $fs.Write($bytes, 0, $bytes.Length)
            $total += $n
            $lastLost = [BitConverter]::ToUInt32($bytes, ($n - 1) * $entrySize + 9)
        }
        [System.Windows.Forms.Application]::DoEvents()
        if ($n -eq 0) { Start-Sleep -Milliseconds 20 }
    }
} finally {
    $sw.Stop()
    $label.Text = "CAPTURE DONE: $total records saved to $Output"
    $fs.Dispose()
    [Runtime.InteropServices.Marshal]::FreeHGlobal($buf)
    [void][CapDev]::CloseHandle($h)
    Start-Sleep -Seconds 3
    $form.Close()
}

# Without a baseline only a counter still at 0 proves that nothing was lost.
$lostBytes = $null
if ($readFailed) { Write-Host 'WARNING: a read failed, so the recording stopped early.' }
elseif ($null -ne $baseLost) { $lostBytes = [int64]$lastLost - [int64]$baseLost }
elseif ($total -gt 0 -and $lastLost -eq 0) { $lostBytes = 0L }
if ($null -eq $lostBytes) {
    Write-Host 'WARNING: lost bytes unknown (a read failed, or there was no reading before the start); do not assume it is complete.'
} elseif ($lostBytes -gt 0) {
    Write-Host "WARNING: driver reports $lostBytes bytes lost during this recording; do not use it as complete."
} else {
    Write-Host "Lost bytes during recording: $lostBytes"
}

$log += "SAVED $total records in $($sw.Elapsed.TotalSeconds.ToString('F1'))s, lost_bytes=$(if ($null -eq $lostBytes) { 'unknown' } else { $lostBytes })"
$log | Set-Content $logPath -Encoding UTF8
[ordered]@{
    output = [System.IO.Path]::GetFileName($Output)
    records = $total
    duration_s = [math]::Round($sw.Elapsed.TotalSeconds, 2)
    complete = -not $readFailed
    lost_bytes = $lostBytes
    # Cue times count from start_ticks, not from the first touch.
    start_ticks = $startTicks
    segment_starts_s = @($segmentStarts)
    cues = $cues
    record_format = 'uint64 ticks (100ns), uint8 byte, 7 pad bytes; pad[0..3] = cumulative lost bytes (LE uint32)'
    note = 'Live M1 gesture capture; no keystrokes logged.'
} | ConvertTo-Json | Set-Content $manifestPath -Encoding UTF8
