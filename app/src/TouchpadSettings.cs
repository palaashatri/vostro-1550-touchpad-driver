/*
 * TouchpadSettings.cs - settings application for the open-source
 * Dell0508Filter touchpad driver (Dell Vostro 1550, ACPI\DLL0508).
 *
 * Panel layout mirrors the vendor Dell Touchpad settings utility
 * (Device Select / Button Settings / Single-Finger / Two-Finger /
 * Multi-Finger Gestures / Touchpad Settings / External Mouse).
 * No vendor artwork or logos are used.
 *
 * Persistence: HKLM\SOFTWARE\Dell0508Filter\Settings (our driver reads
 * this key; values take effect when the driver (re)starts with the
 * Phase 2 transform build). Double-click speed and button swap are
 * applied immediately to the per-user Windows mouse settings
 * (HKCU\Control Panel\Mouse). Device enable/disable also attempts
 * pnputil /enable-device|disable-device when elevated.
 *
 * Build: see app/build-settings.cmd (VS2022 Roslyn csc, .NET Framework
 * 4.8 WinForms). C# 7.3 compatible.
 */
using System;
using System.Diagnostics;
using System.Drawing;
using System.Runtime.InteropServices;
using System.Windows.Forms;
using Microsoft.Win32;

namespace Dell0508FilterSettings
{
    internal static class SettingsStore
    {
        internal const string MachineKeyPath = @"SOFTWARE\Dell0508Filter\Settings";
        internal const string ProbeKeyPath =
            @"SYSTEM\CurrentControlSet\Services\Dll0508Filter\Parameters";
        internal const string DriverParamsPath =
            @"SYSTEM\CurrentControlSet\Services\Dll0508Filter\Parameters";

        internal static bool AppSettingsExist()
        {
            using (RegistryKey k = Registry.LocalMachine.OpenSubKey(MachineKeyPath))
            {
                return k != null;
            }
        }

        internal static int GetInt(string name, int fallback)
        {
            using (RegistryKey k = Registry.LocalMachine.OpenSubKey(MachineKeyPath))
            {
                if (k == null) return fallback;
                object v = k.GetValue(name);
                if (v is int) return (int)v;
                return fallback;
            }
        }

        internal static string GetString(string name, string fallback)
        {
            using (RegistryKey k = Registry.LocalMachine.OpenSubKey(MachineKeyPath))
            {
                if (k == null) return fallback;
                object v = k.GetValue(name);
                if (v is string) return (string)v;
                return fallback;
            }
        }

        internal static void SetInt(string name, int value)
        {
            using (RegistryKey k = Registry.LocalMachine.CreateSubKey(MachineKeyPath))
            {
                k.SetValue(name, value, RegistryValueKind.DWord);
            }
        }

        internal static void SetString(string name, string value)
        {
            using (RegistryKey k = Registry.LocalMachine.CreateSubKey(MachineKeyPath))
            {
                k.SetValue(name, value, RegistryValueKind.String);
            }
        }

        // Applies Windows-native mouse settings that need no driver.
        internal static void ApplyWindowsMouseSettings(int doubleClickMs, bool swapButtons)
        {
            using (RegistryKey k = Registry.CurrentUser.OpenSubKey(
                       @"Control Panel\Mouse", true))
            {
                if (k == null) return;
                if (doubleClickMs > 0)
                {
                    k.SetValue("DoubleClickSpeed", doubleClickMs.ToString(),
                               RegistryValueKind.String);
                }
                k.SetValue("SwapMouseButtons", swapButtons ? "1" : "0",
                           RegistryValueKind.String);
            }
        }

        // Probe results written by the Phase 2a driver build, if present.
        internal static string GetProbeInfo()
        {
            using (RegistryKey k = Registry.LocalMachine.OpenSubKey(ProbeKeyPath))
            {
                if (k == null) return "(no probe data - run tools\\probe-run.ps1 first)";
                string e6 = k.GetValue("Dll0508ProbeE6") as string;
                string e7 = k.GetValue("Dll0508ProbeE7") as string;
                string ec = k.GetValue("Dll0508ProbeEC") as string;
                string cls = k.GetValue("Dll0508ProbeClass") as string;
                string valid = k.GetValue("Dll0508ProbeE6Valid") as string;
                if (e6 == null && e7 == null && ec == null)
                {
                    string stage = k.GetValue("Dll0508ProbeStage") as string;
                    string status = k.GetValue("Dll0508ProbeStatus") as string;
                    return (stage == null)
                        ? "(probe has not run yet)"
                        : "(probe incomplete: stage=" + stage + " status=" + (status ?? "?") + ")";
                }
                return "E6=" + (e6 ?? "?") + " (valid=" + (valid ?? "?") + ")\r\n" +
                       "E7=" + (e7 ?? "?") + "\r\n" +
                       "EC=" + (ec ?? "?") + "\r\n" +
                       "Class=" + (cls ?? "?");
            }
        }

        internal static bool TrySetDeviceEnabled(bool enabled)
        {
            try
            {
                ProcessStartInfo psi = new ProcessStartInfo();
                psi.FileName = "pnputil.exe";
                psi.Arguments = (enabled ? "/enable-device " : "/disable-device ") +
                                "\"ACPI\\DLL0508\\4&2FABCE83&0\"";
                psi.WindowStyle = ProcessWindowStyle.Hidden;
                psi.UseShellExecute = false;
                using (Process p = Process.Start(psi))
                {
                    p.WaitForExit(15000);
                    return p.ExitCode == 0;
                }
            }
            catch
            {
                return false;
            }
        }
    }

    // Bridges the settings UI to the live Dll0508Filter tunables
    // (service Parameters key + reload IOCTL on \\.\Dll0508Bringup).
    internal static class DriverTuning
    {
        internal const uint ReloadSettingsIoctl = 0x222004u; // CTL_CODE(0x22, 0x801, 0, 0)

