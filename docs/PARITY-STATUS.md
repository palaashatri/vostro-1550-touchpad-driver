# Parity implementation status (2026-12-25)

Tracks code delivered against the revised plan in `docs/PARITY-PLAN.md`
(issue #23, PR #24). Hardware-dependent tuning waits for M1 recordings.

## Implemented

### M2 (extract decisions into portable C99) — code complete
- `driver/shared/alps_core.h` / `driver/shared/alps_core.c`: OS-independent
  state machine (`alps_core_state_t`, `alps_core_config_t`,
  `alps_core_process_packet`, `alps_core_reset_transient`) covering pointer
  speed/acceleration with sub-count remainder, tap detection with lockout,
  physical buttons, and scrolling. Time is passed in 100 ns ticks; output is
  an `alps_core_event_t` stream so no WDK calls are needed in the logic.
- `driver/src/Dll0508Filter.c` `Dll0508Filter_ReportPosition` is now a thin
  adapter (~70 lines) supplying config, `KeQueryInterruptTime()`, and an event
  sink that calls `Dll0508Filter_QueueInput`. Legacy context fields map to
  `ctx->Core.*` via macros; power callbacks call
  `alps_core_reset_transient(&ctx->Core)`.
- `driver/shared/alps_decoder.h`: added `alps_decode_v3_vendor()`,
  `ALPS_DECODE_VENDOR_V3`, and `alps_decode_ex()` for this pad's 6-byte
  collector (`FUN_00023788`, docs/REA-VENDOR-RE.md 6.0): pressure
  `(p5 & 0x3f) * 2`, bitmap test `(p3 & 0x0f) == 0x0f && (p5 & 0xfc) == 0x40`,
  `p0` bit 6 preserved on position packets. Selected at runtime only when
  probe returns E7 `73 02 64` + EC `88 07 9d`; Linux v3 decode unchanged.
- `driver/build.cmd` compiles and links `alps_core.c` for all driver variants.
- `tests/core_tests.c`: 29 checks for vendor decode differences, legacy
  pointer/tap/scroll behaviour (must match pre-refactor driver), and opt-in
  vendor parity knobs (`min_contact_z`, scroll decide/angle, cell quantisation,
  scroll-lock hold). `tests/packet_tests.c`: 55 checks. Both compile with
  MSVC (`tests/build.cmd`) and `zig cc -std=c99 -Wall -Wextra`, zero warnings,
  84/84 checks pass.

### M1 (record the Dell driver) — tooling implemented, capture pending
- `DLL0508_ENABLE_CAPTURE` build (`driver/build.cmd capture`, CI step in
  `.github/workflows/build.yml`): timestamped ISR ring
  (`RingTime[4096]` + `RingLost`), read-only control device
  `\\.\Dll0508Capture`, IOCTL `0x00226008` returning 16-byte
  `{uint64 ticks; uint8 byte; 7 pad}` records. Contains **no** command-sending
  code (compile-time error if combined with probe/transform).
- `tools/capture-pad.ps1`: elevated user-mode recorder writing binary records
  plus a `.json` manifest; logs no keystrokes.
- **Not done yet:** install the capture build below `ApfiltrService`
  (`UpperFilters = Dll0508Filter, ApfiltrService`), record scripted gestures,
  and save fixtures under `tests/fixtures/`. Needs the owner's go-ahead and a
  restore point (per `docs/LEDGER.md` §7).

### M5 (resume re-arm) — installer task updated, 20-cycle live test pending
- `installer/src/Setup.cs` `CreateArmTask` now adds an `EventTrigger` for
  `Microsoft-Windows-Power-Troubleshooter` Event ID 1 (resume from sleep) with
  a 30 s delay, alongside the existing 3-minute boot trigger. Arming remains
  entirely in user mode (`Setup.exe /arm /auto /quiet` → control-device IOCTL);
  no kernel power callback sends pad commands, and the `TransformStatus`
  boot-loop brake is unchanged.
- **Not done yet:** install this build and verify 20 consecutive sleep/resume
  cycles on hardware.

## CI verification (`main`, run `51744577001`)
All steps green: combined probe+transform, observe-only, one-shot probe and
capture-only driver builds (`BUILD_OK`), Inf2Cat catalogs for probe and
combined packages, decoder unit tests (`55 checks, 0 failures`), portable core
state-machine + gesture tests (`34 checks, 0 failures`), replay self-test
(`4 checks, 0 failures`) with `/WX`, strict `clang -std=c99 -Wall -Wextra -Werror`
syntax checks on the portable core and both test harnesses, settings app
(`APP_BUILD_OK`), and artifact upload including the capture binary.

## M7 Linux assessment
See `docs/LINUX-ASSESSMENT.md`: current Linux `alps.c` already detects this
pad's EC `88 07 9d` as ALPS v3 Pinnacle (6-byte semi-MT), with two static
differences vs Dell (pressure scale, `p0` bit-6 bitmap/packet test) and a
possible trackstick false positive. Upstream patch directions documented;
booting Linux on this laptop for real-world validation is still pending.

## M1 live capture install & verification (2026-12-25)
With the owner's approval: restore point #44 created, `bcdedit /set testsigning on`,
CI-built capture driver (`Dll0508Capture.sys`, SHA-256 authenticode `697AC432…`)
test-signed and installed below `ApfiltrService`, then rebooted. Verified:
- `Dll0508Capture`: `Running`, `Manual`, `C:\WINDOWS\system32\drivers\Dll0508Capture.sys`
- `UpperFilters` = `Dll0508Capture,ApfiltrService`; `DEVPKEY_Device_Stack` =
  `mouclass → ApfiltrService → Dll0508Capture → i8042prt → ACPI`; Dell touchpad `OK`, `oem4.inf`.
- Elevated capture check via `ClaudeElevatedRunner` (`evidence/capture-check.log`):
  recorded **4096 timestamped byte records** (`tests/fixtures/boot-capture.bin`,
  64 KiB) and replayed them through `tests/replay_tests.exe` → **379 pointer
  move events**, 0 clicks/wheels (expected for boot/idle stream). This confirms
  the capture hook sees live 6-byte ALPS packets and our portable core decodes them.
- `tools/rollback-capture-check.ps1` restores `UpperFilters=ApfiltrService` and
  removes the capture service/file (reboot afterwards).

## M1 scripted gesture capture and recording-driven tuning (2026-12-25)
- `tools/guided-capture.ps1` (elevated via `ClaudeElevatedRunner`) displayed a
  live 6-segment on-screen cue overlay and recorded **39,864 timestamped byte
  records over 90 s** → `tests/fixtures/gestures.bin` + `.json`, log in
  `evidence/guided-capture.log`. Replay (`tests/replay_tests.exe`, vendor
  parity config) decodes 6,644 complete 6-byte packets with **0 sync errors**:
  1,611 vendor-format bitmap packets `(p3&0xf)==0xf && (p5&0xfc)==0x40`,
  **43 position packets with `p0` bit 6 set** (0.65%; Linux `alps.c` discards
  these), and **0 trackstick packets** (confirming no stick on this unit).
- Per-segment replay before/after tuning:
  - Segment 6 (palm rest + typing): **16 phantom middle clicks → 0**, by
    capping tap clicks at 2 fingers in vendor mode (Dell uses explicit 3Press)
    and latching `palm_active` after 1.2 s of wide contact (`span >= 9`).
  - Segment 3 (1/2/3-finger taps): clicks **19 → 26** (target 20 left + 10
    right) after adopting vendor `Allowed_fingerMovement_forTap=120` instead of
    legacy `TapMoveMax=30`.
  - Segment 4 (short 2-finger swipes + scrolling): 56 vertical + 50 horizontal
    wheel events, 2 wrong clicks out of 10 short swipes; segment 5 (3-finger
    flicks): 198 wheel events, `wheel_sum=-277`.
- Replay harness now reports per-15 s segment stats; core tests expanded to
  **36 checks, 0 failures** including palm-rejection regression tests.

## Remaining hardware-dependent work
The capture build is installed and working; recording **scripted physical
gestures** (taps, swipes, scrolling, palm, typing) into `tests/fixtures/` still
requires someone to move their fingers on the pad while `tools/capture-pad.ps1`
runs elevated, before M3/M4 threshold tuning can be validated. M5 20-cycle
sleep/resume verification and M7 Linux boot validation likewise require
physical/hardware steps. Restore points #43 and #44 and `ApfiltrService`
rollback remain available.

## Vendor parity knobs (ON by default for probed pad, opt-out via `VendorParity=0`)
`Dll0508Filter_BuildCoreConfig` activates
`alps_core_config_vendor_defaults()` when the pad's probed signature matches
E7 `73 02 64` + EC `88 07 9d` and `VendorParity` is nonzero (default `1`):
`CursorSpeedScale_GP=100`, `ZAdjust_ZThresh=30`,
`ScrollDecideThreshold_X/Y=35`, `ScrollCancelAngle_X/Y=30`,
`Scroll_V_CellSize=75`, `Scroll_H_CellSize=100`, `ScrollLock_Period=100`,
plus M6 gesture enables (`three_press_ms=300`, `flick_min_move=50`,
`flick_max_ms=250`, `pinch_threshold=8`). Setting `VendorParity=0` restores
the legacy behaviour; user-tuned `Parameters` values always override defaults.

### M6 (3-finger press, 3-finger flick, pinch) — code complete
Implemented in `driver/shared/alps_core.c` (`alps_core_process_pair`,
`core_gestures`, `ALPS_CORE_EVT_ZOOM`) with 5 new checks in
`tests/core_tests.c` (34 checks total). Windows front-end pairs position +
bitmap packets (`Dll0508Filter_ReportPosition` now takes an optional bitmap
packet), maps `ALPS_CORE_EVT_ZOOM` to `MOUSE_WHEEL` for companion Ctrl+wheel
translation, and uses `alps_core_config_vendor_defaults()` so the gestures
enabled in Dell's settings on this machine are active by default.

### M5 live task verification
The `Dell0508 Touchpad Arm` scheduled task on this machine was updated with
the resume-from-sleep EventTrigger (verified via `Get-ScheduledTask`:
`MSFT_TaskBootTrigger Delay=PT3M`, `MSFT_TaskEventTrigger Delay=PT30S`,
action `Setup.exe /arm /auto /quiet`). `installer/src/Setup.cs` was corrected
to emit properly escaped `<Subscription>` XML matching what `schtasks` accepts.
Hardware 20-cycle sleep/resume validation is still pending.

## Remaining milestones
- M3/M4: tune taps, pointer feel and scrolling from M1 recordings.
- M5: live 20-cycle sleep/resume verification of the updated `Dell0508 Touchpad Arm` task.
- M6: chosen gestures (3-finger flick, 3-finger press, pinch) with per-gesture
  recordings and off switches.
- M7: Linux assessment on this laptop + upstream patches to `alps.c`/libinput.
