# Phase 2 design — probe, mode-init, transform (evidence-based)

Status: **Phase 2a/2b-v3 implemented and running (v3 register init + GP
transform, taps, two-finger scroll). Remaining 2b items (v1/v2 knock, MT/bitmap
decode, edge scroll, resume re-init, vendor-parity tuning) are tracked in
GitHub issue #19.** Note: the probe arm is consumed inside the bring-up work
item, which is started only by the control-device IOCTL (`\\.\Dll0508Bringup`),
not by `EvtDeviceAdd`/the hook IOCTL as described below.
v0.1 (observe-only) is validated on hardware; this document is the
blueprint for making gestures/scrolling work. Every byte sequence below
was extracted from REA/Ghidra decompilation of `Apfiltr.sys` plus direct
`.data` reads from the binary (VA mapping: Ghidra addr = file VA +
0x10000, verified against the UTF-16 `PinnacleAG_PacketSize` string).

> ✅ **Safety hold update (2026-12-16):** the blue screen is explained.
> Commit `f8bae14` called `WdfFdoInitWdmGetPhysicalDevice(DeviceInit)`
> **after** `WdfDeviceCreate`; the framework consumes `DeviceInit`, so
> this is a KMDF DeviceInitAPI violation (`0x10D` WDF_Violation). The
> probe also ran automatically at every boot, which turned it into a
> boot loop. Root cause, evidence, and every contributing commit:
> `docs/DISCOVERY-WDF-VIOLATION.md`.
>
> The fatal call and the whole instance-ID capture are removed. The
> probe is now one-shot: a `ProbeOnConnect` DWORD under the driver's
> service `Parameters` key is read, cleared, and flushed in
> `EvtDeviceAdd` **before any command**, and the work item is created
> only when that arm was consumed. The probe build is implemented and
> CI-compiled but has **not** been re-tested on the live machine;
> transform stays gated off. Use `tools/probe-run.ps1` if and when a
> hardware run is scheduled.

## Vendor command machinery (how Apfiltr talks to the device)

- **Send helper** `FUN_00047970` (`Apf_SendCmdBytes`, isrsub.c): PASSIVE
  only (asserts `KeGetCurrentIrql() == PASSIVE_LEVEL`). Copies 1 command
  byte to a pool buffer, sets pending flag devExt+0x90, calls
  `FUN_0004fab4`, then issues a WDF internal IOCTL
  (`0xf3fc7` ≈ `IOCTL_INTERNAL_I8042_MOUSE_WRITE_BUFFER`,
  `CTL_CODE(FILE_DEVICE_MOUSE, 0xFF1, METHOD_NEITHER, FILE_ANY_ACCESS)`
  = 0xF3FC4) to the lower target (devExt+0x28) with optional timeout
  (`param * -10000` 100ns units). Refuses while `Support_XPaint` busy.
  → Our equivalent: `WdfIoTargetSendInternalIoctlOthersSynchronously`
  (KMDF 1.31, verified in headers).
- **ISR send** `FUN_0004f584` (`Apf_IsrWritePort`): drops byte if IBF
  watch active and port busy; writes via saved `IsrWritePort` callback
  (devExt+0x48 function table), with AMPX framing split
  (`FUN_00047b3c`, 0xd3/0xf0 style) when enabled.
- **Command queue** (stride 5 at devExt+0x7464): entry =
  `[cmd, replylen, reply...]`; count +0x7450, index +0x7454, received
  +0x7458, active +0x745c. ISR consumer `FUN_0004f018` copies replies
  into entry+2.. until `received == replylen`, then advances; queue
  exhaustion → substate 0x3bb + completion.
- **Resend pair** (not a table): devExt+0xd0 = registry `ResendCmdSet`
  flag (default 0); +0xd4/+0xd8 = saved (substate, byte) snapshot taken
  by starters when enabled, restored on RESEND/FAILURE/INVALID.
