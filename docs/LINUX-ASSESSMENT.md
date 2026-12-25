# Linux assessment for Dell Vostro 1550 / DLL0508 (M7)

Assessment date: 2026-12-25. Source reviewed: `torvalds/linux` master
`drivers/input/mouse/alps.c` (via raw.githubusercontent.com). **Not yet tested
by booting Linux on this laptop** — items below are static source findings and
upstream patch candidates, to be confirmed with `tests/fixtures/` recordings.

## 1. Detection: already supported
`alps_identify()` in `alps.c` maps this pad's probed EC reply `88 07 9d`
(`ec[0]==0x88 && ec[1]==0x07 && ec[2] >= 0x90 && ec[2] <= 0x9d`) to
`alps_v3_protocol_data` (`ALPS_PROTO_V3`, "Pinnacle", 6-byte packets).
E7 `73 02 64` is not in `alps_model_data`, but the EC fallback handles it.
`alps_init()` sets `pktsize = 6`, semi-MT slots (`INPUT_MT_SEMI_MT`, 15×11
electrode maps), `ABS_PRESSURE` 0..127, and libinput provides tapping,
two-finger scrolling and multi-finger gestures on top of the MT points.

So **no new kernel driver is needed** for basic support — matching the owner's
revised plan ("Linux comes last and starts from the existing kernel driver").

## 2. Static differences vs the installed Dell driver (`docs/REA-VENDOR-RE.md` §6.0)

| Area | Linux `alps_decode_pinnacle()` / `alps_process_touchpad_packet_v3_v5()` | Dell `Apfiltr.sys` (`FUN_00023788` + `ApfGpDecodePosition`) |
|---|---|---|
| Position X/Y | Identical | Identical |
| Bitmap X/Y / finger count | Identical | Identical |
| Pressure | `p[5] & 0x7f` | `(p[5] & 0x3f) * 2` |
| Bitmap-packet test | `p[0] & 0x40` (`is_mp`); any position packet with `p0` bit 6 set is **discarded** (`if (f->is_mp) return;`) | `(p[3] & 0x0f) == 0x0f && (p[5] & 0xfc) == 0x40`; position packets with `p0` bit 6 set are still decoded, bit stored as `+0x316f` flag |
| Trackstick | `alps_probe_trackstick_v3_v7()` may set `ALPS_DUALPOINT` and register `/dev/input/...DualPoint Stick` | Vostro 1550 has no trackstick; vendor tracks `p5==0x3f` only |

Linux documents the `p0` bit 6 rejection as suspect data (e.g. a resting
palm), so whether discarding it is desirable on this pad needs M1 capture
evidence ("how often position packets have `p0` bit 6 set",
`docs/PARITY-PLAN.md` M1).

## 3. Upstream patch candidates (small, scoped)

1. **Narrow Pinnacle bitmap/pressure quirk for EC `88 07 9d`:**
   `priv->fw_ver` already stores the EC reply in `alps_identify()`. For
   `fw_ver[2] == 0x9d` (or a DMI quirk for Vostro 1550), let
   `alps_decode_pinnacle()` set `is_mp` from `(p[3] & 0x0f) == 0x0f &&
   (p[5] & 0xfc) == 0x40` and `pressure = (p[5] & 0x3f) * 2`, and remove the
   blanket `if (f->is_mp) return;` rejection for that quirk. Keep the global
   Linux behaviour unchanged for all other Pinnacle models.
2. **Trackstick false positive check:** if `alps_probe_trackstick_v3_v7()`
   succeeds on this unit despite no physical stick, suppress `ALPS_DUALPOINT`
   via the same DMI/quirk so no phantom stick input device is registered.
3. **Feel/tuning:** libinput (not the kernel) owns tap timing, two-finger
   scroll distance, natural scrolling and pinch. Reuse `tests/fixtures/`
   recordings from M1 as evidence for any libinput quirk or config change.

## 4. Next steps requiring hardware
- Boot a current Linux release on this Vostro 1550, unmodified, and list real
  problems (pointer accuracy, taps, scroll distance, phantom stick device,
  frequency of `p0` bit-6 position packets).
- Submit small targeted patches to `linux-input` (`alps.c`) and/or libinput
  with the M1 recordings attached. Do **not** port the Windows gesture state
  machine into the kernel; libinput already implements those gestures.

## 5. Clean-room/licence boundary
Linux `alps.c` is GPL-2.0-only and this project is MIT; no code is copied
between the two. This document records interoperability facts and upstream
patch directions only.
