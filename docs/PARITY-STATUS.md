# Parity status (2026-12-25)

Plain-words status of the work toward matching Dell's touchpad behaviour on
this Vostro 1550 (ALPS v3 pad). Read this first; older notes in git history
may say things that are no longer true.

## Summary
- The pointer, tap and scroll logic is in portable C99 (`driver/shared/alps_core.c`)
  and is tested off the driver, with 111 + 55 + 4 + 9 checks passing (see below).
- Vendor-style tuning and the three gestures are **off by default**. They run
  only when you turn them on (see "How to turn things on").
- **Dell's own mouse output has never been recorded**, so nothing is yet
  proven to be "within 10% of Dell". Comparison needs a side-by-side recording
  with `tools/record-mouse-output.ps1`, which has been written but not run.
- CI built all four driver variants with the real WDK compiler at `8d467d1`
  (runs `51779686352` and `51779689334`), and the tests passed there.
- **Only the capture variant has run on hardware.** It replaced the faulty one,
  loaded after a restart, and recorded 30 s (15,528 bytes, 2,588 whole packets,
  0 lost). Dell's driver still controls the pad; the gesture driver from this
  round has not run on it.

## What is done
- **Portable core** (`driver/shared/alps_core.c`, `alps_core.h`): pointer
  speed and acceleration, tap detection with lockout, physical buttons,
  scrolling in both line and cell mode, and the 3-finger press, 3-finger flick
  and 2-finger pinch gestures. Palm rejection latches after a sustained wide
  contact until the fingers lift.
- **Glitch and lift handling**: a packet with z=0 but nonzero x/y is not a
  lift; real lifts report x=y=z=0. In both recordings the finger map still shows
  fingers during long z=0 runs (a resting palm and fast swipes), and every lift
  reached x=y=z=0 within 51 ms of the map emptying. Do not turn these runs into
  lifts after a time limit: that was tried at 15, 25 and 45 ms and raised the
  clicks in the two-finger segment from 4 to between 17 and 25.
- **Swipes seen only in the finger map**: x and y stand still during such a run,
  so a contact whose map moves two cells no longer counts as a tap.
- **Driver front-end** (`driver/src/Dll0508Filter.c`): registry reads moved out
  of the interrupt path. Settings are read at PASSIVE level into context fields
  and only those fields are read from the interrupt path. Vendor cell sizes and
  tap travel scale with the Touchpad Settings sliders.
- **Pinch zoom is no longer sent.** It used to be sent as a plain wheel
  event, which would scroll instead of zoom. Zoom is Ctrl+wheel, and nothing
  here can add Ctrl, so it is dropped for now.
- **Capture build**: the lost-byte count is reported in each record (pad bytes
  0 to 3, little endian), counted only when the reader falls behind, and the
  record size is checked at compile time.
- **Replay harness** (`tests/replay_tests.c`): counts taps, 3-finger presses,
  scroll notches and zoom per segment. The loss count and the segment start
  times come from the recording's own manifest (`.json`). `--check` gives a
  pass or fail on objective bounds only, and exit code 3 (unknown) when the
  manifest does not say enough to judge one.
- **Capture tools**: `tools/capture-pad.ps1` and `tools/guided-capture.ps1`
  report the lost-byte count and save it in the manifest; the guided run also
  saves its start time on the driver's clock and the segment start times. `capture-pad.ps1` has been run with the new
  capture driver; `guided-capture.ps1` has not been run since these changes.
- **Mouse-output recorder** (`tools/record-mouse-output.ps1`): records Windows'
  mouse events with a low-level mouse hook. It records no keyboard input and no
  window or process names. Only its syntax and its C# part were checked; the
  hook has not been installed.

## How to turn things on (all off by default)
Registry values are read when the filter is activated and again when Touchpad
Settings applies a change. Set them under
`HKLM\SYSTEM\CurrentControlSet\Services\Dll0508Filter\Parameters`. Each value is a DWORD; 1 is on, 0 or
absent is off.

- `VendorParity`: turns on vendor-style tuning (scroll cell sizes, scroll
  decision thresholds, tap travel, and related settings). Needs the probed pad
  signature to match.
- `EnableThreePress`: 3-finger press as middle click. Needs `VendorParity`.
- `EnableThreeFlick`: 3-finger flick as scrolling. Needs `VendorParity`.
- `EnablePinch`: 2-finger pinch. Needs `VendorParity`. Zoom is not sent yet
  (above), but pinch motion still marks the touch as moved, so a two-finger
  tap that spreads or closes is not counted as a right click.

