// Dell0508 touchpad - combined installer (driver + settings app).
//
// One self-contained, elevated console executable. The signed driver package,
// the settings app and the test certificate are embedded as resources
// (logical names: pkg/<file>, app/TouchpadSettings.exe, cert/<file>.cer).
//
//   Setup.exe                 install (interactive)
//   Setup.exe /quiet          install, no prompts
//   Setup.exe /uninstall      remove everything, restore the vendor stack
//   Setup.exe /arm            activate the filter now (what the logon task runs)
//
// Safeguards carried over from the PowerShell installers (docs\LEDGER.md):
// a System Restore point is mandatory (abort if it cannot be created), the
// driver is installed inert (bring-up gates disarmed), and bring-up only ever
// happens from the manual control-device IOCTL, never from a PnP callback.
//
// C# 5 compatible (built with the in-box .NET Framework csc).
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Management;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Security.Cryptography.X509Certificates;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using Microsoft.Win32;

internal static class Setup
{
    const string ProductName = "Dell Touchpad Driver (ALPS DLL0508)";
    const string UninstallKey = @"SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Dell0508Touchpad";
    const string StateKey = @"SOFTWARE\Dell0508Touchpad";
    const string ParamsKey = @"SYSTEM\CurrentControlSet\Services\Dll0508Filter\Parameters";
    const string ParamsKeyFull = @"HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Services\Dll0508Filter\Parameters";
    const string TaskName = "Dell0508 Touchpad Arm";
    const string ControlDevice = @"\\.\Dll0508Bringup";
    const uint IoctlTrigger = 0x222000;

