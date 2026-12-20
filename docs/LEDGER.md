# Project ledger - Vostro 1550 touchpad (Dell0508Filter)

Single source of truth for **current state, safeguards, test results, and next
work**. Update this file at every status change (install, bring-up, physical
test, rollback). Everything below was verified on the live machine unless
marked as feedback or hypothesis.

- **Last updated:** 2026-12-20 16:35 IST
- **Repo:** `C:\Users\dellwithit\Documents\Default Project\dell-touchpad-driver`
- **Branch / HEAD:** `feature/alps-v3-gestures` @ `d0a0eb1` (pushed to origin)

---

## 1. Live state snapshot (verified 2026-12-20 16:24 IST)

| Item | Value |
|---|---|
| Machine | Dell Vostro 1550, Windows 10 Enterprise LTSC 19044 x64 |
| Session | Elevated (`ELEVATED=True`) via logon task `OpenCodeAutoStart-Elevated` (user `dellwithit`, RunLevel Highest) |
| Boot | 2026-12-20 16:04:16 |
| Device | `ACPI\DLL0508\4&2FABCE83&0`, Status `OK`, DriverVersion **`1.1.6.0`** |
| Stack | `\Driver\mouclass -> \Driver\Dll0508Filter -> \Driver\i8042prt -> \Driver\ACPI` |
| Vendor fallback | `ApfiltrService` service present, Stopped / Manual; rollback script available |
| Test signing | `testsigning Yes` (required for dev builds) |
| Driver package | Published name `oem12.inf` (install log 16:03), INF `DriverVer=12/20/2026,1.1.6.0` |
| SYS SHA256 | `ACCAF8542799B3E1C523C4D8DA2F514B9928B280E854DFF7720BF67275833E80` |
| CI provenance | GitHub Actions run `50613784530` on `d0a0eb1`, artifact `dll0508filter-binaries` (test-signed locally with `CN=Dell0508Filter Test`, thumbprint `70BB34AF7FD61B8E116CD555737D03CA1EAFEA7C`, key in `Cert:\CurrentUser\My`; CAT verified against SYS+INF) |

### Driver Parameters (`HKLM\SYSTEM\CurrentControlSet\Services\Dll0508Filter\Parameters`)

| Value | Current | Meaning |
|---|---|---|
| `EnableTransform` | 1 | full v3 register-init + transform allowed on next manual trigger |
| `ProbeOnConnect` | 0 | one-shot arm consumed; boot does nothing |
| `TransformStatus` | `0x00000002` | ACTIVE (D0Exit clears to 0; boot-loop brake otherwise) |
| `PointerScale` | 4 | single-finger raw counts divided by 4 (remainder accumulator) |
| `ScrollStep` | 80 | raw counts per wheel notch |
| `ScrollFlags` | 0 | bit0 invert vertical, bit1 invert horizontal |
| `TapEnabled` | 1 | 1F tap=left, 2F tap=right, 3F tap=middle |
| `Dll0508ProbeClass` | `v3` | ALPS v3 "Pinnacle" (E7=`730264`, EC=`88079d`) |
| `Dll0508ProbeStage` / `Result` | `transform-active` / `ok` | bring-up succeeded |
| `Dll0508TransformState` | `active` | ISR transform consuming v3 packets |
| `Dll0508ControlStep` / `ControlStatus` | `6` / `0x0` | control device set up, IOCTL path healthy |

### Bring-up event chain