- **Reset machine** `FUN_00047c4c`: reply codes −6 (ACK) advance via
  `FUN_0004f584`; −4/−2 (RESEND) retry (counter +0xc4 vs `MouseResendMax`
  +200, default 4) restoring the resend pair; other replies → INVALID
  RESPONSE (substate 0xaf0 + compensation retries) or full restart
  (byte 0xff, substate 2). Special deferral substates
  {0x848, 0xa29, 0xa5b} wait via timer (+0x7810) before sending.

### Probe table `DAT_00082af0` (stride 8: `[count, cmd0..cmd6]`)

Built into the queue by `FUN_0001b868` (replylen map: 0xE9→3, 0xF2→1,
else 0). Extracted entries (others follow the F3 sample-rate pattern):

| Idx | Commands | Meaning |
|---|---|---|
| 0 | `E7 E7 E7 E9` (E9 replies 3) | E7 model-signature probe |
| 1 | `E7 E7 E7 EC` | E7 + EC entry attempt |
| 2 | `E6 E6 E6 EC` | E6 + EC entry attempt |
| 3 | `EC EC EC E9` (3) | EC command-mode report (signature writer `FUN_0001bf00`) |
| 4 | `EA` | Exit command mode (stream on) |
| 5 | `EA EA E9` (3) | E9 report after EA |
| 6 | `F0 F0 E9` | Poll-mode report |
| 7 | `E6 E6 E9` (3) | E6 identify probe (signature writer `FUN_00011a04`) |
| 8 | `F5 EA EA F2` (F2 replies 1) | Disable + status read |
| 0x13–0x15, 0x26, 0x33–0x36, 0x3b–0x3c, 0x50–0x51, 0x61–0x63 | `EA/F0 ×2, F3 rate, F3 rate` | Sample-rate sets (F3 vals: 0A=10, 14=20, 28=40, 3C=60, 50=80, 64=100, C8=200) |

Verbatim queue-builder sequences found in callers:
`FUN_00060210` param2=1 → `EA EC EC EC E9`(3) (EC entry + read),
param2=0 → `EA`; `FUN_0001b650` → `EA` (via above), `F3 50, E6, E8 03`,
then `F5`/`F4` per `TPOnOffStatus`; `FUN_00033d8c` preamble
`(F5,0),(E6,0)`; reset starters choose first byte `F5` (most),
`E6` (DAT_811df, `FUN_000344b0` path), or `FF`/`E2`/`E7` by registry
flags (`SendCmdBeforeReset`, `SendF5CmdInstFFCmd`, `SendE2B9CmdBeforeReset`).

Signature bytes devExt+0x101..0x103 are written **only** by probe
index 7 (`FUN_00011a04`, E6 replies → also +0x15c/+0x160 triples) and
index 3 (`FUN_0001bf00`, EC replies). Decode everywhere:
`0x88,0x07→id=b2`, `0x88,0x08→id=b2+0x800`, `(b1&0xb0)==0xb0→id=word`;
signature also selects registry profiles `APF\T3B/T3S/AG/AGP`
(`FUN_00020a18`).

## Phase 2a — probe-only build (next implementation step)

Goal: learn this unit's E6/E7/EC signature on hardware, changing nothing
else. The touchpad must keep working after the probe.

1. ISR hook gains a probe-collect state (in addition to observe ring):
   while `ProbeState == 1`, skip ACK `0xFA` and RESEND `0xFE`, append
   other bytes to the reply buffer, and signal the probe event when the
   exact expected count arrives. Device is `F5`-disabled during probing,
   so no motion packets pollute replies.