        [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
        private static extern IntPtr CreateFile(string name, uint access, uint share,
            IntPtr security, uint creation, uint flags, IntPtr template);
        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool DeviceIoControl(IntPtr device, uint code,
            IntPtr inBuffer, uint inSize, IntPtr outBuffer, uint outSize,
            out uint returned, IntPtr overlapped);
        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool CloseHandle(IntPtr handle);

        internal static int Clamp(int value, int min, int max)
        {
            if (value < min) return min;
            if (value > max) return max;
            return value;
        }

        // Touchpad Speed slider (0..100) -> PointerSpeed percent (5..50).
        // Default slider 50 -> 25% (= old PointerScale 4).
        internal static int PointerSpeedFromSlider(int slider)
        {
            return Clamp(slider / 2, 5, 50);
        }
        internal static int SliderFromPointerSpeed(int speedPercent)
        {
            return Clamp(speedPercent * 2, 0, 100);
        }

        // Scrolling Speed slider (0..100) -> raw counts per wheel notch.
        // Default slider 50 -> ScrollStep 80; slider 100 -> ~15 (fast);
        // slider 0 -> ~421 (slow). Geometric so equal steps feel equal.
        internal static int ScrollStepFromSlider(int slider)
        {
            double step = 80.0 * Math.Pow(0.19, (slider - 50) / 50.0);
            return Clamp((int)Math.Round(step), 5, 500);
        }
        internal static int SliderFromScrollStep(int step)
        {
            step = Clamp(step, 5, 500);
            double slider = 50.0 + 50.0 * Math.Log(step / 80.0) / Math.Log(0.19);
            return Clamp((int)Math.Round(slider), 0, 100);
        }

        // Tapping Speed slider (0..100) -> TapTimeMs (350..150).
        // Default slider 50 -> 250 ms.
        internal static int TapTimeMsFromSlider(int slider)
        {
            return Clamp(350 - 2 * slider, 150, 350);
        }
        internal static int SliderFromTapTimeMs(int ms)
        {
            return Clamp((350 - ms) / 2, 0, 100);
        }

        // Tap Movement Tolerance slider (0..100) -> TapMoveMax raw counts
        // (10..90). Default slider 25 -> 30 raw counts (~1.1 mm).
        internal static int TapMoveMaxFromSlider(int slider)
        {
            return Clamp(10 + (int)Math.Round(slider * 0.8), 10, 90);
        }
        internal static int SliderFromTapMoveMax(int raw)
        {
            return Clamp((int)Math.Round((raw - 10) / 0.8), 0, 100);
        }

        internal static int ScrollFlagsFromData(TouchpadSettingsData data)
        {
            int flags = 0;
            if (data.ReverseScrollingVertical) flags |= 1;
            if (data.ReverseScrollingHorizontal) flags |= 2;
            return flags;
        }

        private static bool TryReloadLive()
        {
            // GENERIC_WRITE, share read|write, OPEN_EXISTING.
            IntPtr h = CreateFile(@"\\.\Dll0508Bringup", 0x40000000u, 3u,
                IntPtr.Zero, 3u, 0u, IntPtr.Zero);
            if (h == new IntPtr(-1)) return false;
            try
            {
                uint returned;
                return DeviceIoControl(h, ReloadSettingsIoctl, IntPtr.Zero, 0,
                    IntPtr.Zero, 0, out returned, IntPtr.Zero);
            }
            finally
            {
                CloseHandle(h);
            }
        }

        // Writes the mapped tunables into the driver's service Parameters
        // key and asks the driver to apply them live. Returns a message for
        // the UI; live is true only when the reload IOCTL succeeded.
        internal static string Apply(TouchpadSettingsData d, out bool live)
        {
            live = false;
            try
            {
                using (RegistryKey k = Registry.LocalMachine.OpenSubKey(
                           SettingsStore.DriverParamsPath, true))
                {
                    if (k == null)
                    {
                        return "Driver Parameters key not found (Dll0508Filter not installed?) - settings saved in the app key only.";
                    }
                    k.SetValue("PointerSpeed", PointerSpeedFromSlider(d.TouchpadSpeed),
                               RegistryValueKind.DWord);
                    k.SetValue("PointerAccel", Clamp(d.PointerAcceleration, 0, 100),
                               RegistryValueKind.DWord);
                    k.SetValue("ScrollStep", ScrollStepFromSlider(d.TwoFingerScrollSpeed),
                               RegistryValueKind.DWord);
                    k.SetValue("ScrollFlags", ScrollFlagsFromData(d),
                               RegistryValueKind.DWord);
                    k.SetValue("TapEnabled", d.TapToClick ? 1 : 0,
                               RegistryValueKind.DWord);
                    k.SetValue("TapMoveMax", TapMoveMaxFromSlider(d.TapMoveTolerance),
                               RegistryValueKind.DWord);
                    k.SetValue("TapTimeMs", TapTimeMsFromSlider(d.TappingSpeed),
                               RegistryValueKind.DWord);
                }
                live = TryReloadLive();
                return live
                    ? "Driver tuning applied live."
                    : "Driver tuning saved; live reload unavailable, it will apply at the next bring-up.";
            }
            catch (UnauthorizedAccessException)
            {
                return "Driver tuning NOT applied: run Touchpad Settings as Administrator (app settings were saved).";
            }
            catch (Exception ex)
            {
                return "Driver tuning NOT applied: " + ex.Message;
            }
        }
    }

    internal sealed class TouchpadSettingsData
    {
        // Device Select
        internal bool TouchpadEnabled = true;
        internal bool TouchpadButtonsEnabled = true;
        internal bool DisableWhenUsbMouse = false;
        // Button Settings
        internal string LeftButtonAction = "Click";
        internal string BothButtonsAction = "Middle Button Click";
        internal string RightButtonAction = "Shortcut Menu";
        internal int DoubleClickSpeed = 500; // ms
        internal bool SwapExternalMouseButtons = false;
        // Single-Finger
        internal bool SingleFingerEnabled = false;
        internal bool CircularScrolling = false;
        internal bool SingleFingerZoom = false;
        internal string ScrollZoneWidth = "Normal"; // Narrow|Normal|Wide
        internal int ScrollingSpeed = 40;
        // Two-Finger
        internal bool TwoFingerScrolling = true;
        internal int TwoFingerScrollSpeed = 50;
        internal bool ReverseScrollingVertical = false;
        internal bool ReverseScrollingHorizontal = false;
        internal bool PinchZoom = true;
        internal int ZoomRate = 50;
        internal bool Rotation = false;
        // Multi-Finger
        internal bool FlickEnabled = false;
        internal bool MyFavoritesEnabled = false;
        internal string HomeAction = "Minimize All Windows";
        // Touchpad Settings
        internal int TouchpadSpeed = 50;
        internal int PointerAcceleration = 40;
        internal int TouchSensitivity = 50;
        internal bool TapToClick = true;
        internal bool DragLock = true;
        internal int TappingSpeed = 50;
        internal int TapMoveTolerance = 25;
        internal bool TouchCheckEnabled = true;
        internal int TouchCheckMin = 50;
        internal int TouchCheckMax = 50;
        // Shell
        internal bool ShowTaskbarIcon = true;