- 16:03 install 1.1.6.0 (restore point #23 created first, gates disarmed).
- 16:04 reboot -> driver loaded inert (`TransformStatus=0`, `ProbeOnConnect=0`, `EnableTransform=0`).
- 16:05 `tools\manual-bringup.ps1 -Full` -> restore point #24 -> `RESTORE_POINT=created`, `IOCTL_OK=True WIN32=0`,
  terminal chain `wi-enter -> workitem-enter -> before-f5 -> after-f5 -> after-e6 -> after-e7 -> after-ec -> attempt-armed -> after-v3-regs -> transform-active`.
- **Not tested since boot:** nothing pending in driver; 1.1.6.0 is live and active now.

### Stale artifacts - do NOT trust as current status

- `tools\post-reboot-status.txt`, `tools\post-reboot-verify.log` (2026-12-16, 1.0.x era).
- `tools\AFTER-REBOOT.md` (2026-12-16 instructions).
- `tools\post-reboot-verify.ps1` is untracked and expects old hash/transform behavior.
- `HKLM\SOFTWARE\Dell0508Filter\Settings` does not exist yet (app has never saved).
  The app currently writes only that key; the driver reads only its service
  `Parameters` key. **GUI changes do not reach the driver yet** (see section 5).

---

## 2. Safeguards in force

1. **System Restore point before every install, manual bring-up, or trigger.**
   Scripts bypass the frequency limit (`SystemRestorePointCreationFrequency=0`
   temporarily, restored afterwards) and **abort** if checkpoint creation
   fails. Latest points: #23 before 1.1.6 install, #24 before full bring-up.
2. **Install leaves the driver inert.** The installer writes `EnableTransform=0`,
   `ProbeOnConnect=0`, `TransformStatus=0` before `pnputil`; a reboot after
   install cannot send PS/2 commands or enter command mode by itself.
3. **Manual-only bring-up.** Only the control-device IOCTL
   (`\\.\Dll0508Bringup`, `0x222000`) enqueues the work item. No PnP/boot
   callback ever sends device commands (eliminates the 2026-12-16 boot loop).
4. **One-shot arm read+cleared+flushed before any command.**
   `ProbeOnConnect` is read, written to 0, and `ZwFlushKey`'d before `F5`;
   failure fails closed (no probe).
5. **Boot-loop brake.** `TransformStatus`: 0 idle, 1 attempt in progress/failed,
   2 active. Manual trigger resets to 0; work item refuses register writes if a
   prior full attempt left status non-zero in the same boot; clean `D0Exit`
   clears ACTIVE, bugcheck leaves it set.
6. **Two-stage bring-up.** `manual-bringup.ps1` without `-Full` runs
   identification only (`EnableTransform=0`); register writes + transform need
   `-Full`. Every trigger creates its own restore point.
7. **Probed protocol only.** Transform consumes packets only when
   `TransformActive` AND `Proto == ALPS_PROTO_V3` AND `TransformActive` was set
   only after identification + register init succeeded. Unknown protocol/
   failure path exits command mode, re-enables stock mode, leaves brake set.
8. **CI-built binaries only.** Never install or test a local/pre-fix build.
   Push -> GitHub Actions (commit `d0a0eb1`, run `50613784530`) -> download
   `dll0508filter-binaries` artifact -> sign `.sys` and Inf2Cat `.cat` locally
   with the test certificate -> verify catalog -> install. Unit tests
   (`tests\packet_tests.c`, 53 checks) pass in CI.
9. **Rollback path preserved.** Vendor package remains in the driver store;
   `installer\uninstall-driver.ps1` restores `ApfiltrService` (optionally
   `-DisableTestSigning`). Restore points #14-#24 exist; WinRE System Restore
   is the last resort.
10. **Elevation without UAC prompts.** OpenCode runs elevated from the logon
    task; helper scripts are launched directly from this elevated session.
    (User instruction: handle elevations ourselves.)
11. **Pointer fallback waived by explicit user instruction** ("Proceed without
    a fallback") for physical testing; no USB mouse is attached. Risk: if input
    is lost, recovery is from keyboard / WinRE / restore point.
12. **Ledger discipline.** This file is updated with every state change and
    every user test result; stale status files listed above are ignored.

---

## 3. Version history (live machine)

| Version | Change | Bring-up | Physical test outcome |
|---|---|---|---|
| 1.1.2.0 | Control-device IOCTL trigger, no boot-time sends | healthy | found send path issues |
| 1.1.3.0 | (control device diagnostics) | healthy | led to 1.1.4 send fix |
| 1.1.4.0 | WdfMemoryCreate/WdfRequestCreate argument + target fixes | healthy | vendor sync-write still needed |
| 1.1.5.0 | Vendor synchronous `IOCTL_INTERNAL_I8042_MOUSE_WRITE_BUFFER` with timeout | ident + full v3 OK (`TransformStatus=2`) | Pointer "running like crazy" (oversensitive); two fingers detected and pointer stops, but **no scroll** and **no taps** |
| 1.1.6.0 | Wheel flags -> `MOUSE_WHEEL`/`MOUSE_HWHEEL` in `ButtonFlags` + signed delta in `ButtonData`; `PointerScale=4` w/ remainder accumulator; `ScrollStep=80`; taps 1F left / 2F right / 3F middle; v3 fluke filter | ident + full v3 OK 16:05 | **Functional but not good enough** - see section 4 |

---

## 4. Latest physical test feedback - 1.1.6.0 (2026-12-20, user)

> "i couldn't test side scrolling, rest everything works. it doesn't work as
> good as the default ALPS driver though. Like okay its functional, but its not
> 'good'. idk what the correct terminology is but like on a gamepad controller,
> the deadzone is too big, same is with the 'click' functionality, its imprecise
> and has a very huge area of coverage, due to which two finger swipe as well as
> two finger right click sometimes registers as regular left click. plus, there's
> no option to reverse the scrolling direction ('natural scrolling' option). i
> think we need the gui application to fine tune most of these controls (if you
> still have the screenshots we took for the Dell Touchpad application)"

Then:

> "see like it basically feels like the poor linux driver instead of the precise
> Windows Dell Touchpad driver you had reverse engineered."

### What works now

- One-finger pointing (speed usable, no longer "crazy").
- Physical buttons.
- Two-finger vertical scrolling; one-finger tap = left click; at least basic
  two-finger tap = right click; three-finger tap = middle click can fire.
- Horizontal (side) scrolling untested by user.

### What is still wrong / missing

1. **Tap / click precision:** tap movement tolerance is too generous and tap
   recognition is not finger-count-stable; short two-finger swipes and intended
   two-finger right-clicks sometimes come out as **left clicks**. Feels like a
   huge tap "coverage area".
2. **Pointer feel / deadzone:** cursor feels less precise than the vendor
   driver ("deadzone too big", like a poor Linux driver). Suspects: fixed
   integer divisor `PointerScale=4` + remainder accumulator, no acceleration
   curve, and possibly z/contact threshold.
3. **Natural / reverse scrolling missing:** no UI option; driver has
   `ScrollFlags` bits but the app cannot set them.
4. **GUI does not drive the driver:** `TouchpadSettings.cs` saves to
   `HKLM\SOFTWARE\Dell0508Filter\Settings` (currently absent) while the driver
   reads `Parameters`; sliders in the GUI are inert. No live apply path yet.
5. **Horizontal scrolling unverified** (both directions / `ScrollFlags` bit1).
6. **Vendor parity:** need to consume actual vendor defaults from
   `HKLM\SOFTWARE\Alps\Apoint\*` (present on machine) instead of hand-picked
   constants.

---

## 5. Evidence gathered for the next iteration

- Vendor defaults currently on the machine (`HKLM\SOFTWARE\Alps\Apoint`):
  - `Button\DoubleClkSpeed=8` (Windows double-click time 550 ms)
  - `Gesture\2TapSupport=1`, `2TapFunc=13` (right click)
  - `Tapping\Tapping=1`, `TapSettings=11`, `TouchSensitivity=8`,
    `CustomTapOffTimer=200,350,500,1500,2500` (tap phase times in ms class)
  - `Device Parameters\APF\AGP`: `MT_2tap_allowstr=5`,
    `MT_2tap_num_required=3`, `MT_2Pan_init_move=...` (packed 0x41_0050),
    `MT_MinMovementPost=0x4B_0064`, `MT_3Press_xy_max=70`,
    `MT_3Press_thresh_pcount=30`, `CursorSpeedScale_GP=100`
  - `InertialMovement\EnableInertialMovement=1`
  - `Gesture\Enable2Flick=3`, `2FlickThreshold=8`
- Relevant `Apfiltr.sys` parameter-name strings (from `evidence/`):
  `Allowed_fingerMovement_forTap`, `MT_2tap_boxmov`, `MT_2tap_distance`,
  `MT_2tap_tap_speed`, `MT_3tap_boxmov`, `MT_3tap_tap_speed`,
  `DeadZone_A/B/C/S3B`, `CursorSpeedScale_*`, `GP_ScrollThreshold_H/V`,
  `LocusThreshold`, `EnoughZCntForTap`, `MT_Pan_init_move`.

### Code locations to change for 1.1.7.0

- `driver\src\Dll0508Filter.h`: tuning fields/defaults (`PointerSpeed`,
  `TapMoveMax`, `TapTimeMs`, live-reload IOCTL code).
- `driver\src\Dll0508Filter.c`: settings read at bring-up + control-device
  reload IOCTL; `ReportPosition` tap state machine and pointer scaling;
  settings reset on init.
- `app\src\TouchpadSettings.cs`: wire existing sliders to driver Parameters,
  add natural-scroll checkboxes, live-apply via IOCTL, load driver values.
- `tools\manual-bringup.ps1`: new tuning params/defaults; keep restore point.
- `tests\packet_tests.c`: add any pure scaling/tap helper tests if extracted.

---

## 6. Next steps (ordered)

1. **1.1.7.0 driver + app:** live tuning path app -> driver Parameters + IOCTL
   reload; add `PointerSpeed` (smooth percent, replaces coarse `PointerScale`),
   `TapMoveMax` (tighten from 60 to ~25-30 raw counts), `TapTimeMs` (default
   ~250 ms, GUI Tapping Speed), and natural-scroll checkboxes mapping to
   `ScrollFlags` bits 0/1. Update `manual-bringup.ps1` defaults/params.
2. **Tap discrimination:** make finger-count confirmation robust (ignore
   transient count drops / require 2-finger observation before classifying
   2-finger tap; do not emit left tap if contact ever had 2+ fingers). Ensure
   any scroll motion or two-finger contact suppresses tap clicks.
3. **Pointer feel:** replace integer divide with fractional speed scaling +
   optional smooth acceleration matching vendor `CursorSpeedScale_GP=100` /
   `MouseSensitivity_2K`; evaluate a small settling filter (only if hardware
   test confirms jitter) - no extra deadzone.
4. Build via CI, sign locally, restore point, install, reboot, full bring-up,
   log results here, physical test (incl. horizontal scroll + natural scroll).
5. After verification: remove `OpenCodeAutoStart-Elevated` task, fix/remove
   stale `tools\post-reboot-verify.ps1` and status files, commit remaining
   tooling and this ledger.
6. Recovery if anything regresses: `installer\uninstall-driver.ps1
   -DisableTestSigning` or System Restore (latest points #23/#24; each new
   install/trigger creates a fresh one).

---

## 7. Standing user instructions

- Always create a System Restore point before every driver install, manual
  bring-up attempt, or install script.
- Never stop work/research until Phase 2 quality is reached ("we need phase 2").
- OpenCode must keep running elevated at logon (no repeated UAC prompts).
- Proceed without a USB-mouse fallback during testing.
- Never break Windows; vendor `ApfiltrService` rollback must remain available.
- Install only CI-built binaries; sign locally with the project test cert.
