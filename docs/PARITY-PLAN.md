# Parity plan: make `Dll0508Filter` feel as good as the Dell driver

**Goal:** on this Vostro 1550, pointing, tapping, scrolling and the gestures the
owner uses should feel as good as with Dell's `Apfiltr.sys`, and we should be able
to show it with recordings. Linux comes last and starts from the existing kernel
driver.

**Rewritten 2026-12-25.** This replaces the M0–M8 plan in the description of GitHub
issue #23. The new plan is posted there as
[a comment](https://github.com/palaashatri/vostro-1550-touchpad-driver/issues/23#issuecomment-8057418894).
The old plan assumed an unknown signature and a 9-byte packet mode. Neither is true for this pad. See [What was cut](#what-was-cut).

## Where things stand

| Fact | Evidence |
|---|---|
| The pad answers E7 `73 02 64`, EC `88 07 9d`: ALPS v3 "Pinnacle" | Hardware probe, 2026-12-20 ([LEDGER](LEDGER.md) §1) |
| Our driver already initializes and decodes it, and has run live | [LEDGER](LEDGER.md) §3 |
| Dell's driver also uses 6-byte packets here, with the same X, Y, bitmap and finger-count bits | Static analysis ([REA-VENDOR-RE](REA-VENDOR-RE.md) §6.0); **not yet captured** |
| Two decode differences: pressure scale, and how a bitmap packet is recognized | [REA-VENDOR-RE](REA-VENDOR-RE.md) §6.0 |
| 151 of Dell's 709 registry settings are set on this machine | Live registry, 2026-12-25 |
| The Dell driver is the active one; `Dll0508Filter` is not installed | Live registry, 2026-12-25 |

So the gap is not decoding. It is what happens after decoding: filtering, tap and
scroll decisions, and pointer feel. That matches the owner's feedback on 1.1.6.0:

- short two-finger swipes and two-finger taps sometimes come out as left clicks;
- taps are imprecise;
- the pointer feels less precise than with Dell's driver.

1.1.7.0 changed all three areas, but the ledger has no full test result for it or
for later versions. The only later note is that the pointer felt slightly too
sensitive.

## Rules

1. **Record first, then tune.** Change a threshold because a recording shows it is
   wrong, not because the vendor binary contains a number.
2. **Only build what this pad uses.** No decoders, recognizers or settings for other
   ALPS models.
3. **Keep every safeguard in [LEDGER](LEDGER.md) §2 and §7.** In particular:
   - create a restore point before each install or bring-up;
   - install CI-built binaries only;
   - never send pad commands from a boot or power callback;
   - keep the `ApfiltrService` rollback working.
4. **Unknown signature means pass-through.** Keep probing; never assume a protocol
   from `DLL0508`.
5. **No copied code.** Use documented behaviour and measurements, not vendor
   pseudocode. The Linux driver is GPL and this project is MIT, so do not paste
   between them.

## Milestones

M1 needs the hardware. The refactoring in M2 and the work in M5 do not depend on
M1, so they can go first if the laptop is not available for testing.

### M1: Record the Dell driver

Get matching recordings of what the pad sends and what Dell's driver does with it.

- Make the byte log readable. The driver already fills a 4096-byte ring, but nothing
  can read it and it has no timestamps. Add a timestamp per byte, a read-only IOCTL,
  and a count of lost bytes.
- Add a **capture build** for this. Today `\\.\Dll0508Bringup` exists only in probe
  and transform builds, which can also send pad commands. The capture build needs a
  control device for reading the log but must not contain any command-sending code.
- Load that build **below** Dell's driver:
  `UpperFilters = Dll0508Filter, ApfiltrService`. Our hook already calls the hook
  above it, so Dell's driver should work normally. **This pairing is untested**, and
  the current INF replaces Dell's filter, so it needs its own install and rollback
  script.
- Write a small user-mode recorder for the results: Raw Input for driver mouse
  reports, plus a low-level mouse hook, because some of Dell's scrolling is sent
  through its companion app.
- Record a fixed script, several repeats each: slow and fast pointing, lift and
  re-touch, 1/2/3-finger taps, short two-finger swipes, vertical, horizontal and
  diagonal scrolling, a resting palm, and typing.

Recordings contain only pad bytes, mouse events and times. Do not log keys.

**Done when**
- Recordings are saved under `tests/fixtures/` and replay without lost bytes.
- Packets are confirmed as 6 bytes, or the docs are corrected if they are not.
- We know how often position packets have `p0` bit 6 set. Our decoder drops those
  and Dell's does not.

### M2: Move the logic somewhere testable

- Move pointer, tap and scroll decisions out of `Dll0508Filter_ReportPosition` into
  plain C under `driver/shared/`, next to `alps_decoder.h`. Input: decoded packet,
  time, settings. Output: a list of mouse events. No WDK calls.
- Include packet assembly, resync and position/bitmap pairing from the ISR hook,
  since issue #18 notes they have no tests.
- Keep behaviour identical in this step. Tuning comes later.
- Add a replay test that feeds a recording through this code, and run it in CI.

Bring-up, power handling and safeguards stay in `Dll0508Filter.c`. They are most of
that file, so it will not become tiny, and it does not need to.

**Done when** the new code gives the same output as the old for hand-made packet
sequences, and for the M1 recordings once they exist.

### M3: Taps and pointer feel

This is the first milestone the owner will notice. Try these in order, keeping only
what the recordings support:

1. Ignore light or very brief contact before counting a tap or moving the pointer.
2. Decide the finger count over the whole touch, so a late second finger does not
   turn a right-click into a left-click.
3. Settle the two decode differences using M1 data.
4. Filter jumps on lift and re-touch.
5. Fit the speed curve to Dell's recorded output.

Dell's values on this machine are starting points for experiments. Units and exact
meaning are not all confirmed:

| Setting | Value |
|---|---|
| `EnoughZCntForTap` | 2 |
| `ZAdjust_ZThresh` | 30 (Dell's pressure scale differs from ours) |
| `CursorSpeedScale_GP` | 100 in `APF\AGP`, 150 at the top level |
| `JF_InitThreshold` / `JF_SustainLevel` | 20000 / 200 |

**Done when** the pointer and tap targets below are met and the owner agrees it
feels right.

### M4: Scrolling

- Wait for a clear direction before scrolling, then stay on that axis.
- Reject diagonal drift.
- Match Dell's scroll distance for the same finger travel.
- Check horizontal and natural scrolling, which have no recorded test result.

Starting points: `ScrollDecideThreshold_X/Y` = 35, `ScrollCancelAngle_X/Y` = 30,
`GP_ScrollThreshold_V/H` = 50.

**Done when** the scroll targets below are met and the owner agrees.

### M5: Keep working after sleep

After sleep the pad returns to basic mouse mode and gestures stop until bring-up is
triggered again (issue #19).

- Trigger the existing bring-up from user mode on resume, for example by adding a
  resume trigger to the installer's `Dell0508 Touchpad Arm` task. This keeps the rule
  that power callbacks never send pad commands.
- Keep the boot-loop brake and the restore-point policy unchanged.

**Done when** gestures return by themselves after 20 sleep/resume cycles in a row,
with no lost input and no manual step.

### M6: The gestures you actually use

The owner picks the list before any work starts. Three-finger flick, three-finger
press and pinch are enabled in Dell's settings on this machine; edge actions are
turned off in its INF. Add one gesture at a time, each with its own recording and
off switch.

If a gesture needs study of Dell's code, use `FUN_000268cc`. The other recognizer,
`FUN_0002aefc`, does not run for this pad.

**Done when** each chosen gesture meets its target without making M3 or M4 worse.

### M7: Linux

`drivers/input/mouse/alps.c` already maps `88 07 90`–`88 07 9d` to its v3 decoder and
reports up to two touch points (checked against `torvalds/linux` on 2026-12-25). On
Linux, scrolling and gestures are handled by libinput, not by the kernel driver.

- Test this laptop on a current Linux release, unmodified, and list real problems.
- Send a small patch to the project that owns each problem: `alps.c` for wrong touch
  data, libinput for feel.
- Reuse the M1 recordings as evidence. Do not port our gesture code into the kernel.

**Done when** each problem found is fixed, reported upstream or accepted.

## Targets

These are provisional. After M1, replace them using how much Dell's own driver
varies between repeats of the same movement.

| What | How it is measured | Provisional target |
|---|---|---|
| Pointer distance | Replay the same recording; compare total travel | Within 10% of Dell |
| Pointer jumps | Lift and re-touch, 50 times | None visible |
| Taps | 50 deliberate taps each with 1, 2 and 3 fingers | At least 48 correct |
| Wrong clicks | 50 short two-finger swipes, plus palm and typing recordings | At most 1 click |
| Scroll distance | Same finger travel; compare wheel total | Within 10% of Dell |
| Scroll direction | 50 mostly vertical scrolls | No horizontal events |
| Feel | Owner uses it for a normal day | Owner prefers to keep it |

Exact equality with Dell's output is not a goal. Its results depend on timers and on
its companion app, and some of its behaviour is not worth copying.

Record every test result in [LEDGER](LEDGER.md), including failures.

## Risks

| Risk | Response |
|---|---|
| The two filters do not work together in M1 | Remove ours and keep Dell's. Fall back to recording mouse output under each driver separately, with the same scripted movements |
| A capture build causes lost input or a crash | Restore point first, no command-sending code in the build, tested rollback script |
| Static analysis is wrong about the 6-byte path | M1 checks it before anything depends on it |
| Hand movements differ between runs | Replay recordings where possible; use many repeats where not |
| Tuning helps one gesture and hurts another | Replay all recordings after each change |
| Test signing is still required to install | Unchanged by this plan; see [BUILD](BUILD.md) |

## What was cut

| Old plan | Why it was dropped |
|---|---|
| M0 signature capture | Already done on 2026-12-20 |
| 9-byte, `88 08`, `88 b?` and plain PS/2 decoders | This pad does not use them |
| 25-entry signature table, vendor command state machines | The current probe and init already work on this pad |
| Loading all 709 registry settings | 151 are set here, and only a few affect the reported problems |
| Second gesture recognizer, Cirque logic, all 143 `MT_*` settings | Not used by this pad, or not needed for the chosen gestures |
| 124 vendor IOCTLs for `Apoint.exe` and `DellTPad.exe` | This project has its own settings app |
| New Linux kernel driver with built-in gestures | The kernel already supports this pad; gestures belong in libinput |
| "≥100% parity" and byte-for-byte equality | Not measurable, or not worth matching |

If a future capture shows this pad using one of these after all, add it back with
that evidence.

## Not covered here

Issues #11, #15, #16, #17 and #18 (settings app, installer, scripts and CI) are
tracked separately, apart from the missing tests picked up in M2.

## Next step

Build the M1 byte log and recorder. Installing the capture build is a separate step
that needs the owner's go-ahead and a restore point.