        internal void Load()
        {
            TouchpadEnabled = SettingsStore.GetInt("TouchpadEnabled", 1) != 0;
            TouchpadButtonsEnabled = SettingsStore.GetInt("TouchpadButtonsEnabled", 1) != 0;
            DisableWhenUsbMouse = SettingsStore.GetInt("DisableWhenUsbMouse", 0) != 0;
            LeftButtonAction = SettingsStore.GetString("LeftButtonAction", LeftButtonAction);
            BothButtonsAction = SettingsStore.GetString("BothButtonsAction", BothButtonsAction);
            RightButtonAction = SettingsStore.GetString("RightButtonAction", RightButtonAction);
            DoubleClickSpeed = SettingsStore.GetInt("DoubleClickSpeed", DoubleClickSpeed);
            SwapExternalMouseButtons = SettingsStore.GetInt("SwapExternalMouseButtons", 0) != 0;
            SingleFingerEnabled = SettingsStore.GetInt("SingleFingerEnabled", 0) != 0;
            CircularScrolling = SettingsStore.GetInt("CircularScrolling", 0) != 0;
            SingleFingerZoom = SettingsStore.GetInt("SingleFingerZoom", 0) != 0;
            ScrollZoneWidth = SettingsStore.GetString("ScrollZoneWidth", ScrollZoneWidth);
            ScrollingSpeed = SettingsStore.GetInt("ScrollingSpeed", ScrollingSpeed);
            TwoFingerScrolling = SettingsStore.GetInt("TwoFingerScrolling", 1) != 0;
            TwoFingerScrollSpeed = SettingsStore.GetInt("TwoFingerScrollSpeed", TwoFingerScrollSpeed);
            ReverseScrollingVertical = SettingsStore.GetInt("ReverseScrollingVertical", 0) != 0;
            ReverseScrollingHorizontal = SettingsStore.GetInt("ReverseScrollingHorizontal", 0) != 0;
            PinchZoom = SettingsStore.GetInt("PinchZoom", 1) != 0;
            ZoomRate = SettingsStore.GetInt("ZoomRate", ZoomRate);
            Rotation = SettingsStore.GetInt("Rotation", 0) != 0;
            FlickEnabled = SettingsStore.GetInt("FlickEnabled", 0) != 0;
            MyFavoritesEnabled = SettingsStore.GetInt("MyFavoritesEnabled", 0) != 0;
            HomeAction = SettingsStore.GetString("HomeAction", HomeAction);
            TouchpadSpeed = SettingsStore.GetInt("TouchpadSpeed", TouchpadSpeed);
            PointerAcceleration = SettingsStore.GetInt("PointerAcceleration", PointerAcceleration);
            TouchSensitivity = SettingsStore.GetInt("TouchSensitivity", TouchSensitivity);
            TapToClick = SettingsStore.GetInt("TapToClick", 1) != 0;
            DragLock = SettingsStore.GetInt("DragLock", 1) != 0;
            TappingSpeed = SettingsStore.GetInt("TappingSpeed", TappingSpeed);
            TapMoveTolerance = SettingsStore.GetInt("TapMoveTolerance", TapMoveTolerance);
            TouchCheckEnabled = SettingsStore.GetInt("TouchCheckEnabled", 1) != 0;
            TouchCheckMin = SettingsStore.GetInt("TouchCheckMin", TouchCheckMin);
            TouchCheckMax = SettingsStore.GetInt("TouchCheckMax", TouchCheckMax);
            ShowTaskbarIcon = SettingsStore.GetInt("ShowTaskbarIcon", 1) != 0;
            // The live driver Parameters key is authoritative for the
            // tunables it owns, so the sliders always show what the
            // touchpad is actually doing right now.
            LoadFromDriver();
        }

        // Reflect the driver's current live tunables so the sliders show
        // what the touchpad is actually doing.
        private void LoadFromDriver()
        {
            try
            {
                using (RegistryKey k = Registry.LocalMachine.OpenSubKey(
                           SettingsStore.DriverParamsPath))
                {
                    if (k == null) return;
                    object v = k.GetValue("PointerSpeed");
                    if (v is int) TouchpadSpeed = DriverTuning.SliderFromPointerSpeed((int)v);
                    v = k.GetValue("PointerAccel");
                    if (v is int) PointerAcceleration = DriverTuning.Clamp((int)v, 0, 100);
                    v = k.GetValue("ScrollStep");
                    if (v is int) TwoFingerScrollSpeed = DriverTuning.SliderFromScrollStep((int)v);
                    v = k.GetValue("ScrollFlags");
                    if (v is int)
                    {
                        ReverseScrollingVertical = (((int)v) & 1) != 0;
                        ReverseScrollingHorizontal = (((int)v) & 2) != 0;
                    }
                    v = k.GetValue("TapEnabled");
                    if (v is int) TapToClick = ((int)v) != 0;
                    v = k.GetValue("TapMoveMax");
                    if (v is int) TapMoveTolerance = DriverTuning.SliderFromTapMoveMax((int)v);
                    v = k.GetValue("TapTimeMs");
                    if (v is int) TappingSpeed = DriverTuning.SliderFromTapTimeMs((int)v);
                }
            }
            catch (Exception)
            {
                // Values stay at defaults if the driver key cannot be read.
            }
        }

        internal void Save()
        {
            SettingsStore.SetInt("TouchpadEnabled", TouchpadEnabled ? 1 : 0);
            SettingsStore.SetInt("TouchpadButtonsEnabled", TouchpadButtonsEnabled ? 1 : 0);
            SettingsStore.SetInt("DisableWhenUsbMouse", DisableWhenUsbMouse ? 1 : 0);
            SettingsStore.SetString("LeftButtonAction", LeftButtonAction);
            SettingsStore.SetString("BothButtonsAction", BothButtonsAction);
            SettingsStore.SetString("RightButtonAction", RightButtonAction);
            SettingsStore.SetInt("DoubleClickSpeed", DoubleClickSpeed);
            SettingsStore.SetInt("SwapExternalMouseButtons", SwapExternalMouseButtons ? 1 : 0);
            SettingsStore.SetInt("SingleFingerEnabled", SingleFingerEnabled ? 1 : 0);
            SettingsStore.SetInt("CircularScrolling", CircularScrolling ? 1 : 0);
            SettingsStore.SetInt("SingleFingerZoom", SingleFingerZoom ? 1 : 0);
            SettingsStore.SetString("ScrollZoneWidth", ScrollZoneWidth);
            SettingsStore.SetInt("ScrollingSpeed", ScrollingSpeed);
            SettingsStore.SetInt("TwoFingerScrolling", TwoFingerScrolling ? 1 : 0);
            SettingsStore.SetInt("TwoFingerScrollSpeed", TwoFingerScrollSpeed);
            SettingsStore.SetInt("ReverseScrollingVertical", ReverseScrollingVertical ? 1 : 0);
            SettingsStore.SetInt("ReverseScrollingHorizontal", ReverseScrollingHorizontal ? 1 : 0);
            SettingsStore.SetInt("PinchZoom", PinchZoom ? 1 : 0);
            SettingsStore.SetInt("ZoomRate", ZoomRate);
            SettingsStore.SetInt("Rotation", Rotation ? 1 : 0);
            SettingsStore.SetInt("FlickEnabled", FlickEnabled ? 1 : 0);
            SettingsStore.SetInt("MyFavoritesEnabled", MyFavoritesEnabled ? 1 : 0);
            SettingsStore.SetString("HomeAction", HomeAction);
            SettingsStore.SetInt("TouchpadSpeed", TouchpadSpeed);
            SettingsStore.SetInt("PointerAcceleration", PointerAcceleration);
            SettingsStore.SetInt("TouchSensitivity", TouchSensitivity);
            SettingsStore.SetInt("TapToClick", TapToClick ? 1 : 0);
            SettingsStore.SetInt("DragLock", DragLock ? 1 : 0);
            SettingsStore.SetInt("TappingSpeed", TappingSpeed);
            SettingsStore.SetInt("TapMoveTolerance", TapMoveTolerance);
            SettingsStore.SetInt("TouchCheckEnabled", TouchCheckEnabled ? 1 : 0);
            SettingsStore.SetInt("TouchCheckMin", TouchCheckMin);
            SettingsStore.SetInt("TouchCheckMax", TouchCheckMax);
            SettingsStore.SetInt("ShowTaskbarIcon", ShowTaskbarIcon ? 1 : 0);

            SettingsStore.ApplyWindowsMouseSettings(DoubleClickSpeed,
                                                    SwapExternalMouseButtons);
        }