2. The probe runs only when the one-shot `ProbeOnConnect` registry arm
   was present. `EvtDeviceAdd` reads DWORD `ProbeOnConnect` from
   `HKLM\SYSTEM\CurrentControlSet\Services\Dll0508Filter\Parameters`,
   writes 0, and `ZwFlushKey`s it **before** creating the work item.
   The work item is enqueued from `IOCTL_INTERNAL_I8042_HOOK_MOUSE`
   (device stack ready) and only once per arming. Probe thread (PASSIVE):
   `F5` (disable) → entries [7:E6×2+E9, 0:E7×3+E9, 3:EC×3+E9] with
   per-entry reply waits (timeout ~500ms, abort on failure) →
   `EA` (exit/stream) → `F4` (enable, always, even on failure).
   Sends via `WdfIoTargetSendInternalIoctlSynchronously` with
   `IOCTL_INTERNAL_I8042_MOUSE_WRITE_BUFFER`. The documented
   `InputBufferLength > 1` wording does not match this stack's working
   vendor driver: `Apf_SendCmdBytes` (`evidence/decompiled-apfiltr/
   functions/0x47970.c`) allocates 1 byte and sends the same IOCTL
   (`0xf3fc7`), so the 1-byte request is retained as vendor-proven.
3. Classify with existing `alps_classify()` + E6 check; `DbgPrint`
   signature bytes + class; store `ctx->Proto` for diagnostics. The
   probe never sets `TransformActive`, so transform stays off.
4. Results go to the driver's own `Parameters` key as
   `Dll0508ProbeE6/E7/EC/Class/E6Valid/Stage/Status/Result` (no PDO,
   no `DeviceInit` access after `WdfDeviceCreate`). Success criterion:
   signature bytes in the key + touchpad still works normally after the
   probe. Failure recovery: reboot (the arm is already cleared, so the
   probe will not repeat) or roll back the package.

## Phase 2b — mode-init + transform

1. Enter absolute mode per probed family (kernel-documented knock for
   v1/v2: `F5×4,F4` (+`F0` while configuring); v3+: EC command-mode
   registers via nibble encoding — vendor queue/register sequences
   above are the reference, including sample-rate entries).
2. ISR hook consumes packets only when `ctx->TransformActive` is set
   (Phase 2b mode-init) and `alps_proto_has_decoder(ctx->Proto)` is
   true: GP 6-byte decode (`FUN_0001d390` formulas in
   `docs/PROTOCOL.md`, incl. the `PacketSize&3` variant switch), MT
   decode (`FUN_0006b1f8`: F1/F2/Rest, Y inverted `0x7ff-`), bitmap
   accumulation (`FUN_0001dac0` sliding window / `FUN_0006891c` 16×12
   maps). Setting `TransformActive` without the mode-init is forbidden.
3. Report via saved `QueueMousePacket(CallContext)`:
   relative deltas (Y inverted vs ALPS) or `MOUSE_MOVE_ABSOLUTE`
   scaled `value*0xFFFF/max`; buttons from transition tracking.
4. Scrolling: two-finger (F1+F2 from MT/GP bitmaps) and edge zones
   (active-area thresholds) synthesize `MOUSE_WHEEL`/`MOUSE_HWHEEL`
   in the service callback — the features missing in v0.1.
5. Any decode failure / unknown mode → pass-through fallback, always.

## Risks (explicit)

- Wrong write-buffer framing → probe commands ignored or device upset
  until reboot; mitigated by F4-restore-on-all-paths + rollback package.
- ACK/resend bytes interleaved with replies → probe-collect must skip
  0xFA and bound counts (vendor queue does the same via replylen).
- i8042prt init race at connect time → probe triggered from the hook
  IOCTL (stack ready), never from EvtDeviceAdd.
- Repeating a boot-time probe after a bugcheck → eliminated by the
  one-shot `ProbeOnConnect` arm, read/cleared/flushed before sends
  (`docs/DISCOVERY-WDF-VIOLATION.md`).
- Ghidra-9996: switch-heavy reset dispatch may mis-decompile; every
  sequence above was cross-checked as immediates in multiple callers,
  but hardware log (Phase 2a) is the ground truth before Phase 2b.
