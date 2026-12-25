# ALPS PS/2 protocol — what is known, implemented, and still unknown

Sources for packet layouts: Linux kernel documentation "ALPS touchpad
protocol" and `drivers/input/mouse/alps.c` / `alps.h` / `psmouse.h`
(torvalds/linux). Hardware packet layouts are functional interoperability
facts; this project implements them clean-room from those public sources.
See `docs/HARDWARE.md` for this machine's verified identification.

## Identification must be probed, never assumed

No public source maps ACPI ID `DLL0508` to a protocol version, E7
signature, or coordinate range. The kernel abandoned ACPI-ID probing
because the ID↔hardware mapping is many-to-many. Identification is:

1. **E6 report** (`E8-E6-E6-E6-E9`): CRC-style check
   `(e6[0]&0xf8)==0 && e6[1]==0 && (e6[2]==10 || e6[2]==100)` confirms an
   ALPS device (low 3 bits of byte 0 are button presses in this reply).
2. **E7 report** (`E8-E7-E7-E7-E9`): 3-byte model signature matched
   against a model table.
3. **EC command mode** (`EC-EC-EC-E9`, exit with `EA`): reply family
   (`88 07 xx` = v3 Pinnacle for xx in 0x90–0x9D, `88 08 xx` = v3
   Rushmore, `73 01/02 xx` with E7 `73 03 50` = v5 Dolphin, etc.) plus
   nibble-encoded register access on v3+ (`alps.c` table: address
   nibbles sent as legal PS/2 commands, read via `E9`).

`alps_classify()` in `driver/shared/alps_decoder.h` implements the
kernel's documented fallback classification and returns
`ALPS_PROTO_UNKNOWN` whenever evidence is inconclusive. Callers must
then use plain PS/2 pass-through.

## Implemented decoders (unit-tested, `tests/packet_tests.c`)

| Protocol | Packet | Sync check | Reported range |
|---|---|---|---|
| v1 | 6-byte absolute | `(p0&0xf8)==0x88`, p1–p5 bit7=0 | 1023×767 |
| v2 | 6-byte absolute | `(p0&0x88)==0x88`, p1–p5 bit7=0 | 1023×767 |
| v3 "Pinnacle" position | 6-byte | `(p0&0x8f)==0x8f`, p1–p5 bit7=0 | 2000×1400 |
| v3 bitmap (semi-MT) | follows position with `mt` set; `p0&0x40` | as above | 15×11 finger map |
| v3 trackstick | `p5==0x3f` marker | as above | recognized, not decoded |

Decode formulas (kernel-documented):

- **v1:** `x = p1 | ((p0&0x07)<<7)`, `y = p4 | ((p3&0x07)<<7)`,
  `l = p2&0x10`, `r = p2&0x08`.
- **v2:** `x = p1 | ((p2&0x78)<<4)`, `y = p4 | ((p3&0x70)<<3)`,
  pad `L/R/M = p3 bits 0/1/2`, `ges = p2&1`, `fin = p2&2`, `z = p5`.
- **v3 position:** `x = ((p1&0x7f)<<4)|((p4&0x30)>>2)|((p0&0x30)>>4)`,
  `y = ((p2&0x7f)<<4)|(p4&0x0f)`, pad buttons `p3 bits 0/1/2`,
  `mt = p4&0x40`, `z = p5&0x7f`.
- **v3 bitmap:** `fingers = (p5&3)+1`,
  `x_map = ((p4&0x7e)<<8)|((p1&0x7f)<<2)|((p0&0x30)>>4)`,
  `y_map = ((p3&0x70)<<4)|((p2&0x7f)<<1)|(p4&0x01)`.

v1/v2 absolute-mode entry (kernel-documented "knock" sequences):
disable/enable toggling (`4×F5` then `F4`, then `F0` SETPOLL while
configuring; stream mode on with `EA`). This driver does not send the
v1/v2 sequences. v3+ uses EC command-mode registers; the transform build
sends the Linux v3 register init when it is triggered (`docs/PHASE2.md`).

## This unit (Vostro 1550, `DLL0508`)

1. **Protocol: ALPS v3 "Pinnacle".** Read from the hardware on
   2026-12-20: E7 = `73 02 64`, EC = `88 07 9d` (`docs/LEDGER.md` §1).
   Linux `alps_identify()` maps the same reply to v3.