        internal TouchpadSettingsData Clone()
        {
            TouchpadSettingsData c = new TouchpadSettingsData();
            c.TouchpadEnabled = TouchpadEnabled;
            c.TouchpadButtonsEnabled = TouchpadButtonsEnabled;
            c.DisableWhenUsbMouse = DisableWhenUsbMouse;
            c.LeftButtonAction = LeftButtonAction;
            c.BothButtonsAction = BothButtonsAction;
            c.RightButtonAction = RightButtonAction;
            c.DoubleClickSpeed = DoubleClickSpeed;
            c.SwapExternalMouseButtons = SwapExternalMouseButtons;
            c.SingleFingerEnabled = SingleFingerEnabled;
            c.CircularScrolling = CircularScrolling;
            c.SingleFingerZoom = SingleFingerZoom;
            c.ScrollZoneWidth = ScrollZoneWidth;
            c.ScrollingSpeed = ScrollingSpeed;
            c.TwoFingerScrolling = TwoFingerScrolling;
            c.TwoFingerScrollSpeed = TwoFingerScrollSpeed;
            c.ReverseScrollingVertical = ReverseScrollingVertical;
            c.ReverseScrollingHorizontal = ReverseScrollingHorizontal;
            c.PinchZoom = PinchZoom;
            c.ZoomRate = ZoomRate;
            c.Rotation = Rotation;
            c.FlickEnabled = FlickEnabled;
            c.MyFavoritesEnabled = MyFavoritesEnabled;
            c.HomeAction = HomeAction;
            c.TouchpadSpeed = TouchpadSpeed;
            c.PointerAcceleration = PointerAcceleration;
            c.TouchSensitivity = TouchSensitivity;
            c.TapToClick = TapToClick;
            c.DragLock = DragLock;
            c.TappingSpeed = TappingSpeed;
            c.TapMoveTolerance = TapMoveTolerance;
            c.TouchCheckEnabled = TouchCheckEnabled;
            c.TouchCheckMin = TouchCheckMin;
            c.TouchCheckMax = TouchCheckMax;
            c.ShowTaskbarIcon = ShowTaskbarIcon;
            return c;
        }
    }

    internal abstract class SettingsFormBase : Form
    {
        protected TouchpadSettingsData Data;
        protected TouchpadSettingsData Working;

        protected SettingsFormBase(string title, TouchpadSettingsData data)
        {
            Data = data;
            Working = data.Clone();
            Text = title;
            FormBorderStyle = FormBorderStyle.FixedDialog;
            MaximizeBox = false;
            MinimizeBox = false;
            StartPosition = FormStartPosition.CenterScreen;
            ClientSize = new Size(720, 520);
            Font = new Font("Segoe UI", 9f);

            Label header = new Label();
            header.Text = title;
            header.Font = new Font("Segoe UI", 14f, FontStyle.Bold);
            header.ForeColor = Color.FromArgb(30, 80, 140);
            header.Dock = DockStyle.Top;
            header.Height = 34;
            header.TextAlign = ContentAlignment.MiddleLeft;
            header.Padding = new Padding(12, 0, 0, 0);
            Controls.Add(header);

            Panel buttons = new Panel();
            buttons.Dock = DockStyle.Bottom;
            buttons.Height = 44;

            Button btnDefault = MakeButton("Default", 12);
            btnDefault.Click += delegate { OnDefaults(); };
            Button btnOk = MakeButton("OK", 300);
            btnOk.Click += delegate { ApplyAndClose(true, false); };
            Button btnCancel = MakeButton("Cancel", 400);
            btnCancel.Click += delegate { Close(); }; // discard: no collect, no save
            Button btnApply = MakeButton("Apply", 500);
            btnApply.Click += delegate { ApplyAndClose(false, true); };
            buttons.Controls.Add(btnDefault);
            buttons.Controls.Add(btnOk);
            buttons.Controls.Add(btnCancel);
            buttons.Controls.Add(btnApply);
            Controls.Add(buttons);
        }

        private Button MakeButton(string text, int x)
        {
            Button b = new Button();
            b.Text = text;
            b.AutoSize = false;
            b.Size = new Size(90, 28);
            b.Location = new Point(x, 8);
            return b;
        }

        protected abstract void OnDefaults();
        protected abstract void CollectFromControls();

        private void ApplyAndClose(bool close, bool stayOpen)
        {
            CollectFromControls();
            try
            {
                Working.Save();
                bool liveApplied;
                string driverMsg = DriverTuning.Apply(Working, out liveApplied);
                Data = Working.Clone();
                if (stayOpen)
                {
                    MessageBox.Show(this,
                        "Settings saved.\r\n\r\n" + driverMsg + "\r\n" +
                        "Double-click speed is applied to this session now; the external-mouse " +
                        "button swap is stored but not applied by Windows.",
                        "Touchpad Settings", MessageBoxButtons.OK,
                        liveApplied ? MessageBoxIcon.Information
                                     : MessageBoxIcon.Warning);
                }
                else if (close)
                {
                    if (!liveApplied)
                    {
                        MessageBox.Show(this,
                            "Settings saved, but the live driver update did not apply:\r\n\r\n" +
                            driverMsg,
                            "Touchpad Settings", MessageBoxButtons.OK,
                            MessageBoxIcon.Warning);
                    }
                    Close();
                }
            }
            catch (Exception ex)
            {
                MessageBox.Show(this,
                    "Failed to save settings (run as Administrator to write " +
                    "HKLM settings):\r\n" + ex.Message,
                    "Touchpad Settings", MessageBoxButtons.OK,
                    MessageBoxIcon.Error);
            }
        }
    }

    internal sealed class DeviceSelectForm : SettingsFormBase
    {
        private RadioButton rbTouchEnable, rbTouchDisable;
        private RadioButton rbBtnEnable, rbBtnDisable;
        private CheckBox chkUsb;

        internal DeviceSelectForm(TouchpadSettingsData data) : base("Dell Touchpad - Device Select", data)
        {
            TabControl tabs = new TabControl();
            tabs.Dock = DockStyle.Fill;
            TabPage pageDevice = new TabPage("Device Select");
            TabPage pageButtons = new TabPage("Buttons");
            tabs.TabPages.Add(pageDevice);
            tabs.TabPages.Add(pageButtons);
            Controls.Add(tabs);

            rbTouchEnable = new RadioButton(); rbTouchEnable.Text = "Enable";
            rbTouchDisable = new RadioButton(); rbTouchDisable.Text = "Disable";
            rbTouchEnable.Location = new Point(320, 120);
            rbTouchDisable.Location = new Point(320, 145);
            Label lblTouch = new Label();
            lblTouch.Text = "Touchpad"; lblTouch.Location = new Point(320, 95);
            lblTouch.Font = new Font(Font, FontStyle.Bold);

            rbBtnEnable = new RadioButton(); rbBtnEnable.Text = "Enable";
            rbBtnDisable = new RadioButton(); rbBtnDisable.Text = "Disable";
            rbBtnEnable.Location = new Point(540, 120);
            rbBtnDisable.Location = new Point(540, 145);
            Label lblBtn = new Label();
            lblBtn.Text = "Touchpad Buttons"; lblBtn.Location = new Point(540, 95);
            lblBtn.Font = new Font(Font, FontStyle.Bold);

            Panel devicePic = new Panel();
            devicePic.Location = new Point(30, 60);
            devicePic.Size = new Size(260, 220);
            devicePic.BackColor = Color.DimGray;
            Label picText = new Label();
            picText.Text = "[ touchpad ]"; picText.ForeColor = Color.White;
            picText.Location = new Point(70, 90);
            devicePic.Controls.Add(picText);

            chkUsb = new CheckBox();
            chkUsb.Text = "Disable Touchpad / Pointing Stick when external USB mouse is present";
            chkUsb.AutoSize = true;
            chkUsb.Location = new Point(30, 300);

            pageDevice.Controls.Add(devicePic);
            pageDevice.Controls.Add(lblTouch);
            pageDevice.Controls.Add(rbTouchEnable);
            pageDevice.Controls.Add(rbTouchDisable);
            pageDevice.Controls.Add(lblBtn);
            pageDevice.Controls.Add(rbBtnEnable);
            pageDevice.Controls.Add(rbBtnDisable);
            pageDevice.Controls.Add(chkUsb);

            ButtonSettingsPanel.Build(pageButtons, Working, this);

            rbTouchEnable.Checked = Working.TouchpadEnabled;
            rbTouchDisable.Checked = !Working.TouchpadEnabled;
            rbBtnEnable.Checked = Working.TouchpadButtonsEnabled;
            rbBtnDisable.Checked = !Working.TouchpadButtonsEnabled;
            chkUsb.Checked = Working.DisableWhenUsbMouse;
        }

