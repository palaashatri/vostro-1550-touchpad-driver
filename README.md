# Dell Touchpad (DLL0508) open-source driver

An open-source Windows driver for the **Dell Touchpad** in the Dell
Vostro 1550 (`ACPI\DLL0508`, Alps Electric, PS/2), reverse-engineered
with [REA](https://github.com/morluto/rea) from the installed vendor
driver and rebuilt clean-room from public protocol documentation.

## Status (honest, evidence-based)

| Piece | State |
|---|---|
| Hardware identification | ✅ Verified on the target machine (`docs/HARDWARE.md`) |
| REA analysis of vendor `Apfiltr.sys` | ✅ REA 7.1.0 PE inspections run; Ghidra lane documented in `docs/REA-ANALYSIS.md` |
| ALPS packet decoders (v1/v2/v3) | ✅ Implemented + 41 unit tests pass (`driver/shared/alps_decoder.h`) |
| KMDF filter driver | ✅ v0.1 **observe-only** build: installs in the vendor filter's stack position, logs raw bytes, changes no input behavior (`driver/src/`) |
| Runtime protocol probing (E6/E7/EC) | 📐 Designed; classifier implemented, command sequences not yet sent (`docs/PROTOCOL.md`) |
| Packet transform / absolute mode | 📐 Code path present behind compile-time flags, inert until probing + PinnacleAG layout are established from capture evidence |
| DLL0508-specific packet layout | ❓ Unknown yet — vendor uses a 9-byte "PinnacleAG" mode; see `docs/PROTOCOL.md` |

No protocol version is ever guessed for this device: the driver falls
back to plain PS/2 pass-through until runtime probing identifies it.

## Layout

- `driver/src/Dll0508Filter.c/.h` — KMDF upper filter over `i8042prt`
  (Moufiltr contract: `IOCTL_INTERNAL_MOUSE_CONNECT` +
  `IOCTL_INTERNAL_I8042_HOOK_MOUSE`).
- `driver/shared/alps_decoder.h` — portable C99 ALPS v1/v2/v3 packet
  decoder + E6/E7/EC classifier (shared by kernel driver and tests).
- `driver/inf/Dll0508Filter.inf` — matches `ACPI\DLL0508` only.
- `tests/packet_tests.c` — decoder unit tests: `zig cc -std=c99 -Wall
  -Wextra -o packet_tests.exe packet_tests.c && packet_tests.exe`
  → `41 checks, 0 failures`.
- `docs/HARDWARE.md` — live PnP/registry/stack evidence from the machine.
- `docs/ARCHITECTURE.md` — stack design, phases, safety rules.
- `docs/PROTOCOL.md` — packet formats, probe design, explicit unknowns.
- `docs/BUILD.md` — WDK build, test-signing, install, rollback.
- `docs/REA-ANALYSIS.md` — exactly how REA was used and what it produced.
- `evidence/` — REA Evidence JSON + derived strings from the vendor
  binary (the proprietary `.sys` itself is **not** redistributed).

## Why REA?

REA is agent/terminal reverse-engineering tooling (MCP + CLI over
Ghidra/Hopper/IDA and built-in PE parsers), not a driver framework.
Here it was used as the evidence-producing harness around the vendor
binary: hash-identified PE triage first, then the Ghidra provider lane
for decompilation. All claims in `docs/` trace to either live system
queries or saved REA Evidence files.

## License

MIT (see `LICENSE`). Packet layouts are implemented from public Linux
kernel documentation (`drivers/input/mouse/alps.c`); the Windows filter
follows Microsoft's documented i8042prt filter contract. No vendor
(Alps/Dell) code, binary, or INF content is included. "Dell"/"Alps"/
"Touchpad" names are used descriptively for hardware identification;
no affiliation.

Build/install instructions: [`docs/BUILD.md`](docs/BUILD.md). Keep a
USB mouse attached when testing input drivers.