2. **Packet size: 6 bytes.** The driver runs this pad in Linux v3 6-byte
   mode, and static analysis shows the vendor driver frames it as 6 bytes
   too. The INF's `PinnacleAG_PacketSize=9` is a device-family default
   and does not put this pad in a 9-byte mode (`docs/REA-VENDOR-RE.md`
   §3.2 and §6.0). Vendor-mode packets have not been captured yet.

Still unknown:

3. **Coordinate maxima for this unit:** vendor registry reports
   `XResolution=1056`, `YResolution=800`. How those map to raw device
   coordinates in each mode requires capture/probe evidence.
4. **DualPoint/trackstick:** Vostro 1550 has two physical buttons and no
   trackstick in Dell's setup guide; treat stick/interleaved forms as
   irrelevant unless probing says otherwise.

## Vendor packet modes (REA/Ghidra evidence from `Apfiltr.sys`)

Decompiled with REA 7.1.0 + Ghidra 12.2 (`decompile-all`: 840 selected,
782 written, 0 failed; `evidence/decompiled-apfiltr/functions/`).
Function names below are Ghidra `FUN_<addr>` labels; formulas are
transcribed from pseudocode (subject to the Ghidra 12.2.0
`ghidra-9996` caveat for switch-heavy code — the dispatchers here are
if-chains, but treat all of this as decompiler output, not source).

Per-byte dispatcher `FUN_0001e330` routes by probe-signature bytes
stored at devExt+0x101..0x103.

**This pad (`88 07 9d`) takes neither of the first two paths below.** The
GP branch tests byte `+0x103` first: only `0x89`/`0x8a` reach
`FUN_0001e198`; everything else, including `0x9d`, goes to
`FUN_00023788`, which uses fixed 6-byte packets with the Linux v3
position and bitmap layouts. Details: `docs/REA-VENDOR-RE.md` §6.0.

- **Signature `(b0==0x88) && ((b1&0xb0)==0xb0)` → MT collector**
  `FUN_0006b0e8` (buffer `DAT_844a8`): sync requires
  `(b0&0x48)==0x48`, `(b3&0x48)==0x48`, `b2` bit6 clear, `b5` bit6
  clear (index state %6); 3 sync failures → quarantine state 10.
  Decoder `FUN_0006b1f8` (GP/MT):
  - packet ID (devExt+0x9500) from `p4` bit6 (id2), `p4` bit0 (id3),
    `p0` bit4 (id4), `p1` bit6 (id5); id6 dispatch exists (assignment
    site not located in the read range — unresolved minor point).
  - `F1x = (((p2&0x3f)*2|(p2&0x80))<<4) | (p3>>1&0x18 | p3&7)`
  - `F1y = (p1<<3)|(p0&7)`, then `F1y = 0x7ff - F1y` (11-bit invert)
  - `F2x = (((p4&0x3f|p3&0x80)*2|(p4&0x80))<<3)` + id-specific low-bit
    patches; `F2y = (((p5&0x3f)*2|(p5&0x80))<<3)` + patches, then
    `F2y = 0x7ff - F2y`
  - `Rest` flags = `p0` bits 4,5; `Btn = p0>>7` (bit7);
    finger count `(p5&3)+1` (set in the id3 branch).
  - SP (trackstick) sub-decoder in the same function:
    `X = ((p3<<2 ^ p2)&0x40)^p2`, `Z = ((p3>>1 ^ p5)&0x40)^p5`,
    `Y = (p3&0x20)*2 | (p3&7) | (p4&0xb8)` — Vostro 1550 has no stick.
- **Byte 3 is `0x89`/`0x8a` → GP collector** (buffer `DAT_84330`): first byte must
  satisfy `(b&0x8f)==0x8f`, later bytes bit7 clear; store index is
  `state & 0xf`, state advances `% PacketSizeField` in `FUN_0001e198`.
  Completion handlers:
  - Signature `(0x88, 0x08 → +0x800 | (b1&0xb0)==0xb0 → word)` nonzero
    → `FUN_000682d0`: hardcoded 6-byte framing; `(p3&0xf)==0xf &&
    (p5&0xc0)==0x40` → bitmap helper `FUN_0006891c`, else position
    decode `FUN_0001d390`; `p5==0x3f` → stick flag.
  - Signature zero → `PacketSize`-length framing (complete at index
    7/8 when `index+1==PacketSizeField`) → `FUN_0001d9b4`:
    `FUN_0001d390` position decode + `FUN_0001dac0` bitmap assembly
    (13-bit sliding window `((byte[i+1]&0x3f)<<7)|(byte[i]&0x7f)`
    accumulated across packets by phase counter at devExt+0x3168).