        protected override void OnDefaults()
        {
            Working.TouchpadEnabled = true;
            Working.TouchpadButtonsEnabled = true;
            Working.DisableWhenUsbMouse = false;
            rbTouchEnable.Checked = true;
            rbBtnEnable.Checked = true;
            chkUsb.Checked = false;
            ButtonSettingsPanel.SetDefaults();
        }

        protected override void CollectFromControls()
        {
            bool wasEnabled = Working.TouchpadEnabled;
            Working.TouchpadEnabled = rbTouchEnable.Checked;
            Working.TouchpadButtonsEnabled = rbBtnEnable.Checked;
            Working.DisableWhenUsbMouse = chkUsb.Checked;
            ButtonSettingsPanel.Collect();
            if (Working.TouchpadEnabled != wasEnabled)
            {
                bool ok = SettingsStore.TrySetDeviceEnabled(Working.TouchpadEnabled);
                if (!ok)
                {
                    MessageBox.Show(this,
                        "Saved, but the device enable/disable via pnputil " +
                        "failed (it needs an elevated run). The setting is " +
                        "stored only; the driver does not read it yet.",
                        "Touchpad Settings", MessageBoxButtons.OK,
                        MessageBoxIcon.Warning);
                }
            }
        }
    }

    internal static class ButtonSettingsPanel
    {
        private static ComboBox cbLeft, cbBoth, cbRight;
        private static TrackBar trDoubleClick;
        private static CheckBox chkSwap;
        private static TouchpadSettingsData data;

        private static readonly string[] Actions =
        {
            "Click", "Middle Button Click", "Shortcut Menu", "Double Click",
            "Drag", "Disabled"
        };

        internal static void Build(Control parent, TouchpadSettingsData working, Form owner)
        {
            data = working;
            int y = 30;
            AddRow(parent, "Left Button", ref cbLeft, 90, ref y);
            AddRow(parent, "Both Buttons", ref cbBoth, 130, ref y);
            AddRow(parent, "Right Button", ref cbRight, 170, ref y);

            Label lblDc = new Label();
            lblDc.Text = "Double Click Speed"; lblDc.Location = new Point(20, 230);
            lblDc.Font = new Font(parent.Font, FontStyle.Bold);
            parent.Controls.Add(lblDc);

            trDoubleClick = new TrackBar();
            trDoubleClick.Minimum = 100; trDoubleClick.Maximum = 1000;
            trDoubleClick.TickFrequency = 50;
            trDoubleClick.Location = new Point(180, 255);
            trDoubleClick.Width = 300;
            parent.Controls.Add(trDoubleClick);
            Label lblSlow = new Label(); lblSlow.Text = "Fast"; lblSlow.Location = new Point(140, 260);
            Label lblFast = new Label(); lblFast.Text = "Slow"; lblFast.Location = new Point(490, 260);
            parent.Controls.Add(lblSlow); parent.Controls.Add(lblFast);

            chkSwap = new CheckBox();
            chkSwap.Text = "Swap left and right buttons on external USB mouse";
            chkSwap.AutoSize = true;
            chkSwap.Location = new Point(20, 310);
            parent.Controls.Add(chkSwap);

            LoadDefaults();
        }

        private static void AddRow(Control parent, string label, ref ComboBox box, int y, ref int unused)
        {
            Label lbl = new Label();
            lbl.Text = label; lbl.Location = new Point(20, y + 3);
            parent.Controls.Add(lbl);
            box = new ComboBox();
            box.DropDownStyle = ComboBoxStyle.DropDownList;
            box.Items.AddRange(Actions);
            box.Location = new Point(170, y);
            box.Width = 260;
            parent.Controls.Add(box);
            Button browse = new Button();
            browse.Text = "Browse...";
            browse.Location = new Point(450, y - 2);
            browse.Enabled = false; // app-launch actions arrive with tray companion (Phase 2c)
            parent.Controls.Add(browse);
        }

        internal static void LoadDefaults()
        {
            if (data == null) return;
            cbLeft.SelectedItem = data.LeftButtonAction;
            if (cbLeft.SelectedIndex < 0) cbLeft.SelectedIndex = 0;
            cbBoth.SelectedItem = data.BothButtonsAction;
            if (cbBoth.SelectedIndex < 0) cbBoth.SelectedIndex = 1;
            cbRight.SelectedItem = data.RightButtonAction;
            if (cbRight.SelectedIndex < 0) cbRight.SelectedIndex = 2;
            trDoubleClick.Value = Math.Max(trDoubleClick.Minimum,
                Math.Min(trDoubleClick.Maximum, data.DoubleClickSpeed));
            chkSwap.Checked = data.SwapExternalMouseButtons;
        }

        internal static void SetDefaults()
        {
            if (data == null) return;
            cbLeft.SelectedIndex = 0;
            cbBoth.SelectedIndex = 1;
            cbRight.SelectedIndex = 2;
            trDoubleClick.Value = 500;
            chkSwap.Checked = false;
            Collect();
        }

        internal static void Collect()
        {
            if (data == null) return;
            data.LeftButtonAction = cbLeft.SelectedItem as string ?? "Click";
            data.BothButtonsAction = cbBoth.SelectedItem as string ?? "Middle Button Click";
            data.RightButtonAction = cbRight.SelectedItem as string ?? "Shortcut Menu";
            data.DoubleClickSpeed = trDoubleClick.Value;
            data.SwapExternalMouseButtons = chkSwap.Checked;
        }
    }

    internal sealed class GesturesForm : SettingsFormBase
    {
        private CheckBox chkSingle, chkCircular, chkZoom, chkUsbNote;
        private RadioButton rbNarrow, rbNormal, rbWide;
        private TrackBar trScrollSpeed;
        private CheckBox chkTwoScroll, chkPinch, chkRotation, chkNaturalV, chkNaturalH;
        private TrackBar trTwoSpeed, trZoomRate;
        private CheckBox chkFlick, chkFavorites, chkHome;
        private ComboBox cbHomeAction;
        private Button btnConfigure;

