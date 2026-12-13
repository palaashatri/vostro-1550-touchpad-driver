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
configuring; stream mode on with `EA`). v3+ uses EC command-mode
registers. **None of these command sequences is sent by this driver yet**
(Phase 2, `docs/ARCHITECTURE.md`).

## Unknowns specific to DLL0508 / Vostro 1550 (do not guess)

1. **Protocol version of this unit** (v1/v2/v3/…): determined only by
   running the E6/E7/EC probe on the hardware.
2. **"PinnacleAG" 9-byte mode:** the vendor INF section for DLL0508
   (`MouFilter_Inst_W8_Dell_M12_04` + `[PAG1p4_Multi.AddReg]`) writes
   `PinnacleAG_PacketSize=9`, and the vendor binary contains
   `pinnacle.c` / `pinna1p4.c` modules. This strongly suggests the
   vendor driver puts the device in an extended mode with 9-byte
   packets — but the bit layout of that mode is **not** the documented
   Linux v3 6-byte layout and must not be conflated with it. Establishing
   it requires REA/Ghidra decompilation evidence plus runtime packet
   capture (Phase 1 ring buffer); until then this project's decoder
   deliberately refuses 9-byte/PinnacleAG input.
3. **Coordinate maxima for this unit:** vendor registry reports
   `XResolution=1056`, `YResolution=800`. How those map to raw device
   coordinates in each mode requires capture/probe evidence.
4. **DualPoint/trackstick:** Vostro 1550 has two physical buttons and no
   trackstick in Dell's setup guide; treat stick/interleaved forms as
   irrelevant unless probing says otherwise.

## Verification status

- Decoder logic: 41 unit checks pass (hand-encoded vectors from the
  layouts above; see `tests/packet_tests.c`).
- DLL0508-specific mode/packet evidence: pending (REA/Ghidra analysis of
  `Apfiltr.sys` + on-hardware capture). See `docs/REA-ANALYSIS.md`.