`PacketSizeField` (devExt+0x158): defaults 6 (three init functions) or
8 (`FUN_000408cc` init), overridden by registry `PinnacleAG_PacketSize`
(read at `FUN_00020a18`/`FUN_00041924`; DLL0508 INF value = 9). Its low
two bits select the `FUN_0001d390` byte-index variant
(`iVar4=(size&3)!=0 ? 4:3` coord byte, `iVar5=3/4` button byte); 9
selects the same variant as 6.

`FUN_0001d390` GP position decode. X and Y are identical to Linux v3
(the X low bits are `p0` bits 5-4); only Z differs, `(p5&0x3f)*2`:

```
X = (((byte[iVar4]&0x30) | (p0>>2 & 0xc)) >> 2) | ((p1&0x7f)<<4)
Y = (byte[iVar4]&0x0f) | ((p2&0x7f)<<4)
Z = (p5&0x3f)*2
```

Button-byte packing in both helpers is internal (devExt+0x3082/0x301c
bit shuffles); a clean L/R/M mapping for vendor modes is **not**
claimed here. Coordinate maxima for vendor modes are likewise not
asserted — `XResolution=1056/YResolution=800` scaling between raw
coords and `MOUSE_INPUT_DATA` was not traced end-to-end.

## Refinement from the GhidraMCP + REA second pass (2026-12-25)

A deeper pass on the live installed `Apfiltr.sys` using **REA 7.1.0** and
**GhidraMCP 2.0 + Ghidra 12.2** (see `docs/REA-VENDOR-RE.md`; the raw evidence
files are kept locally, not in this repository) resolves several of the
unknowns above and corrects one earlier conflation:

- **E7 signature table** (`0x81750` / flags `0x817a0`, 25 entries) and
  `SupportDevices` bitmask (`devExt+0x78`, INF `0x003fffff`) govern which
  init profile (6 records at `0x818b0`) and command state machine run.
  This pad's `73 02 64` gives flags `0x800414ad` and init profile 0. The INF's
  `Target_ID` (`73 02 50`) is a family default, not this pad's signature.
- **EC signature bytes** `devExt+0x101..0x103` select the packet path:
  `88 b? xx` (`b&0xb0==0xb0`, `APF\T3B`) = 6-byte MT two-finger collector;
  `88 08 xx` (`APF\T3S`) = fixed 6-byte GP;
  `88 07 89`/`88 07 8a` = `PacketSize` framing (the 9-byte mode);
  other `88 07 xx`, **including this pad's `88 07 9d`** (`APF\AGP`) = 6-byte GP.
- **9-byte mode, not used by this pad:** a **16×12 semi-MT touch bitmap**
  accumulated over 3 packets by `ApfGpAssembleTouchBitmap` (`0x1dac0`).
- **Registration surface**: 709 unique registry value names (786 call sites),
  of which 151 are set on this machine, and 124 vendor IOCTLs
  (`0xD8262408..0xD8262B0C`).

The signature bytes were observed on hardware. The vendor code paths above are
static analysis and still need a capture (`docs/PARITY-PLAN.md`, M1).

## Verification status

- Decoder logic (Linux-documented layouts): 41 unit checks pass (see
  `tests/packet_tests.c`).
- Vendor-mode layouts above: REA/Ghidra decompilation evidence only;
  no hardware capture yet. See `docs/REA-ANALYSIS.md`.
- Hardware (2026-12-13): observe-only filter validated live (loads,
  basic input passes, gestures absent by design). See `docs/BUILD.md`
  validation log.
- Hardware (2026-12-20): signature read (E7 `73 02 64`, EC `88 07 9d`), v3
  register init succeeded, and pointer, buttons, vertical two-finger scroll and
  taps worked, though taps were imprecise. See `docs/LEDGER.md` §4.
