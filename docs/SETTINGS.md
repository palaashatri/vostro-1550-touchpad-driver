# Settings mapping — UI controls ↔ vendor registry values

Evidence: vendor INF `oem3.inf` install chain for DLL0508
(`MouFilter_Inst_W8_Dell_M12_04` → `MouFilter_Inst`, `PAG1p4_Multi`,
`3F-Gestures_E3_M12`, `2F-ScrollLock`, `TP_OnOff_HotKey`,
`Dell_M12_Default`, `MouFilter_Inst_W8`, `Dell_M12_04`),
`evidence/apfiltr-utf16-strings.txt`, live Device Parameters dump in
`docs/HARDWARE.md`. Later INF sections override earlier ones; defaults
below are final values.

Key paths: `A=HKLM\Software\Alps\Apoint\`, `B=A\Button`, `G=A\Gesture`,
`T=A\Tapping`, `Sel=A\SelectDevice`, `USB=A\USBMouse`, `PD=A\Params\Default`,
`DP=…\Enum\ACPI\DLL0508\…\Device Parameters` (+ `DP\APF\AGP`, `DP\APF\DOL`).

**Decision:** our settings app writes only `HKLM\SOFTWARE\Dell0508Filter\Settings`
for now. Most vendor mappings below are inferred (name similarity), with
layer discrepancies flagged — dual-writing vendor keys before enum
verification could corrupt the stock driver's configuration. Revisit
when Phase 2b driver consumption is implemented and hardware-tested.

| UI control | Vendor value(s) | Key(s) | Default | Conf. |
|---|---|---|---|---|
| Touchpad enable/disable | `SelectDevice` | Sel, PD, DP | 63 (0x3F) | name C, map I |
| Buttons enable/disable | — (no distinct name) | — | — | NF → own key |
| Disable TP w/ USB mouse | `USBMouse` | USB, PD | 0 | C, strong I |
| Left button action | `ButtonFunction1`, packed `ButtonFunction` | B, PD, DP | 5 / 0x0054E500 | name C, enum NF |
| Both buttons (middle) | `ButtonFunction3` (candidate) | B, PD | 0x0E | weak I, enum NF |
| Right button (shortcut menu) | `ButtonFunction2` (candidate) | B, PD | 4 | name C, enum NF |
| Browse (launch app) | `AppReg1/2/3/8` | B (also G) | "" | name C, map I |
| Double-click speed | `DoubleClkSpeed` (≠ `PD\DoubleClickSpeed`) | B, PD, DP | 8 / 550 | C — two names, don't conflate |
| Swap L/R ext. mouse | `USB_Button_Swap` | B, PD | 0 | C, strong |
| 1F scroll enable | `EnableWheel`, `EnablePadScrollHV`, `EasyScroll` | B, PD, DP | HKLM final 0 vs DP 3 ⚠ | C-name, I-map |
| Circular scrolling | — | — | — | NF → own key |
| 1F zoom | — | — | — | NF → own key |
| Scroll zone width | `ScrollWidth_V/H_Narrow/Normal/Wide` | PD | 0x32/0x4B/0x64 | C-name, I-map |
| Scrolling speed | `PadScrollLines`, `GP_ScrollThreshold_V/H` | G, PD, DP | 3 / 0x32 | C-name, I-map |
| 2F scrolling | `EnablePan`, DP `MT_Pan_enable` | G, PD, DP | 1 | C, strong I |
| 2F scroll speed | `PanSetting` (candidate) | G, PD | 3 | weak I |
| Pinch zoom | `EnablePinch`, DP `MT_Pinch_enable` | G, PD, DP | 1 | C, strong |
| Zoom rate | — (kernel-only neighbours) | — | — | NF → own key |
| Rotation | `TwistSupport/Func/Show`, DP `MT_Twist_enable` | G, DP | 1/3/1, DP 1 | C-name, I-map |
| Flick | `Enable2Flick`/`Enable3Flick`, `MT_2Flick_enable`/`MT_3Flick_enable`/`MT_Flick_enable` | G, PD, DP, DP\APF\AGP | 3 / 0-final / 3 / 3 / 0 ⚠ | C-name, ambiguous |
| My Favorites | — | — | — | NF → own key |
| Home action | `3FlickHorFunc`/`3FlickVerFunc`/`3PressFunc` (candidates) | G | 0x00050006/0x00030004/6 | enum NF → own key |
| Touchpad speed | `MouseSensitivity_2K`…, DP `Acceleration`, `Horiz/VertSensitivity` | PD, DP | 10/1/7/0; DP 4/0x20/0x20 | C-name, multiple candidates |
| Touch sensitivity | `TouchSensitivity`, `EnableTouchSensitivity` | A, T, PD, DP | 8 (100 in APF\DOL ⚠) | C — strongest map |
| Tap to click | `Tapping`, `TapSettings` | T, PD, DP | 1 / 0x0B final | C, strong I |
| DragLock | — (kernel-only names) | — | — | NF → own key |
| Tapping speed | `CustomTapOffTimer` (string), `TapTypingDelay` (candidates) | T, PD, DP | "200,350,500,1500,2500" / 2 | weak I |
| TouchCheck min/max | — (`TouchGuard` key path exists, no values) | — | — | NF → own key |

Unresolved before any vendor-key writing: button-action enums and
`ButtonFunctionN` index order; EnableWheel layer discrepancy;
TouchSensitivity scale (8 vs 100); flick 2F-vs-3F selector; Home-Action
enum codes. See the subagent evidence trail in git history
(docs-only analysis; no dual-write implemented).