Each gesture is turned on by its own value, so you can test them one at a time.

## Not yet proven
- Whether vendor tuning matches Dell's feel. Needs a Dell-output recording and
  a side-by-side comparison first.
- Whether the gestures behave as intended on real touches. Their thresholds
  come from the replay file and from vendor documentation, not from measurement.
- Whether the gesture driver from this round works on the laptop. It has been
  built and tested off the pad only.
- Two-finger and three-finger taps. The current recording has no clean example
  of either (see "Replay results").
- Three-finger flicks when the fingers lift one at a time: the flick is
  probably missed.

## Replay results (synthetic and recorded)
- Synthetic self-test (`replay_tests.exe`): **4 checks, 0 failures**.
- Recorded capture `tests/fixtures/gestures.bin` with `--check`: **9 checks,
  0 failures**. The capture is complete and the objective bounds pass. Per-segment counts are in the
  replay JSON, not here. The bounds are not loosened.
- Tap segment (22.5 to 37.5 s): it holds 37 one-finger touches, grouped as 10
  single, 9 double and 3 triple taps. The "2-finger" and "3-finger" cues were
  apparently done as double and triple taps. All 37 now come out as left
  clicks with vendor tuning, and 27 with the default tuning.
- Two-finger segment (37.5 to 52.5 s), meant to hold swipes and scrolling and
  no clicks: 2 right and 1 middle click with vendor tuning, 1 middle with the
  default. The click at 44.4 s was a swipe and is gone. The other three (47.0,
  50.7 and 51.0 s) are touches of 25 to 80 ms that this recording cannot tell
  from taps.
- Earlier per-segment numbers in this file ("19 to 26 clicks", "16 to 0 phantom
  clicks", "198 wheel events") were withdrawn. They used the wrong segment
  boundaries and did not count right clicks. Do not use them.

## Known issues
- **Capture builds from before this round** overflow the output buffer on a full
  read (record pad byte 7). The installed one was replaced on 2026-12-25; do not
  reinstall an older build or the kept `Dll0508Capture.sys.old-*` file.
- Pinch zoom is not sent at all (see above).
- With `VendorParity` on, 2-finger scrolling may also run during a pinch.
  Uncertain; needs hardware checking.
- Plain (non-bitmap) position packets are framed with 0 fingers, so 2-finger
  scrolling happens only on the paired bitmap packets. Recorded numbers from
  before this change are not comparable with the new harness.

## Installed state (2026-12-25, after the capture driver was replaced)
- `Dll0508Capture.sys` is the capture variant from CI run `51779686352`, signed
  locally. Restore point #45 was made just before.
- Restore points #43 and #44 are from the earlier install. `ApfiltrService`
  rollback is available with `tools/rollback-capture-check.ps1` (reboot
  afterwards).
- Test signing is on (`bcdedit /set testsigning on`). Turn it off again when
  finished with test-signed drivers.
- `Dll0508Capture` is installed below `ApfiltrService`:
  `UpperFilters = Dll0508Capture,ApfiltrService`, device stack
  `mouclass -> ApfiltrService -> Dll0508Capture -> i8042prt -> ACPI`.
- The gesture recording `tests/fixtures/gestures.bin` (39,864 records, 90 s,
  6 cue segments) was taken with the capture build before the lost-byte change.
  Its records have zeros in the lost-count bytes, so it reads as "0 lost".
- The Arm task (`Dell0508 Touchpad Arm`) has a boot trigger (3 min delay) and a
  resume-from-sleep trigger (30 s delay). Checked with `Get-ScheduledTask`.
  Live sleep/resume testing is still pending.

## CI (older run, for reference)
Run `51744577001` on `main` (an older commit, not this round) was green: the
driver builds, the decoder tests (55 checks) and the portable core and replay
tests (34 and 4 checks at that time) passed, with `/WX` and clang
`-Werror` syntax checks. This round's test counts above are from local zig
builds. CI for `8d467d1` was green too; it predates the finger-map tap rule.

## Still needs the owner
- 20 consecutive sleep/resume cycles on hardware.
- Trying the gesture driver from this code in place of Dell's.
- New recordings: Dell's own mouse output (with `record-mouse-output.ps1`) and
  a new gesture capture with the fixed capture build. Tap with two and three
  fingers together this time, not twice or three times with one finger.
- Choosing which gestures to enable.
- Deciding whether to keep test signing on.

## Out of scope
- Linux. `docs/LINUX-ASSESSMENT.md` is a static reference only. No Linux work
  was done.
