<#
.SYNOPSIS
    Record the mouse events that Windows delivers to user mode while you
    use the touchpad, as a CSV file, for comparison with the raw pad capture.

.DESCRIPTION
    Installs a WH_MOUSE_LL hook for the duration you choose, then writes one
    CSV row per mouse event and removes the hook. The hook is always removed,
    even if the script is stopped early.

    What is recorded: for each mouse event, the time, event name, pointer
    x/y, the wheel or X-button data, and whether the event was injected.

    What is NOT recorded: no keyboard hook is installed, so no keystrokes are
    seen; window titles and process names are not read.

    Timestamps use QueryInterruptTime, the same 100 ns clock family as the
    raw pad capture (1 ms = 10000 ticks).

    Output columns: ticks_100ns,event,x,y,data,injected

.PARAMETER Output
    CSV file to write. Relative paths are resolved from the current folder.

.PARAMETER DurationSeconds
    How long to record. Default 90.

.EXAMPLE
    .\tools\record-mouse-output.ps1 -Output evidence\dell-mouse.csv -DurationSeconds 90
#>
param(
    [Parameter(Mandatory = $true)][string]$Output,
    [ValidateRange(1, 3600)][int]$DurationSeconds = 90
)

$ErrorActionPreference = 'Stop'

Add-Type -TypeDefinition @'
using System;
using System.Collections.Concurrent;
using System.ComponentModel;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

public static class MouseOutputRecorder {
    private delegate IntPtr LowLevelMouseProc(int nCode, IntPtr wParam, IntPtr lParam);

    [StructLayout(LayoutKind.Sequential)]
    private struct POINT { public int x; public int y; }

    [StructLayout(LayoutKind.Sequential)]
    private struct MSLLHOOKSTRUCT {
        public POINT pt;
        public uint mouseData;
        public uint flags;
        public uint time;
        public IntPtr dwExtraInfo;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct MSG {
        public IntPtr hwnd;
        public uint message;
        public IntPtr wParam;
        public IntPtr lParam;
        public uint time;
        public POINT pt;
    }

    [DllImport("user32.dll", SetLastError = true)]
    private static extern IntPtr SetWindowsHookEx(int idHook, LowLevelMouseProc lpfn, IntPtr hMod, uint dwThreadId);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern bool UnhookWindowsHookEx(IntPtr hhk);

    [DllImport("user32.dll")]
    private static extern IntPtr CallNextHookEx(IntPtr hhk, int nCode, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll")]
    private static extern int GetMessage(out MSG lpMsg, IntPtr hWnd, uint wMsgFilterMin, uint wMsgFilterMax);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern bool PostThreadMessage(uint idThread, uint Msg, IntPtr wParam, IntPtr lParam);

    [DllImport("kernel32.dll")]
    private static extern uint GetCurrentThreadId();

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern IntPtr GetModuleHandle(string lpModuleName);

    [DllImport("api-ms-win-core-realtime-l1-1-1.dll")]
    private static extern void QueryInterruptTime(out ulong InterruptTime);

    private const int WH_MOUSE_LL = 14;
    private const uint WM_QUIT = 0x0012;
    private const uint LLMHF_INJECTED = 0x1;

    // Filled by the hook callback; drained to the CSV after the hook is removed.
    private static readonly ConcurrentQueue<string> Rows = new ConcurrentQueue<string>();
    // Held in a static so the delegate is not garbage collected while hooked.
    private static LowLevelMouseProc _proc;

    private static string EventName(uint msg) {
        switch (msg) {
            case 0x0200: return "MOVE";
            case 0x0201: return "LBUTTON_DOWN";
            case 0x0202: return "LBUTTON_UP";
            case 0x0204: return "RBUTTON_DOWN";
            case 0x0205: return "RBUTTON_UP";
            case 0x0207: return "MBUTTON_DOWN";
            case 0x0208: return "MBUTTON_UP";
            case 0x020A: return "WHEEL";
            case 0x020B: return "XBUTTON_DOWN";
            case 0x020C: return "XBUTTON_UP";
            case 0x020E: return "HWHEEL";
            default: return "OTHER";
        }
    }

    // Light callback: read the event, queue one string, pass it on.
    private static IntPtr Hook(int nCode, IntPtr wParam, IntPtr lParam) {
        if (nCode >= 0) {
            ulong ticks;
            QueryInterruptTime(out ticks);
            MSLLHOOKSTRUCT s = (MSLLHOOKSTRUCT)Marshal.PtrToStructure(lParam, typeof(MSLLHOOKSTRUCT));
            uint msg = (uint)wParam.ToInt64();
            int injected = (s.flags & LLMHF_INJECTED) != 0 ? 1 : 0;
            // The high word holds the signed wheel delta (120 per notch) or X-button number.
            int data = unchecked((short)(s.mouseData >> 16));
            Rows.Enqueue(ticks + "," + EventName(msg) + "," + s.pt.x + "," + s.pt.y + "," + data + "," + injected);
        }
        return CallNextHookEx(IntPtr.Zero, nCode, wParam, lParam);
    }

    private static IntPtr _hook = IntPtr.Zero;

    // Installs the hook on this thread. Call Pump and Stop on the same thread.
    public static void Start() {
        _proc = Hook;
        _hook = SetWindowsHookEx(WH_MOUSE_LL, _proc, GetModuleHandle(null), 0);
        if (_hook == IntPtr.Zero) {
            throw new Win32Exception(Marshal.GetLastWin32Error());
        }
    }

    // Pumps messages for a short time. PowerShell cannot interrupt a .NET
    // call, so the script calls this in a loop to stay stoppable (Ctrl+C).
    public static void Pump(int milliseconds) {
        uint threadId = GetCurrentThreadId();
        using (Timer stopTimer = new Timer(delegate(object state) {
            PostThreadMessage(threadId, WM_QUIT, IntPtr.Zero, IntPtr.Zero);
        }, null, milliseconds, Timeout.Infinite)) {
            MSG msg;
            while (GetMessage(out msg, IntPtr.Zero, 0, 0) > 0) {
                // Messages are not dispatched; the hook runs during GetMessage.
            }
        }
    }

    // Removes the hook, then writes the CSV. Returns the number of rows.
    public static int Stop(string outputPath) {
        if (_hook == IntPtr.Zero) return 0;
        UnhookWindowsHookEx(_hook);
        _hook = IntPtr.Zero;

        int count = 0;
        using (StreamWriter w = new StreamWriter(outputPath, false, new UTF8Encoding(false))) {
            w.WriteLine("ticks_100ns,event,x,y,data,injected");
            string row;
            while (Rows.TryDequeue(out row)) {
                w.WriteLine(row);
                count++;
            }
        }
        return count;
    }
}
'@

$fullOutput = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
$outDir = Split-Path $fullOutput -Parent
if ($outDir -and -not (Test-Path $outDir)) { New-Item -ItemType Directory -Force $outDir | Out-Null }

Write-Host "Recording mouse events for $DurationSeconds s -> $(Split-Path $fullOutput -Leaf)"
Write-Host "No keyboard input, window titles or process names are recorded."
$sw = [Diagnostics.Stopwatch]::StartNew()
try {
    [MouseOutputRecorder]::Start()
    while ($sw.Elapsed.TotalSeconds -lt $DurationSeconds) { [MouseOutputRecorder]::Pump(200) }
} finally {
    # Runs on Ctrl+C too, so an early stop still saves the events so far.
    $rows = [MouseOutputRecorder]::Stop($fullOutput)
}
Write-Host "Saved $rows mouse events to $(Split-Path $fullOutput -Leaf)"