        internal GesturesForm(TouchpadSettingsData data) : base("Dell Touchpad - Gestures", data)
        {
            TabControl tabs = new TabControl();
            tabs.Dock = DockStyle.Fill;
            TabPage pSingle = new TabPage("Single-Finger Gestures");
            TabPage pTwo = new TabPage("Two-Finger Gestures");
            TabPage pMulti = new TabPage("Multi-Finger Gestures");
            tabs.TabPages.Add(pSingle); tabs.TabPages.Add(pTwo); tabs.TabPages.Add(pMulti);
            Controls.Add(tabs);

            // --- Single-Finger tab ---
            chkSingle = new CheckBox(); chkSingle.Text = "Enable";
            chkSingle.Location = new Point(30, 40); chkSingle.AutoSize = true;
            chkCircular = new CheckBox(); chkCircular.Text = "Enable Circular Scrolling";
            chkCircular.Location = new Point(50, 70); chkCircular.AutoSize = true;
            chkZoom = new CheckBox(); chkZoom.Text = "Enable Zoom";
            chkZoom.Location = new Point(50, 95); chkZoom.AutoSize = true;
            Label lblZone = new Label(); lblZone.Text = "Scroll Zone Width";
            lblZone.Location = new Point(30, 130);
            rbNarrow = new RadioButton(); rbNarrow.Text = "Narrow"; rbNarrow.Location = new Point(50, 155);
            rbNormal = new RadioButton(); rbNormal.Text = "Normal"; rbNormal.Location = new Point(50, 180);
            rbWide = new RadioButton(); rbWide.Text = "Wide"; rbWide.Location = new Point(50, 205);
            Label lblSpeed = new Label(); lblSpeed.Text = "Scrolling Speed";
            lblSpeed.Location = new Point(30, 255);
            trScrollSpeed = MakeSlider(pSingle, 30, 285);
            pSingle.Controls.Add(chkSingle); pSingle.Controls.Add(chkCircular);
            pSingle.Controls.Add(chkZoom); pSingle.Controls.Add(lblZone);
            pSingle.Controls.Add(rbNarrow); pSingle.Controls.Add(rbNormal);
            pSingle.Controls.Add(rbWide); pSingle.Controls.Add(lblSpeed);
            chkUsbNote = chkCircular; // (layout placeholder kept minimal)

            // --- Two-Finger tab ---
            chkTwoScroll = new CheckBox(); chkTwoScroll.Text = "Enable 2-Finger Scrolling";
            chkTwoScroll.Location = new Point(30, 40); chkTwoScroll.AutoSize = true;
            trTwoSpeed = MakeSlider(pTwo, 30, 90);
            Label lblTwoSpeedCap = new Label(); lblTwoSpeedCap.Text = "Scrolling Speed";
            lblTwoSpeedCap.Location = new Point(30, 65);
            pTwo.Controls.Add(lblTwoSpeedCap); pTwo.Controls.Add(chkTwoScroll);
            chkPinch = new CheckBox(); chkPinch.Text = "Enable Pinch Zoom";
            chkPinch.Location = new Point(30, 150); chkPinch.AutoSize = true;
            trZoomRate = MakeSlider(pTwo, 30, 200);
            Label lblZoomCap = new Label(); lblZoomCap.Text = "Zoom Rate";
            lblZoomCap.Location = new Point(30, 175);
            pTwo.Controls.Add(lblZoomCap); pTwo.Controls.Add(chkPinch);
            chkRotation = new CheckBox(); chkRotation.Text = "Enable Rotation";
            chkRotation.Location = new Point(30, 260); chkRotation.AutoSize = true;
            pTwo.Controls.Add(chkRotation);

            chkNaturalV = new CheckBox();
            chkNaturalV.Text = "Reverse vertical scrolling (natural scrolling)";
            chkNaturalV.Location = new Point(30, 300); chkNaturalV.AutoSize = true;
            pTwo.Controls.Add(chkNaturalV);
            chkNaturalH = new CheckBox();
            chkNaturalH.Text = "Reverse horizontal scrolling";
            chkNaturalH.Location = new Point(30, 330); chkNaturalH.AutoSize = true;
            pTwo.Controls.Add(chkNaturalH);

            // --- Multi-Finger tab ---
            chkFlick = new CheckBox(); chkFlick.Text = "Enable Flick";
            chkFlick.Location = new Point(30, 40); chkFlick.AutoSize = true;
            chkFavorites = new CheckBox(); chkFavorites.Text = "Enable My Favorites";
            chkFavorites.Location = new Point(30, 110); chkFavorites.AutoSize = true;
            btnConfigure = new Button(); btnConfigure.Text = "Configure";
            btnConfigure.Location = new Point(120, 140); btnConfigure.Enabled = false;
            chkHome = new CheckBox(); chkHome.Text = "Home";
            chkHome.Location = new Point(30, 200); chkHome.AutoSize = true;
            Label lblAction = new Label(); lblAction.Text = "Action";
            lblAction.Location = new Point(120, 180);
            cbHomeAction = new ComboBox();
            cbHomeAction.DropDownStyle = ComboBoxStyle.DropDownList;
            cbHomeAction.Items.AddRange(new object[] {
                "Minimize All Windows", "Show Desktop", "Task View",
                "Search", "Middle Click", "Disabled" });
            cbHomeAction.Location = new Point(120, 205); cbHomeAction.Width = 240;
            pMulti.Controls.Add(chkFlick); pMulti.Controls.Add(chkFavorites);
            pMulti.Controls.Add(btnConfigure); pMulti.Controls.Add(chkHome);
            pMulti.Controls.Add(lblAction); pMulti.Controls.Add(cbHomeAction);

            LoadFromWorking();
        }

        private TrackBar MakeSlider(Control parent, int x, int y)
        {
            Label slow = new Label(); slow.Text = "Slow"; slow.Location = new Point(x, y + 5);
            Label fast = new Label(); fast.Text = "Fast"; fast.Location = new Point(x + 330, y + 5);
            TrackBar t = new TrackBar();
            t.Minimum = 0; t.Maximum = 100; t.TickFrequency = 10;
            t.Location = new Point(x + 40, y); t.Width = 280;
            parent.Controls.Add(slow); parent.Controls.Add(fast); parent.Controls.Add(t);
            return t;
        }

        private void LoadFromWorking()
        {
            chkSingle.Checked = Working.SingleFingerEnabled;
            chkCircular.Checked = Working.CircularScrolling;
            chkZoom.Checked = Working.SingleFingerZoom;
            rbNarrow.Checked = Working.ScrollZoneWidth == "Narrow";
            rbNormal.Checked = Working.ScrollZoneWidth == "Normal";
            rbWide.Checked = Working.ScrollZoneWidth == "Wide";
            trScrollSpeed.Value = DriverTuning.Clamp(Working.ScrollingSpeed, trScrollSpeed.Minimum, trScrollSpeed.Maximum);
            chkTwoScroll.Checked = Working.TwoFingerScrolling;
            trTwoSpeed.Value = DriverTuning.Clamp(Working.TwoFingerScrollSpeed, trTwoSpeed.Minimum, trTwoSpeed.Maximum);
            chkPinch.Checked = Working.PinchZoom;
            trZoomRate.Value = DriverTuning.Clamp(Working.ZoomRate, trZoomRate.Minimum, trZoomRate.Maximum);
            chkRotation.Checked = Working.Rotation;
            chkNaturalV.Checked = Working.ReverseScrollingVertical;
            chkNaturalH.Checked = Working.ReverseScrollingHorizontal;
            chkFlick.Checked = Working.FlickEnabled;
            chkFavorites.Checked = Working.MyFavoritesEnabled;
            chkHome.Checked = Working.HomeAction != "Disabled";
            cbHomeAction.SelectedItem = Working.HomeAction;
            if (cbHomeAction.SelectedIndex < 0) cbHomeAction.SelectedIndex = 0;
        }