    static string InstallDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles), "Dell Touchpad Settings");
    static string DataDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData), "Dell0508Touchpad");
    static string StartMenuDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.CommonPrograms), "Dell Touchpad");
    static string DesktopLink = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.CommonDesktopDirectory), "Touchpad Settings.lnk");

    static bool Quiet;
    static string LogFile;

    // ---------------------------------------------------------------- main
    static int Main(string[] argv)
    {
        List<string> args = new List<string>();
        foreach (string a in argv) args.Add(a.ToLowerInvariant());
        Quiet = args.Contains("/quiet") || args.Contains("/q") || args.Contains("/s");
        try
        {
            Directory.CreateDirectory(Path.Combine(DataDir, "logs"));
            LogFile = Path.Combine(DataDir, "logs", args.Contains("/arm") ? "arm.log" : "setup.log");
        }
        catch { LogFile = null; }

        int rc;
        try
        {
            if (args.Contains("/?") || args.Contains("/help") || args.Contains("-h")) { Help(); return 0; }
            Log("=== Dell0508 setup " + DriverVersion() + " started " + DateTime.Now.ToString("s") + " args=[" + string.Join(" ", argv) + "] ===");
            if (!IsElevated()) { Log("ERROR: must run elevated."); return Finish(1); }
            if (args.Contains("/arm")) rc = Arm(args.Contains("/auto"), args.Contains("/resetbrake"));
            else if (args.Contains("/uninstall")) rc = Uninstall(args.Contains("/force"));
            else rc = Install(args);
        }
        catch (Exception ex)
        {
            Log("FATAL: " + ex);
            rc = 1;
        }
        Log("=== exit code " + rc + " ===");
        return Finish(rc);
    }

    static int Finish(int rc)
    {
        if (!Quiet)
        {
            Console.WriteLine();
            Console.Write("Press Enter to close...");
            try { Console.ReadLine(); } catch { }
        }
        return rc;
    }

    static void Help()
    {
        Console.WriteLine(ProductName + " setup " + DriverVersion());
        Console.WriteLine("  Setup.exe                 install driver + settings app (interactive)");
        Console.WriteLine("  /quiet                    no prompts (install default: auto-arm on)");
        Console.WriteLine("  /autoarm | /noautoarm     (don't) activate the filter at every boot");
        Console.WriteLine("  /enable-testsigning       turn on Windows test signing if it is off (needs reboot)");
        Console.WriteLine("  /nodesktop                no desktop shortcut");
        Console.WriteLine("  /reboot                   restart automatically when finished if required");
        Console.WriteLine("  /uninstall [/force]       remove driver, app, task, certificate; restore vendor driver");
        Console.WriteLine("  /arm [/resetbrake]        activate the filter now (waits until 3 min after boot)");
    }

    // ------------------------------------------------------------- install
    static int Install(List<string> args)
    {
        string version = DriverVersion();
        Log(ProductName + " " + version + " installer");
        Log("This installs a TEST-SIGNED kernel driver. It needs Windows test signing ON and trusts");
        Log("the bundled test certificate (LocalMachine Root + TrustedPublisher). Test machines only.");

        if (Environment.OSVersion.Version.Major < 10 || Environment.OSVersion.Version.Build < 19041 || !Environment.Is64BitOperatingSystem)
        { Log("ERROR: requires 64-bit Windows 10 build 19041 or later."); return 1; }

        List<string> devs = FindDevices();
        if (devs.Count == 0) { Log("ERROR: no ACPI\\DLL0508 touchpad found on this machine; nothing to install for."); return 1; }
        Log("Touchpad device: " + devs[0]);

        bool testSigning = TestSigningOn();
        if (!testSigning)
        {
            if (args.Contains("/enable-testsigning"))
            {
                string o; int r = Run("bcdedit.exe", "/set testsigning on", out o);
                Log("bcdedit /set testsigning on -> " + r + " " + o.Trim());
                if (r != 0) { Log("ERROR: could not enable test signing (Secure Boot on?). Disable Secure Boot or enable test signing manually."); return 1; }
                Log("Test signing enabled. REBOOT, then run this installer again.");
                return 3010;
            }
            Log("ERROR: Windows test signing is OFF. Re-run with /enable-testsigning (or run");
            Log("'bcdedit /set testsigning on' yourself), reboot, then run this installer again.");
            return 1;
        }

        bool autoArm = !args.Contains("/noautoarm");
        if (!Quiet)
        {
            Console.WriteLine();
            Console.WriteLine("Will: create a System Restore point, trust the test certificate, install the");
            Console.WriteLine("driver, copy the settings app to '" + InstallDir + "', add shortcuts.");
            if (!Ask("Continue?", true)) { Log("Cancelled."); return 1; }
            if (!args.Contains("/autoarm") && !args.Contains("/noautoarm"))
                autoArm = Ask("Activate the touchpad filter automatically 3 minutes after every boot?\n  (needed for gestures after each restart; makes at most one restore point a day)", true);
        }

        Log("--- restore point (mandatory) ---");
        if (!CreateRestorePoint("Before Dell0508 touchpad driver " + version + " install"))
        { Log("ERROR: could not create a restore point; aborting (nothing changed)."); return 1; }

        string pkgDir = Path.Combine(DataDir, "pkg-" + version);
        ExtractAll("pkg/", pkgDir);
        string inf = Path.Combine(pkgDir, "Dll0508Filter.inf");
        if (!File.Exists(inf)) { Log("ERROR: embedded driver package is incomplete."); return 1; }

        Log("--- trust test certificate ---");
        byte[] cerBytes = ReadResource("cert/Dell0508Filter-Test.cer");
        if (cerBytes == null) { Log("ERROR: embedded certificate missing."); return 1; }
        AddCert(StoreName.Root, cerBytes);
        AddCert(StoreName.TrustedPublisher, cerBytes);

        Log("--- disarm bring-up gates, install driver ---");
        object prevEnable = null, prevProbe = null;
        using (RegistryKey p = Registry.LocalMachine.OpenSubKey(ParamsKey, true))
        {
            if (p != null)
            {
                prevEnable = p.GetValue("EnableTransform"); prevProbe = p.GetValue("ProbeOnConnect");
                p.SetValue("EnableTransform", 0, RegistryValueKind.DWord); p.SetValue("ProbeOnConnect", 0, RegistryValueKind.DWord);
            }
        }
        string outp;
        int rc = Run("pnputil.exe", "/add-driver \"" + inf + "\" /install", out outp);
        Log(outp.Trim());
        // 259 (ERROR_NO_MORE_ITEMS): this exact package is already installed and
        // up to date on the device - nothing changed, so leave the live state alone.
        bool unchanged = rc == 259;
        if (unchanged)
        {
            // Only believe "up to date" if the device really runs our package at this version.
            string cur = DeviceDriverVersion(devs[0]);
            string stk = DeviceStack(devs[0]);
            // pnputil prints the published name of the staged package ("oemNN.inf"); the device
            // must have selected exactly that INF (same-version look-alikes don't pass).
            Match pm = Regex.Match(outp, @"Published Name:\s*(oem\d+\.inf)", RegexOptions.IgnoreCase);
            string selInf = DeviceInfPath(devs[0]);
            bool infOk = pm.Success && string.Equals(pm.Groups[1].Value, selInf, StringComparison.OrdinalIgnoreCase);
            if (cur != version || !infOk || stk.IndexOf("Dll0508Filter", StringComparison.OrdinalIgnoreCase) < 0)
            {
                Log("ERROR: pnputil said up-to-date but the device reports driver '" + cur + "' (INF '" + selInf + "') with stack '" + stk + "'; not our " + version + " package " + (pm.Success ? pm.Groups[1].Value : "?") + ".");
                Log("Restart and run the installer again, or uninstall first.");
                RestoreGates(prevEnable, prevProbe);
                return 1;
            }
        }
        if (rc != 0 && rc != 3010 && !unchanged)
        {
            Log("ERROR: pnputil failed (" + rc + "). Driver NOT installed.");
            RestoreGates(prevEnable, prevProbe);
            return rc;
        }
        bool reboot = rc == 3010;
        using (RegistryKey p = Registry.LocalMachine.OpenSubKey(ParamsKey, true))
        {
            if (p != null)
            {
                if (unchanged)
                {
                    if (prevEnable != null) p.SetValue("EnableTransform", prevEnable, RegistryValueKind.DWord);
                    if (prevProbe != null) p.SetValue("ProbeOnConnect", prevProbe, RegistryValueKind.DWord);
                    Log("Driver " + version + " already installed and current; live state left untouched.");
                }
                else p.SetValue("TransformStatus", 0, RegistryValueKind.DWord);
            }
        }

        Log("--- settings app ---");
        Directory.CreateDirectory(InstallDir);
        string appExe = Path.Combine(InstallDir, "TouchpadSettings.exe");
        string setupExe = Path.Combine(InstallDir, "Setup.exe");
        try
        {
            File.WriteAllBytes(appExe, ReadResource("app/TouchpadSettings.exe"));
            string self = Assembly.GetExecutingAssembly().Location;
            if (!string.Equals(Path.GetFullPath(self), Path.GetFullPath(setupExe), StringComparison.OrdinalIgnoreCase))
                File.Copy(self, setupExe, true);
        }
        catch (Exception ex) { Log("ERROR copying files (is the settings app running?): " + ex.Message); return 1; }
        Log("Installed to " + InstallDir);

        Directory.CreateDirectory(StartMenuDir);
        MakeShortcut(Path.Combine(StartMenuDir, "Touchpad Settings.lnk"), appExe, "", "Tune the Dell touchpad driver");
        MakeShortcut(Path.Combine(StartMenuDir, "Activate touchpad filter.lnk"), setupExe, "/arm", "Re-activate the filter (needed after each restart if auto-arm is off)");
        MakeShortcut(Path.Combine(StartMenuDir, "Uninstall Dell touchpad driver.lnk"), setupExe, "/uninstall", "Remove the driver and app, restore the vendor driver");
        if (!args.Contains("/nodesktop")) MakeShortcut(DesktopLink, appExe, "", "Tune the Dell touchpad driver");

        using (RegistryKey k = Registry.LocalMachine.CreateSubKey(UninstallKey))
        {
            k.SetValue("DisplayName", ProductName);
            k.SetValue("DisplayVersion", version);
            k.SetValue("Publisher", "vostro-1550-touchpad-driver");
            k.SetValue("InstallLocation", InstallDir);
            k.SetValue("DisplayIcon", appExe);
            k.SetValue("UninstallString", "\"" + setupExe + "\" /uninstall");
            k.SetValue("NoModify", 1, RegistryValueKind.DWord);
            k.SetValue("NoRepair", 1, RegistryValueKind.DWord);
        }
        using (RegistryKey k = Registry.LocalMachine.CreateSubKey(StateKey))
            k.SetValue("Version", version);

        bool taskOk = autoArm ? CreateArmTask(setupExe) : DeleteArmTask();
        if (!taskOk)
        {
            Log(autoArm
                ? "WARNING: the boot task could not be created; activate manually after each restart (Start menu > Dell Touchpad > Activate touchpad filter)."
                : "WARNING: an existing boot task could not be removed; remove '" + TaskName + "' in Task Scheduler if you don't want auto-activation.");
        }

        Thread.Sleep(2000);
        Log("--- device state ---");
        Log(DeviceStatusLine(devs[0]));
        Log("Driver packages in store: " + string.Join(", ", OurDriverPackages().ToArray()));

        Log("");
        if (unchanged)
        {
            Log("Installed settings app and shortcuts. No restart needed: open Start menu > Dell Touchpad > Touchpad Settings.");
            return taskOk ? 0 : 4;
        }
        // A filter on a live PS/2 stack only takes effect after a restart; always ask for one.
        {
            Log("RESTART REQUIRED to load driver " + version + " (pnputil reboot flag: " + reboot + ").");
            Log(autoArm && taskOk
                ? "After the restart the filter activates itself ~3 minutes after boot. Then open 'Touchpad Settings'."
                : "After the restart run Start menu > Dell Touchpad > 'Activate touchpad filter', then 'Touchpad Settings'.");
            Log("If the touchpad ever misbehaves: Start menu > Dell Touchpad > Uninstall, or System Restore.");
            bool restart = args.Contains("/reboot");
            if (!restart && !Quiet) restart = Ask("Restart now?", false);
            if (restart)
            {
                string o; Run("shutdown.exe", "/r /t 30 /c \"Restarting to finish Dell touchpad driver install\"", out o);
                Log("Restarting in 30 seconds (shutdown /a cancels).");
            }
            return taskOk ? 3010 : 4;   // 4 = installed, restart needed, but the boot task step failed
        }
    }

    // ---------------------------------------------------------------- arm
    // Same sequence as tools\manual-bringup.ps1 -Full, non-interactive.
    static int Arm(bool auto, bool resetBrake)
    {
        Log("Arm: waiting for the device to be stable (>=180 s after boot)...");
        try
        {
            while (UptimeSeconds() < 180) Thread.Sleep(5000);
        }
        catch (Exception ex) { Log("uptime check failed (" + ex.Message + "); waiting 180 s"); Thread.Sleep(180000); }

        List<string> devs = FindDevices();
        if (devs.Count == 0) { Log("ABORT: touchpad device not present."); return 1; }
        if (DeviceProblem(devs[0]) != 0) { Log("ABORT: touchpad device not OK: " + DeviceStatusLine(devs[0])); return 1; }
        using (RegistryKey p = Registry.LocalMachine.OpenSubKey(ParamsKey, true))
        {
            if (p == null) { Log("ABORT: driver Parameters key missing - driver not installed/loaded (restart after install?)."); return 1; }
            int status = ToInt(p.GetValue("TransformStatus"));
            string state = p.GetValue("Dll0508TransformState") as string;
            // The registry values persist across boots (and across a crash), so they only
            // prove activation if THIS boot's arm recorded them.
            string bootId = BootId();
            string armedBoot = null;
            using (RegistryKey s = Registry.LocalMachine.OpenSubKey(StateKey)) { if (s != null) armedBoot = s.GetValue("ArmedBoot") as string; }
            // /resetbrake always re-runs the activation: live state can differ from the registry (e.g. after resume).
            if (!resetBrake && bootId != "unknown" && status == 2 && state == "active" && armedBoot == bootId) { Log("Already active in this boot (TransformStatus=2). Nothing to do."); return 0; }
            if (status != 0 && !resetBrake)
            {
                Log("ABORT: boot-loop brake set (TransformStatus=" + status + "). A previous attempt may have crashed. Re-run '/arm /resetbrake' if you are sure.");
                return 2;
            }
        }

        // Restore point: always for a manual arm; at most once per 24 h for the boot task.
        bool needRp = true;
        if (auto)
        {
            using (RegistryKey s = Registry.LocalMachine.CreateSubKey(StateKey))
            {
                string last = s.GetValue("LastArmRestorePointUtc") as string;
                DateTime t;
                if (last != null && DateTime.TryParse(last, null, System.Globalization.DateTimeStyles.RoundtripKind, out t) && (DateTime.UtcNow - t).TotalHours < 24) needRp = false;
            }
        }
        if (needRp)
        {
            if (!CreateRestorePoint("Before Dell0508 touchpad filter activation")) { Log("ABORT: restore point required but could not be created."); return 1; }
            using (RegistryKey s = Registry.LocalMachine.CreateSubKey(StateKey)) s.SetValue("LastArmRestorePointUtc", DateTime.UtcNow.ToString("o"));
        }
        else Log("Restore point made <24 h ago; skipping.");

        using (RegistryKey p = Registry.LocalMachine.OpenSubKey(ParamsKey, true))
        {
            foreach (string n in new string[] { "Dll0508HistNext", "Dll0508BringupSeq", "Dll0508StatusWriteStatus", "Dll0508AttemptBoot", "Dll0508ProbeE6", "Dll0508ProbeE7", "Dll0508ProbeEC", "Dll0508ProbeClass", "Dll0508ProbeResult", "Dll0508ProbeE6Valid", "Dll0508TransformState", "Dll0508SendFailStage", "Dll0508SendFailStatus", "Dll0508SendFailCmd", "Dll0508SendAckBefore", "Dll0508SendAckAfter", "Dll0508ProbeStage" })
                p.DeleteValue(n, false);
            for (int i = 0; i < 16; i++) p.DeleteValue("Dll0508Hist" + i.ToString("D2"), false);
            p.SetValue("TransformStatus", 0, RegistryValueKind.DWord);
            p.SetValue("EnableTransform", 1, RegistryValueKind.DWord);
            p.SetValue("ProbeOnConnect", 1, RegistryValueKind.DWord);
            SetDefault(p, "ScrollStep", 80); SetDefault(p, "PointerSpeed", 25); SetDefault(p, "PointerAccel", 40);
            SetDefault(p, "TapEnabled", 1); SetDefault(p, "TapMoveMax", 30); SetDefault(p, "TapTimeMs", 250); SetDefault(p, "ScrollFlags", 0);
        }

        int gle;
        bool ok = Fire(ControlDevice, IoctlTrigger, out gle);
        Log("IOCTL_OK=" + ok + " WIN32=" + gle);
        if (!ok)
        {
            using (RegistryKey p = Registry.LocalMachine.OpenSubKey(ParamsKey, true))
            { p.SetValue("ProbeOnConnect", 0, RegistryValueKind.DWord); p.SetValue("EnableTransform", 0, RegistryValueKind.DWord); }
            Log("Control device not reachable: is driver " + DriverVersion() + " loaded (restart after installing)?");
            return 1;
        }

        string[] terminal = { "done", "transform-active", "v3-init-failed", "braked-transform-status", "f5-failed", "status-write-failed", "idle-no-arm", "wi-superseded", "wi-superseded-mid", "wi-duplicate-silent", "wi-stopped-mid-init" };
        string stage = "";
        for (int i = 0; i < 60; i++)
        {
            Thread.Sleep(1000);
            stage = Registry.GetValue(ParamsKeyFull, "Dll0508ProbeStage", "") as string ?? "";
            if (Array.IndexOf(terminal, stage) >= 0) break;
        }
        Log("Dll0508ProbeStage=" + stage + " TransformState=" + Registry.GetValue(ParamsKeyFull, "Dll0508TransformState", "?") + " TransformStatus=" + Registry.GetValue(ParamsKeyFull, "TransformStatus", "?"));
        Log("Device: " + DeviceStatusLine(devs[0]));
        if (stage == "transform-active")
        {
            string bid = BootId();
            if (bid != "unknown") using (RegistryKey s = Registry.LocalMachine.CreateSubKey(StateKey)) s.SetValue("ArmedBoot", bid);
            return 0;
        }
        return 1;
    }

    // Identifies the current boot (LastBootUpTime, rounded to the minute to absorb clock jitter).
    static string BootId()
    {
        try
        {
            using (ManagementObjectSearcher q = new ManagementObjectSearcher("SELECT LastBootUpTime FROM Win32_OperatingSystem"))
                foreach (ManagementObject o in q.Get())
                    return ManagementDateTimeConverter.ToDateTime((string)o["LastBootUpTime"]).ToUniversalTime().ToString("yyyyMMddHHmm");
        }
        catch { }
        return "unknown";
    }

    // ----------------------------------------------------------- uninstall
    static int Uninstall(bool force)
    {
        Log("Uninstalling " + ProductName + "...");
        if (!CreateRestorePoint("Before Dell0508 touchpad driver uninstall"))
        {
            Log("ERROR: could not create a restore point; aborting (use /force to skip).");
            if (!force) return 1;
        }
        DeleteArmTask();

        List<string> pkgs = OurDriverPackages();
        if (pkgs.Count == 0) Log("No Dll0508Filter driver package found (already removed?).");
        bool deleteFailed = false;
        foreach (string oem in pkgs)
        {
            string o; int r = Run("pnputil.exe", "/delete-driver " + oem + " /uninstall /force", out o);
            Log("pnputil /delete-driver " + oem + " -> " + r + " " + o.Trim());
            if (r != 0 && r != 3010) deleteFailed = true;   // 3010 = removed, reboot needed
        }
        if (deleteFailed)
        {
            // Keep the certificate trust, shortcuts, uninstall entry, staged package and
            // app so the user can simply re-run the uninstall (or restore the restore point).
            Log("ERROR: at least one driver package could not be removed. Nothing else was cleaned up;");
            Log("re-run the uninstall after a restart, or use the System Restore point.");
            return 1;
        }
        Thread.Sleep(3000);

        List<string> devs = FindDevices();
        int result = 0;
        if (devs.Count > 0)
        {
            string stack = DeviceStack(devs[0]);
            Log("Stack now: " + stack);
            if (stack.IndexOf("ApfiltrService", StringComparison.OrdinalIgnoreCase) < 0)
            {
                string dell = null;
                try
                {
                    string repo = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows), @"System32\DriverStore\FileRepository");
                    foreach (string d in Directory.GetDirectories(repo, "apfiltr.inf_*"))
                    { string f = Path.Combine(d, "Apfiltr.inf"); if (File.Exists(f)) { dell = f; break; } }
                }
                catch { }
                if (dell != null)
                {
                    string o; int r = Run("pnputil.exe", "/add-driver \"" + dell + "\" /install", out o);
                    Log("Reinstalled vendor INF " + dell + " -> " + r);
                    stack = DeviceStack(devs[0]);
                    Log("Stack now: " + stack);
                }
                else Log("WARNING: vendor Apfiltr.inf not in the driver store; reinstall the Dell touchpad driver manually.");
                if (stack.IndexOf("ApfiltrService", StringComparison.OrdinalIgnoreCase) < 0)
                { Log("WARNING: ApfiltrService not in the stack; restart and re-check, or use System Restore."); result = 3; }
            }
        }

        byte[] cer = ReadResource("cert/Dell0508Filter-Test.cer");
        if (cer != null) { RemoveCert(StoreName.Root, cer); RemoveCert(StoreName.TrustedPublisher, cer); }

        TryDeleteFile(DesktopLink);
        try { if (Directory.Exists(StartMenuDir)) Directory.Delete(StartMenuDir, true); } catch (Exception ex) { Log("shortcut cleanup: " + ex.Message); }
        try { Registry.LocalMachine.DeleteSubKeyTree(UninstallKey, false); } catch { }
        try { Registry.LocalMachine.DeleteSubKeyTree(StateKey, false); } catch { }
        try { string d = DataDir; foreach (string sub in Directory.GetDirectories(d, "pkg-*")) Directory.Delete(sub, true); } catch { }

        // Remove the install dir after this process (which may run from it) exits.
        if (Directory.Exists(InstallDir))
        {
            // Wait for THIS process (which may be running from InstallDir) to exit, then delete.
            string cmd = "Wait-Process -Id " + Process.GetCurrentProcess().Id + " -ErrorAction SilentlyContinue; Start-Sleep -Seconds 1; " +
                         "Remove-Item -LiteralPath '" + InstallDir.Replace("'", "''") + "' -Recurse -Force -ErrorAction SilentlyContinue";
            ProcessStartInfo psi = new ProcessStartInfo("powershell.exe", "-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -Command \"" + cmd + "\"");
            psi.CreateNoWindow = true; psi.UseShellExecute = false;
            Process.Start(psi);
        }
        Log("Done. Restart so the vendor touchpad driver is loaded again.");
        Log("Windows test signing was left unchanged (bcdedit /set testsigning off to disable).");
        return result;
    }

    // --------------------------------------------------------------- helpers
    static void Log(string s)
    {
        Console.WriteLine(s);
        if (LogFile != null)
        {
            try { File.AppendAllText(LogFile, DateTime.Now.ToString("HH:mm:ss ") + s + Environment.NewLine); } catch { }
        }
    }

    static bool Ask(string q, bool defYes)
    {
        Console.Write(q + (defYes ? " [Y/n] " : " [y/N] "));
        string a = Console.ReadLine();
        if (string.IsNullOrWhiteSpace(a)) return defYes;
        return a.Trim().ToLowerInvariant().StartsWith("y");
    }

    static bool IsElevated()
    {
        System.Security.Principal.WindowsPrincipal pr = new System.Security.Principal.WindowsPrincipal(System.Security.Principal.WindowsIdentity.GetCurrent());
        return pr.IsInRole(System.Security.Principal.WindowsBuiltInRole.Administrator);
    }

    static int ToInt(object o) { try { return o == null ? 0 : Convert.ToInt32(o); } catch { return 0; } }
    static void SetDefault(RegistryKey k, string name, int v) { if (k.GetValue(name) == null) k.SetValue(name, v, RegistryValueKind.DWord); }

    static int Run(string file, string args, out string output)
    {
        ProcessStartInfo psi = new ProcessStartInfo(file, args);
        psi.UseShellExecute = false; psi.CreateNoWindow = true;
        psi.RedirectStandardOutput = true; psi.RedirectStandardError = true;
        StringBuilder sb = new StringBuilder();
        using (Process p = Process.Start(psi))
        {
            p.OutputDataReceived += delegate(object s, DataReceivedEventArgs e) { if (e.Data != null) lock (sb) sb.AppendLine(e.Data); };
            p.ErrorDataReceived += delegate(object s, DataReceivedEventArgs e) { if (e.Data != null) lock (sb) sb.AppendLine(e.Data); };
            p.BeginOutputReadLine(); p.BeginErrorReadLine();
            p.WaitForExit();
            output = sb.ToString();
            return p.ExitCode;
        }
    }

    static string DriverVersion()
    {
        byte[] b = ReadResource("pkg/Dll0508Filter.inf");
        if (b == null) return "0.0.0.0";
        Match m = Regex.Match(Encoding.ASCII.GetString(b), @"DriverVer\s*=\s*[^,]+,\s*(\d+\.\d+\.\d+\.\d+)");
        return m.Success ? m.Groups[1].Value : "0.0.0.0";
    }

    static byte[] ReadResource(string name)
    {
        using (Stream s = Assembly.GetExecutingAssembly().GetManifestResourceStream(name))
        {
            if (s == null) return null;
            using (MemoryStream ms = new MemoryStream()) { s.CopyTo(ms); return ms.ToArray(); }
        }
    }

    static void ExtractAll(string prefix, string dir)
    {
        if (Directory.Exists(dir)) Directory.Delete(dir, true);
        Directory.CreateDirectory(dir);
        foreach (string n in Assembly.GetExecutingAssembly().GetManifestResourceNames())
        {
            if (!n.StartsWith(prefix, StringComparison.Ordinal)) continue;
            File.WriteAllBytes(Path.Combine(dir, n.Substring(prefix.Length)), ReadResource(n));
        }
    }

    static bool TestSigningOn()
    {
        string o; Run("bcdedit.exe", "/enum {current}", out o);
        foreach (string line in o.Split('\n'))
            if (line.ToLowerInvariant().Contains("testsigning")) { Log("Boot config: " + line.Trim()); return line.ToLowerInvariant().Contains("yes"); }
        return false;
    }

    static bool CreateRestorePoint(string description)
    {
        const string srKey = @"SOFTWARE\Microsoft\Windows NT\CurrentVersion\SystemRestore";
        using (RegistryKey k = Registry.LocalMachine.CreateSubKey(srKey))
        {
            object old = k.GetValue("SystemRestorePointCreationFrequency");
            k.SetValue("SystemRestorePointCreationFrequency", 0, RegistryValueKind.DWord);
            try
            {
                ManagementClass mc = new ManagementClass(new ManagementPath(@"\\.\root\default:SystemRestore"));
                ManagementBaseObject inp = mc.GetMethodParameters("CreateRestorePoint");
                inp["Description"] = description;
                inp["RestorePointType"] = (uint)12;   // MODIFY_SETTINGS
                inp["EventType"] = (uint)100;         // BEGIN_SYSTEM_CHANGE
                ManagementBaseObject res = mc.InvokeMethod("CreateRestorePoint", inp, null);
                uint code = Convert.ToUInt32(res["ReturnValue"]);
                Log(code == 0 ? "System Restore point created: " + description : "Restore point failed, code " + code);
                return code == 0;
            }
            catch (Exception ex) { Log("Restore point error: " + ex.Message); return false; }
            finally
            {
                if (old != null) k.SetValue("SystemRestorePointCreationFrequency", old, RegistryValueKind.DWord);
                else k.DeleteValue("SystemRestorePointCreationFrequency", false);
            }
        }
    }

    static void AddCert(StoreName store, byte[] cer)
    {
        X509Store s = new X509Store(store, StoreLocation.LocalMachine);
        s.Open(OpenFlags.ReadWrite);
        try { s.Add(new X509Certificate2(cer)); Log("Certificate trusted in LocalMachine\\" + store); }
        finally { s.Close(); }
    }

    static void RemoveCert(StoreName store, byte[] cer)
    {
        X509Store s = new X509Store(store, StoreLocation.LocalMachine);
        s.Open(OpenFlags.ReadWrite);
        try { s.Remove(new X509Certificate2(cer)); Log("Certificate removed from LocalMachine\\" + store); }
        catch (Exception ex) { Log("cert removal (" + store + "): " + ex.Message); }
        finally { s.Close(); }
    }

    // ACPI\DLL0508 device instance ids.
    static List<string> FindDevices()
    {
        List<string> r = new List<string>();
        try
        {
            using (ManagementObjectSearcher q = new ManagementObjectSearcher("SELECT DeviceID FROM Win32_PnPEntity WHERE DeviceID LIKE 'ACPI\\\\DLL0508%'"))
                foreach (ManagementObject o in q.Get()) r.Add((string)o["DeviceID"]);
        }
        catch (Exception ex) { Log("device query failed: " + ex.Message); }
        return r;
    }

    static int DeviceProblem(string id)
    {
        using (ManagementObjectSearcher q = new ManagementObjectSearcher("SELECT ConfigManagerErrorCode FROM Win32_PnPEntity WHERE DeviceID = '" + id.Replace("\\", "\\\\").Replace("'", "''") + "'"))
            foreach (ManagementObject o in q.Get()) return Convert.ToInt32(o["ConfigManagerErrorCode"]);
        return -1;
    }

    static string DeviceStatusLine(string id)
    {
        return id + " problemCode=" + DeviceProblem(id) + " stack=" + DeviceStack(id);
    }

    static string DeviceStack(string id)
    {
        string o;
        Run("powershell.exe", "-NoProfile -ExecutionPolicy Bypass -Command \"(Get-PnpDeviceProperty -InstanceId '" + id.Replace("'", "''") + "' -KeyName DEVPKEY_Device_Stack -ErrorAction SilentlyContinue).Data -join ' '\"", out o);
        return o.Trim();
    }

    static List<string> OurDriverPackages()
    {
        List<string> r = new List<string>();
        string o;
        Run("powershell.exe", "-NoProfile -ExecutionPolicy Bypass -Command \"Get-WindowsDriver -Online | Where-Object { $_.OriginalFileName -like '*Dll0508Filter*' } | ForEach-Object { $_.Driver }\"", out o);
        foreach (string l in o.Split('\n'))
        {
            string t = l.Trim();
            if (Regex.IsMatch(t, @"^oem\d+\.inf$", RegexOptions.IgnoreCase)) r.Add(t);
        }
        return r;
    }

    static double UptimeSeconds()
    {
        using (ManagementObjectSearcher q = new ManagementObjectSearcher("SELECT LastBootUpTime FROM Win32_OperatingSystem"))
            foreach (ManagementObject o in q.Get())
                return (DateTime.Now - ManagementDateTimeConverter.ToDateTime((string)o["LastBootUpTime"])).TotalSeconds;
        return 0;
    }

    static void MakeShortcut(string path, string target, string arguments, string description)
    {
        try
        {
            Type t = Type.GetTypeFromProgID("WScript.Shell");
            object sh = Activator.CreateInstance(t);
            object lnk = t.InvokeMember("CreateShortcut", BindingFlags.InvokeMethod, null, sh, new object[] { path });
            Type lt = lnk.GetType();
            lt.InvokeMember("TargetPath", BindingFlags.SetProperty, null, lnk, new object[] { target });
            lt.InvokeMember("Arguments", BindingFlags.SetProperty, null, lnk, new object[] { arguments });
            lt.InvokeMember("WorkingDirectory", BindingFlags.SetProperty, null, lnk, new object[] { Path.GetDirectoryName(target) });
            lt.InvokeMember("Description", BindingFlags.SetProperty, null, lnk, new object[] { description });
            lt.InvokeMember("Save", BindingFlags.InvokeMethod, null, lnk, null);
        }
        catch (Exception ex) { Log("shortcut " + path + ": " + ex.Message); }
    }

    static void TryDeleteFile(string f) { try { if (File.Exists(f)) File.Delete(f); } catch { } }

    // Boot task: runs "Setup.exe /arm /auto /quiet" as SYSTEM, 3 minutes after
    // startup, also on battery (schtasks' command line defaults would block that).
    static void RestoreGates(object prevEnable, object prevProbe)
    {
        using (RegistryKey p = Registry.LocalMachine.OpenSubKey(ParamsKey, true))
        {
            if (p == null) return;
            if (prevEnable != null) p.SetValue("EnableTransform", prevEnable, RegistryValueKind.DWord);
            if (prevProbe != null) p.SetValue("ProbeOnConnect", prevProbe, RegistryValueKind.DWord);
        }
    }

    static string DeviceInfPath(string id)
    {
        string o;
        Run("powershell.exe", "-NoProfile -ExecutionPolicy Bypass -Command \"(Get-PnpDeviceProperty -InstanceId '" + id.Replace("'", "''") + "' -KeyName DEVPKEY_Device_DriverInfPath -ErrorAction SilentlyContinue).Data\"", out o);
        return o.Trim();
    }

    static string DeviceDriverVersion(string id)
    {
        string o;
        Run("powershell.exe", "-NoProfile -ExecutionPolicy Bypass -Command \"(Get-PnpDeviceProperty -InstanceId '" + id.Replace("'", "''") + "' -KeyName DEVPKEY_Device_DriverVersion -ErrorAction SilentlyContinue).Data\"", out o);
        return o.Trim();
    }

    static bool CreateArmTask(string setupExe)
    {
        string xml =
            "<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n" +
            "<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\r\n" +
            "  <RegistrationInfo><Description>Activates the Dell0508 touchpad filter after boot or resume (see docs/LEDGER.md).</Description></RegistrationInfo>\r\n" +
            "  <Triggers><BootTrigger><Enabled>true</Enabled><Delay>PT3M</Delay></BootTrigger>" +
            "<EventTrigger><Enabled>true</Enabled>" +
            "<Subscription>&lt;QueryList&gt;&lt;Query Id=\"0\" Path=\"System\"&gt;" +
            "&lt;Select Path=\"System\"&gt;*[System[Provider[@Name='Microsoft-Windows-Power-Troubleshooter'] and EventID=1]]&lt;/Select&gt;" +
            "&lt;/Query&gt;&lt;/QueryList&gt;</Subscription><Delay>PT30S</Delay></EventTrigger></Triggers>\r\n" +
            "  <Principals><Principal id=\"Author\"><UserId>S-1-5-18</UserId><RunLevel>HighestAvailable</RunLevel></Principal></Principals>\r\n" +
            "  <Settings><MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy><DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>" +
            "<StopIfGoingOnBatteries>false</StopIfGoingOnBatteries><AllowHardTerminate>true</AllowHardTerminate><StartWhenAvailable>false</StartWhenAvailable>" +
            "<ExecutionTimeLimit>PT15M</ExecutionTimeLimit><Enabled>true</Enabled></Settings>\r\n" +
            "  <Actions Context=\"Author\"><Exec><Command>" + System.Security.SecurityElement.Escape(setupExe) + "</Command><Arguments>/arm /auto /quiet</Arguments></Exec></Actions>\r\n" +
            "</Task>\r\n";
        string xmlPath = Path.Combine(DataDir, "arm-task.xml");
        File.WriteAllText(xmlPath, xml, Encoding.Unicode);
        string o; int r = Run("schtasks.exe", "/Create /F /TN \"" + TaskName + "\" /XML \"" + xmlPath + "\"", out o);
        Log("Boot/resume task '" + TaskName + "' -> " + r + " " + o.Trim());
        return r == 0;
    }

    // True when the task is gone afterwards (it was absent, or deleted).
    static bool DeleteArmTask()
    {
        string o;
        // List all tasks: a failed query is an error, a successful one without our name means absent.
        if (Run("schtasks.exe", "/Query /FO CSV /NH", out o) != 0) { Log("Could not query scheduled tasks: " + o.Trim()); return false; }
        if (o.IndexOf("\\" + TaskName + "\"", StringComparison.OrdinalIgnoreCase) < 0) { Log("Boot task not present."); return true; }
        int r = Run("schtasks.exe", "/Delete /F /TN \"" + TaskName + "\"", out o);
        Log("Boot task delete -> " + r + " " + o.Trim());
        return r == 0;
    }

    // ---- control-device IOCTL ----
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern IntPtr CreateFile(string name, uint access, uint share, IntPtr sec, uint creation, uint flags, IntPtr template);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool DeviceIoControl(IntPtr dev, uint code, IntPtr inBuf, uint inSize, IntPtr outBuf, uint outSize, out uint returned, IntPtr overlapped);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool CloseHandle(IntPtr h);

    static bool Fire(string path, uint code, out int gle)
    {
        IntPtr h = CreateFile(path, 0x40000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero); // GENERIC_WRITE, share RW, OPEN_EXISTING
        if (h == new IntPtr(-1)) { gle = Marshal.GetLastWin32Error(); return false; }
        try
        {
            uint ret;
            bool ok = DeviceIoControl(h, code, IntPtr.Zero, 0, IntPtr.Zero, 0, out ret, IntPtr.Zero);
            gle = Marshal.GetLastWin32Error();
            return ok;
        }
        finally { CloseHandle(h); }
    }
}
