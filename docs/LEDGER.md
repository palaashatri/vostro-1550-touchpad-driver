# Project ledger - Vostro 1550 touchpad (Dell0508Filter)

Single source of truth for **current state, safeguards, test results, and next
work**. Update this file at every status change (install, bring-up, physical
test, rollback). Everything below was verified on the live machine unless
marked as feedback or hypothesis.

- **Last updated:** 2026-12-20 16:56 IST
- **Repo:** `C:\Users\dellwithit\Documents\Default Project\dell-touchpad-driver`
- **Branch / HEAD:** `feature/alps-v3-gestures` @ `5ebbbdf` (pushed to origin)

---

## 1. Live state snapshot

### Update 2026-12-21 (supersedes the 1.1.7.0 snapshot below where they differ)

| Item | Value |
|---|---|
| Device driver | **1.1.10.0**, published `oem2.inf`, stack `mouclass -> Dll0508Filter -> i8042prt -> ACPI` |
| Bring-up | `transform-active`, `TransformStatus=2` (armed automatically by the installer's boot task at 22:06 after a full uninstall -> restart -> reinstall -> restart cycle) |
| Installer | `Dell0508-Touchpad-Setup-1.1.10.0.exe` (combined driver + settings app), GitHub pre-release `v1.1.10.0`, built from `4bb5c94`; merged to `main` via PR #20 (`5daba31`) |
| Settings app | Installed at `%ProgramFiles%\Dell Touchpad Settings` (Start Menu + public Desktop shortcut) |
| Physical feedback | Pointer felt "a bit too sensitive" (tunable via `PointerSpeed`/`PointerAccel` in the app); no other results recorded yet |
| Not verified | The full uninstall/reinstall cycle was run on the first installer build only; later installer fixes were checked by compile plus same-version reinstall runs |

The tables below describe the 1.1.7.0 snapshot and are kept for history.

### Snapshot as of 2026-12-20 16:56 IST (1.1.7.0)

| Item | Value |
|---|---|
| Machine | Dell Vostro 1550, Windows 10 Enterprise LTSC 19044 x64 |
| Session | Elevated (`ELEVATED=True`) via logon task `OpenCodeAutoStart-Elevated` (user `dellwithit`, RunLevel Highest) |
| Boot | 2026-12-20 16:40:45 |
| Device | `ACPI\DLL0508\4&2FABCE83&0`, Status `OK`, DriverVersion **`1.1.7.0`** |
| Stack | `\Driver\mouclass -> \Driver\Dll0508Filter -> \Driver\i8042prt -> \Driver\ACPI` |
| Vendor fallback | `ApfiltrService` service present, Stopped / Manual; rollback script available |
| Test signing | `testsigning Yes` (required for dev builds) |
| Driver package | Published name `oem13.inf` (install log 16:39), INF `DriverVer=12/20/2026,1.1.7.0` |
| SYS SHA256 | `3FBFE49A103ED343B140C19B4D8E53141F567555590547AD16B8418D5F88E1D3` (signed locally, 34,696 bytes) |
| CI provenance | GitHub Actions run `50617188707` on `5ebbbdf`, artifact `dll0508filter-binaries` (test-signed locally with `CN=Dell0508Filter Test`, thumbprint `70BB34AF7FD61B8E116CD555737D03CA1EAFEA7C`; CAT verified against SYS+INF) |
| Settings GUI | `tools\build-check\app\TouchpadSettings.exe` (34,304 bytes, built 16:36 from `app\src`, requireAdministrator manifest), smoke-tested 16:55 |

### Driver Parameters (`HKLM\SYSTEM\CurrentControlSet\Services\Dll0508Filter\Parameters`)

| Value | Current | Meaning |
|---|---|---|
| `EnableTransform` | 1 | full v3 register-init + transform allowed on next manual trigger |
| `ProbeOnConnect` | 0 | one-shot arm consumed; boot does nothing |
| `TransformStatus` | `0x00000002` | ACTIVE (D0Exit clears to 0; boot-loop brake otherwise) |
| `PointerSpeed` | 25 | single-finger motion at 25 % of raw counts (remainder accumulator) |
| `PointerAccel` | 40 | pointer gain ramps toward 100 % on fast movement |
| `ScrollStep` | 80 | raw counts per wheel notch |
| `ScrollFlags` | 0 | bit0 invert vertical, bit1 invert horizontal (natural scrolling) |
| `TapEnabled` | 1 | 1F tap=left, 2F tap=right, 3F tap=middle |
| `TapMoveMax` | 30 | max raw counts of travel still counted as a tap (~1.1 mm) |
| `TapTimeMs` | 250 | max contact duration still counted as a tap |
| `Dll0508ProbeClass` | `v3` | ALPS v3 "Pinnacle" (E7=`730264`, EC=`88079d`) |
| `Dll0508ProbeStage` / `Result` | `transform-active` / `ok` | bring-up succeeded |
| `Dll0508TransformState` | `active` | ISR transform consuming v3 packets |
| `Dll0508ControlStep` / `ControlStatus` | `6` / `0x0` | control device set up, IOCTL path healthy |

### Bring-up event chain

- 16:39 install 1.1.7.0 (restore point #25 created first, gates disarmed, `pnputil` exit 3010, published `oem13.inf`).
- 16:40 reboot -> driver loaded inert (`TransformStatus=0`, `ProbeOnConnect=0`).
- 16:54 `tools\manual-bringup.ps1 -Full` -> restore point #26 -> `RESTORE_POINT=created`, `IOCTL_OK=True WIN32=0`,
  terminal chain `wi-enter -> workitem-enter -> before-f5 -> after-f5 -> after-e6 -> after-e7 -> after-ec -> attempt-armed -> after-v3-regs -> transform-active`.
- **Not tested since bring-up:** 1.1.7.0 is live and active now; physical test pending (section 4).

### Stale artifacts - do NOT trust as current status

- `tools\post-reboot-status.txt`, `tools\post-reboot-verify.log` (2026-12-16, 1.0.x era).
- `tools\AFTER-REBOOT.md` (2026-12-16 instructions).
- `tools\post-reboot-verify.ps1` is untracked and expects old hash/transform behavior.
- `HKLM\SOFTWARE\Dell0508Filter\Settings` may not exist until the app saves once.
  Since 1.1.7.0 the app also writes the driver's live tunables to its service
  `Parameters` key and reloads them via IOCTL `0x222004`.

---

## 2. Safeguards in force

1. **System Restore point before every install, manual bring-up, or trigger.**
   Scripts bypass the frequency limit (`SystemRestorePointCreationFrequency=0`
   temporarily, restored afterwards) and **abort** if checkpoint creation
   fails. Latest points: #25 before 1.1.7 install, #26 before full bring-up.
   **Exception (installer boot task only):** the automatic `Setup.exe /arm /auto`
   run skips creating a restore point if the last arm restore point was
   recorded less than 24 hours earlier (`LastArmRestorePointUtc`); manual arms
   and installs always create one.
2. **Install leaves the driver inert.** The installer writes `EnableTransform=0`,
   `ProbeOnConnect=0`, `TransformStatus=0` before `pnputil`; a reboot after
   install cannot send PS/2 commands or enter command mode by itself.
   (Since the combined installer, the boot task below arms the driver after
   startup, so the touchpad comes up active without manual action.)
3. **Control-device-only bring-up.** Only the control-device IOCTL
   (`\\.\Dll0508Bringup`, `0x222000`) enqueues the work item. No PnP/boot
   callback ever sends device commands (eliminates the 2026-12-16 boot loop).
   The IOCTL is issued by `manual-bringup.ps1` or, if installed via `Setup.exe`,
   by the scheduled task `Dell0508 Touchpad Arm` (SYSTEM, 3 min after boot,
   `Setup.exe /arm /auto /quiet`), which waits for 180 s uptime and honours the
   boot-loop brake (refuses if `TransformStatus != 0` unless `/resetbrake`).
   Disable with `Setup.exe /noautoarm`.
4. **One-shot arm read+cleared+flushed before any command.**
   `ProbeOnConnect` is read, written to 0, and `ZwFlushKey`'d before `F5`;
   failure fails closed (no probe).
5. **Boot-loop brake.** `TransformStatus`: 0 idle, 1 attempt in progress/failed,
   2 active. Manual trigger resets to 0; work item refuses register writes if a
   prior full attempt left status non-zero in the same boot; clean `D0Exit`
   clears ACTIVE, bugcheck leaves it set.
6. **Two-stage bring-up.** `manual-bringup.ps1` without `-Full` runs
   identification only (`EnableTransform=0`); register writes + transform need
   `-Full`. Every manual trigger creates its own restore point (the boot task is limited to one per 24 h, see 1).
7. **Probed protocol only.** Transform consumes packets only when
   `TransformActive` AND `Proto == ALPS_PROTO_V3` AND `TransformActive` was set
   only after identification + register init succeeded. Unknown protocol/
   failure path exits command mode, re-enables stock mode, leaves brake set.
8. **CI-built binaries only.** Never install or test a local/pre-fix build.
   Push -> GitHub Actions (commit `5ebbbdf`, run `50617188707`) -> download
   `dll0508filter-binaries` artifact -> sign `.sys` and Inf2Cat `.cat` locally
   with the test certificate -> verify catalog -> install. Unit tests
   (`tests\packet_tests.c`, 41 checks locally / 53 in CI) pass.
9. **Rollback path preserved.** Vendor package remains in the driver store;
   `installer\uninstall-driver.ps1` restores `ApfiltrService` (optionally
   `-DisableTestSigning`). Restore points #14-#26 exist; WinRE System Restore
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
| 1.1.7.0 | `PointerSpeed` (percent) + `PointerAccel` ramp replacing `PointerScale`; `TapMoveMax`/`TapTimeMs` tunables (defaults 30 counts / 250 ms); post-gesture tap lockout; multi-finger count from bitmap firmware count; live settings-reload IOCTL `0x222004`; GUI wired to driver Parameters + natural-scroll checkboxes; app manifest requireAdministrator | ident + full v3 OK 16:54 | **Pending user test** (section 4) |

| 1.1.8.0 | Review fixes (issues #2-#13, #17): non-pageable control IOCTL; D0Entry clears transform; FF reset on failed init; transform ISR passes ACK/RESEND (at packet boundary) and i8042prt reset traffic through; transform armed before F4; context pointer set in PrepareHardware + cleared on cleanup; wheel clamp; `manual-bringup.ps1 -ResetBrake` | CI run `50624884576` on `ccc8e2f`, restore point #28, installed 18:00, bring-up auto-run 18:03: `transform-active`, `TransformStatus=2` | **Pending user test** |
| 1.1.9.0 | Review fixes (#7, #9, #14, #15, #18): control device deleted with the last filter device and recreated by AddDevice; `F2` 1-byte reply accounted and `STATUS_TIMEOUT` rejected; v3 trackstick recognised before the bitmap test; settings app label/default/clamp fixes; CI builds the app | CI-built | Superseded by 1.1.10.0 |
| 1.1.10.0 | Aborted-retrigger handling: restore stock mode (retried once), keep decoder protocol and arm decoder before `F4` | `transform-active`, `TransformStatus=2` after installer reinstall + boot-task arm | Installed; user reported pointer slightly too sensitive (tunable) |

**Correction to section 2:** safeguard 5 (brake) is enforced by `manual-bringup.ps1`
(refuses unless `-ResetBrake` when `TransformStatus != 0`); the driver itself
lets a second attempt in the same driver load through (`g_AttemptThisBoot`).
Safeguard 7: on failure after register writes the driver now sends `FF`
(reset) before `F4`; before 1.1.8.0 it only sent `EA`/`F4`.

---

## 4. Physical test feedback

### 1.1.7.0 - pending user test (live since 16:54)

New in this build: percent pointer speed with acceleration ramp, tap slop 30
counts / 250 ms timeout, post-gesture tap lockout, bitmap firmware finger
count, live GUI tuning (no reboot/bring-up needed), natural-scroll checkboxes.
Settings app: `tools\build-check\app\TouchpadSettings.exe` (run elevated).

Tuning knobs (GUI or `manual-bringup.ps1` params): `PointerSpeed` 5..50 %,
`PointerAccel` 0..100, `ScrollStep` 5..500, `ScrollFlags` bit0/bit1,
`TapEnabled`, `TapMoveMax` 5..200, `TapTimeMs` 100..600.

### 1.1.6.0 (2026-12-20, user)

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

### Code locations for the next iteration

- `driver\src\Dll0508Filter.c`: `ReportPosition` tap state machine, pointer
  scaling/acceleration, bitmap movement tracking; reload IOCTL in
  `EvtControlDeviceIoControl`.
- `driver\src\Dll0508Filter.h`: tunables/defaults/clamps.
- `app\src\TouchpadSettings.cs`: slider<->driver mapping, natural-scroll
  checkboxes, live apply.
- `tools\manual-bringup.ps1`: tuning params/defaults; keep restore point.

---

## 6. Next steps (ordered)

0. **Status 2026-12-21:** 1.1.10.0 is live via the combined installer. Open
   items: driver lifecycle review threads from PR #20 (control-device lock,
   D0Exit race on fallback activations, FF-reply/decoder restore) need hardware
   validation; Phase 2b features in issue #19 are not implemented; settings-app
   pointer-speed range (50 vs 100) and HKCU-vs-admin hive writes (issue #15)
   remain; scheduled task `ClaudeElevatedRunner` and the
   `ClaudeDesktopAutoStart` Run key are dev scaffolding to remove when done.
1. **User test of 1.1.7.0** (superseded by 1.1.10.0): pointer feel at several
   `PointerSpeed`/`PointerAccel` combinations, tap precision
   (`TapMoveMax`/`TapTimeMs`), 1/2/3-finger taps, two-finger swipe vs
   right-click misclassification, vertical + horizontal scroll, natural
   scrolling. Record results here.
2. **If precision still feels "Linux-like":** add vendor-style refinements -
   contact z threshold (`EnoughZCntForTap`), bitmap-based movement tracking for
   multi-finger tap suppression, scroll start hysteresis
   (`MT_Pan_init_move`/`MT_MinMovementPost`), and Locus/DeadZone-style pointer
   smoothing - each behind a tunable with a conservative default.
3. Build via CI, sign locally, restore point, install, reboot, full bring-up,
   log results here, physical test.
4. After verification: remove `OpenCodeAutoStart-Elevated` task, fix/remove
   stale `tools\post-reboot-verify.ps1` and status files, commit remaining
   tooling and this ledger.
5. Recovery if anything regresses: `installer\uninstall-driver.ps1
   -DisableTestSigning` or System Restore (latest points #25/#26; each new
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
