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

## CI verification (`main`, run `51743516394`)
All steps green: combined probe+transform, observe-only, one-shot probe and
capture-only driver builds (`BUILD_OK`), Inf2Cat catalogs for probe and
combined packages, decoder unit tests (`55 checks, 0 failures`), portable core
state-machine tests (`29 checks, 0 failures`), replay self-test (`4 checks,
0 failures`) with `/WX`, strict `clang -std=c99 -Wall -Wextra -Werror` syntax
checks on the portable core and both test harnesses, settings app
(`APP_BUILD_OK`), and artifact upload including the capture binary.

## Vendor parity knobs (opt-in, off by default)
`VendorParity=1` under the service `Parameters` key activates
`alps_core_config_vendor_defaults()` (`CursorSpeedScale_GP=100`,
`ZAdjust_ZThresh=30`, `ScrollDecideThreshold_X/Y=35`,
`ScrollCancelAngle_X/Y=30`, `Scroll_V_CellSize=75`,
`Scroll_H_CellSize=100`, `ScrollLock_Period=100`). Per `docs/PARITY-PLAN.md`
Rule 1, these stay off until M1 recordings justify the values.

## Remaining milestones
- M3/M4: tune taps, pointer feel and scrolling from M1 recordings.
- M5: live 20-cycle sleep/resume verification of the updated `Dell0508 Touchpad Arm` task.
- M6: chosen gestures (3-finger flick, 3-finger press, pinch) with per-gesture
  recordings and off switches.
- M7: Linux assessment on this laptop + upstream patches to `alps.c`/libinput.