        protected override void OnDefaults()
        {
            Working.SingleFingerEnabled = false;
            Working.CircularScrolling = false;
            Working.SingleFingerZoom = false;
            Working.ScrollZoneWidth = "Normal";
            Working.ScrollingSpeed = 40;
            Working.TwoFingerScrolling = true;
            Working.TwoFingerScrollSpeed = 50;
            Working.PinchZoom = true;
            Working.ZoomRate = 50;
            Working.Rotation = false;
            Working.ReverseScrollingVertical = false;
            Working.ReverseScrollingHorizontal = false;
            Working.FlickEnabled = false;
            Working.MyFavoritesEnabled = false;
            Working.HomeAction = "Minimize All Windows";
            LoadFromWorking();
        }

        protected override void CollectFromControls()
        {
            Working.SingleFingerEnabled = chkSingle.Checked;
            Working.CircularScrolling = chkCircular.Checked;
            Working.SingleFingerZoom = chkZoom.Checked;
            Working.ScrollZoneWidth = rbNarrow.Checked ? "Narrow"
                : (rbWide.Checked ? "Wide" : "Normal");
            Working.ScrollingSpeed = trScrollSpeed.Value;
            Working.TwoFingerScrolling = chkTwoScroll.Checked;
            Working.TwoFingerScrollSpeed = trTwoSpeed.Value;
            Working.PinchZoom = chkPinch.Checked;
            Working.ZoomRate = trZoomRate.Value;
            Working.Rotation = chkRotation.Checked;
            Working.ReverseScrollingVertical = chkNaturalV.Checked;
            Working.ReverseScrollingHorizontal = chkNaturalH.Checked;
            Working.FlickEnabled = chkFlick.Checked;
            Working.MyFavoritesEnabled = chkFavorites.Checked;
            Working.HomeAction = chkHome.Checked
                ? (cbHomeAction.SelectedItem as string ?? "Minimize All Windows")
                : "Disabled";
        }
    }

    internal sealed class TouchpadSettingsForm : SettingsFormBase
    {
        private TrackBar trSpeed, trAccel, trSensitivity, trTapping, trTapMove, trTouchMin, trTouchMax;
        private CheckBox chkTap, chkDragLock, chkTouchCheck;

        internal TouchpadSettingsForm(TouchpadSettingsData data) : base("Dell Touchpad - Touchpad Settings", data)
        {
            Panel body = new Panel();
            body.Dock = DockStyle.Fill;
            Controls.Add(body);

            trSpeed = AddSliderRow(body, "Touchpad Speed", "Slow", "Fast", 15);
            trAccel = AddSliderRow(body, "Pointer Acceleration", "Off", "High", 60);
            trSensitivity = AddSliderRow(body, "Touch Sensitivity", "Low", "High", 105);
            trTapping = AddSliderRow(body, "Tapping Speed", "Slow", "Fast", 150);
            trTapMove = AddSliderRow(body, "Tap Move Tolerance", "Tight", "Loose", 195);
            trTouchMin = AddSliderRow(body, "TouchCheck Minimum", "Low", "High", 240);
            trTouchMax = AddSliderRow(body, "TouchCheck Maximum", "Low", "High", 285);

            chkTap = new CheckBox(); chkTap.Text = "Tap to Click";
            chkTap.Location = new Point(545, 20); chkTap.AutoSize = true;
            chkDragLock = new CheckBox(); chkDragLock.Text = "DragLock";
            chkDragLock.Location = new Point(545, 50); chkDragLock.AutoSize = true;
            chkTouchCheck = new CheckBox(); chkTouchCheck.Text = "TouchCheck Enable";
            chkTouchCheck.Location = new Point(545, 80); chkTouchCheck.AutoSize = true;
            body.Controls.Add(chkTap); body.Controls.Add(chkDragLock);
            body.Controls.Add(chkTouchCheck);

            Label note = new Label();
            note.Text = "Applied live: Touchpad Speed (base pointer speed), Pointer Acceleration " +
                        "(ramps toward raw speed on faster movement), Tapping Speed (tap timeout), " +
                        "Tap Move Tolerance (tap slop), Tap to Click. Touch Sensitivity and " +
                        "TouchCheck rows are saved but not yet wired to the driver.";
            note.Location = new Point(20, 340);
            note.Size = new Size(670, 52);
            note.ForeColor = Color.DimGray;
            body.Controls.Add(note);

            SetBar(trSpeed, Working.TouchpadSpeed);
            SetBar(trAccel, Working.PointerAcceleration);
            SetBar(trSensitivity, Working.TouchSensitivity);
            SetBar(trTapping, Working.TappingSpeed);
            SetBar(trTapMove, Working.TapMoveTolerance);
            SetBar(trTouchMin, Working.TouchCheckMin);
            SetBar(trTouchMax, Working.TouchCheckMax);
            chkTap.Checked = Working.TapToClick;
            chkDragLock.Checked = Working.DragLock;
            chkTouchCheck.Checked = Working.TouchCheckEnabled;
        }

        private TrackBar AddSliderRow(Control parent, string title, string leftCap, string rightCap, int y)
        {
            Label l = new Label();
            l.Text = title;
            l.Location = new Point(20, y + 7);
            l.Size = new Size(138, 20);
            l.Font = new Font(Font, FontStyle.Bold);
            parent.Controls.Add(l);

            TrackBar t = new TrackBar();
            t.Minimum = 0; t.Maximum = 100; t.TickFrequency = 10;
            t.Location = new Point(160, y);
            t.Width = 270;
            parent.Controls.Add(t);

            Label a = new Label();
            a.Text = leftCap; a.Location = new Point(436, y + 7);
            a.AutoSize = true; a.ForeColor = Color.DimGray;
            parent.Controls.Add(a);
            Label b = new Label();
            b.Text = rightCap; b.Location = new Point(490, y + 7);
            b.AutoSize = true; b.ForeColor = Color.DimGray;
            parent.Controls.Add(b);
            return t;
        }

        private static void SetBar(TrackBar bar, int value)
        {
            bar.Value = DriverTuning.Clamp(value, bar.Minimum, bar.Maximum);
        }

        protected override void OnDefaults()
        {
            Working.TouchpadSpeed = 50;
            Working.PointerAcceleration = 40;
            Working.TouchSensitivity = 50;
            Working.TapToClick = true;
            Working.DragLock = true;
            Working.TappingSpeed = 50;
            Working.TapMoveTolerance = 25;
            Working.TouchCheckEnabled = true;
            Working.TouchCheckMin = 50;
            Working.TouchCheckMax = 50;
            SetBar(trSpeed, 50); SetBar(trAccel, 40); SetBar(trSensitivity, 50);
            chkTap.Checked = true; chkDragLock.Checked = true;
            SetBar(trTapping, 50); SetBar(trTapMove, 25);
            chkTouchCheck.Checked = true;
            SetBar(trTouchMin, 50); SetBar(trTouchMax, 50);
        }

        protected override void CollectFromControls()
        {
            Working.TouchpadSpeed = trSpeed.Value;
            Working.PointerAcceleration = trAccel.Value;
            Working.TouchSensitivity = trSensitivity.Value;
            Working.TapToClick = chkTap.Checked;
            Working.DragLock = chkDragLock.Checked;
            Working.TappingSpeed = trTapping.Value;
            Working.TapMoveTolerance = trTapMove.Value;
            Working.TouchCheckEnabled = chkTouchCheck.Checked;
            Working.TouchCheckMin = trTouchMin.Value;
            Working.TouchCheckMax = trTouchMax.Value;
        }
    }

    internal sealed class ExternalMouseForm : SettingsFormBase
    {
        private TrackBar trPointerSpeed;
        private CheckBox chkSwap;
        private TrackBar trDoubleClick;

        internal ExternalMouseForm(TouchpadSettingsData data) : base("External Mouse Settings", data)
        {
            Panel body = new Panel();
            body.Dock = DockStyle.Fill;
            Controls.Add(body);

            Label l1 = new Label(); l1.Text = "Pointer Speed";
            l1.Location = new Point(20, 30); l1.Font = new Font(Font, FontStyle.Bold);
            body.Controls.Add(l1);
            trPointerSpeed = new TrackBar();
            trPointerSpeed.Minimum = 1; trPointerSpeed.Maximum = 20;
            trPointerSpeed.Location = new Point(80, 60); trPointerSpeed.Width = 320;
            body.Controls.Add(trPointerSpeed);

            chkSwap = new CheckBox();
            chkSwap.Text = "Swap left and right buttons";
            chkSwap.AutoSize = true; chkSwap.Location = new Point(20, 140);
            body.Controls.Add(chkSwap);

            Label l2 = new Label(); l2.Text = "Double Click Speed";
            l2.Location = new Point(20, 190); l2.Font = new Font(Font, FontStyle.Bold);
            body.Controls.Add(l2);
            trDoubleClick = new TrackBar();
            trDoubleClick.Minimum = 100; trDoubleClick.Maximum = 1000;
            trDoubleClick.TickFrequency = 50;
            trDoubleClick.Location = new Point(80, 220); trDoubleClick.Width = 320;
            body.Controls.Add(trDoubleClick);

            LoadWindowsValues();
        }

        private void LoadWindowsValues()
        {
            using (RegistryKey k = Registry.CurrentUser.OpenSubKey(@"Control Panel\Mouse"))
            {
                if (k == null) return;
                // MouseSensitivity (1..20, default 10) is the pointer speed;
                // MouseSpeed is the acceleration flag and must not be touched.
                object sp = k.GetValue("MouseSensitivity");
                int spv;
                if (sp != null && int.TryParse(Convert.ToString(sp), out spv))
                    trPointerSpeed.Value = Math.Max(trPointerSpeed.Minimum,
                                           Math.Min(trPointerSpeed.Maximum, spv));
                trDoubleClick.Value = Math.Max(100, Math.Min(1000, Working.DoubleClickSpeed));
                chkSwap.Checked = Working.SwapExternalMouseButtons;
            }
        }

        protected override void OnDefaults()
        {
            trPointerSpeed.Value = 10;
            trDoubleClick.Value = 500;
            chkSwap.Checked = false;
        }

        [DllImport("user32.dll")]
        private static extern bool SetDoubleClickTime(uint milliseconds);

        protected override void CollectFromControls()
        {
            Working.DoubleClickSpeed = trDoubleClick.Value;
            Working.SwapExternalMouseButtons = chkSwap.Checked;
            try { SetDoubleClickTime((uint)trDoubleClick.Value); } catch (Exception) { }
            try
            {
                using (RegistryKey k = Registry.CurrentUser.OpenSubKey(@"Control Panel\Mouse", true))
                {
                    if (k != null)
                    {
                        k.SetValue("MouseSensitivity", trPointerSpeed.Value.ToString(),
                                   RegistryValueKind.String);
                    }
                }
            }
            catch (Exception)
            {
                // Non-fatal: values are still saved to our key by base Apply.
            }
        }
    }

    internal sealed class MainForm : Form
    {
        private readonly TouchpadSettingsData data = new TouchpadSettingsData();
        private CheckBox chkTaskbar;

        internal MainForm()
        {
            data.Load();
            Text = "Vostro Touchpad Settings";
            FormBorderStyle = FormBorderStyle.FixedDialog;
            MaximizeBox = false;
            MinimizeBox = false;
            StartPosition = FormStartPosition.CenterScreen;
            ClientSize = new Size(720, 520);
            Font = new Font("Segoe UI", 9f);
            BackColor = Color.FromArgb(36, 54, 88);

            Label title = new Label();
            title.Text = "Dell Touchpad";
            title.Font = new Font("Segoe UI", 18f, FontStyle.Bold);
            title.ForeColor = Color.White;
            title.Location = new Point(20, 14);
            title.AutoSize = true;
            Controls.Add(title);

            Label sub = new Label();
            sub.Text = "Open-source settings for Dell0508Filter (Vostro 1550, ACPI\\DLL0508)";
            sub.ForeColor = Color.FromArgb(190, 205, 230);
            sub.Location = new Point(20, 48);
            sub.AutoSize = true;
            Controls.Add(sub);

            AddHomeButton("Device Select", 40, 110, delegate { OpenChild(new DeviceSelectForm(data)); });
            AddHomeButton("Button Settings", 40, 250, delegate { OpenChild(new DeviceSelectForm(data)); });
            AddHomeButton("Single-Finger Gestures", 390, 110, delegate { OpenChild(new GesturesForm(data)); });
            AddHomeButton("Multi-Finger Gestures", 390, 250, delegate { OpenChild(new GesturesForm(data)); });
            AddHomeButton("Touchpad Settings", 40, 390, delegate { OpenChild(new TouchpadSettingsForm(data)); });
            AddHomeButton("External Mouse Settings", 390, 390, delegate { OpenChild(new ExternalMouseForm(data)); });

            chkTaskbar = new CheckBox();
            chkTaskbar.Text = "Display icon in Task Bar";
            chkTaskbar.ForeColor = Color.White;
            chkTaskbar.AutoSize = true;
            chkTaskbar.Location = new Point(20, 480);
            chkTaskbar.Checked = data.ShowTaskbarIcon;
            chkTaskbar.CheckedChanged += delegate
            {
                data.ShowTaskbarIcon = chkTaskbar.Checked;
                try { data.Save(); } catch (Exception) { /* settings require admin once; ignore here */ }
            };
            Controls.Add(chkTaskbar);

            Button btnVersion = new Button();
            btnVersion.Text = "Version";
            btnVersion.Size = new Size(110, 28);
            btnVersion.Location = new Point(580, 475);
            btnVersion.Click += delegate { ShowVersion(); };
            Controls.Add(btnVersion);
        }

        private void AddHomeButton(string text, int x, int y, EventHandler handler)
        {
            Button b = new Button();
            b.Text = text;
            b.Font = new Font("Segoe UI", 11f, FontStyle.Bold);
            b.Size = new Size(280, 110);
            b.Location = new Point(x, y);
            b.Click += handler;
            Controls.Add(b);
        }

        private void OpenChild(Form form)
        {
            form.ShowDialog(this);
            data.Load();
            chkTaskbar.Checked = data.ShowTaskbarIcon;
        }

        private void ShowVersion()
        {
            string probe = SettingsStore.GetProbeInfo();
            MessageBox.Show(this,
                "Vostro Touchpad Settings - open-source companion for the\r\n" +
                "Dell0508Filter driver (MIT).\r\n\r\n" +
                "Driver: Dll0508Filter (KMDF 1.31) for ACPI\\DLL0508\r\n" +
                "Settings key: HKLM\\" + SettingsStore.MachineKeyPath + "\r\n\r\n" +
                "Probe identification (Phase 2a driver, if run):\r\n" + probe,
                "Version", MessageBoxButtons.OK, MessageBoxIcon.Information);
        }
    }

    internal static class Program
    {
        [STAThread]
        private static int Main()
        {
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            Application.Run(new MainForm());
            return 0;
        }
    }
}
