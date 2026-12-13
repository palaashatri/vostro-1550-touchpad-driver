# Dell Vostro 1550 Touchpad Driver (DLL0508) — open-source replacement

A clean-room, open-source Windows driver for the **Dell Touchpad** in the
**Dell Vostro 1550** (`ACPI\DLL0508`, Alps Electric, PS/2), reverse-engineered
with [REA](https://github.com/morluto/rea) from the installed vendor driver
and rebuilt from public protocol documentation.

The vendor stack on this machine is:

```
mouclass → ApfiltrService (Alps KMDF filter) → i8042prt → ACPI\DLL0508
```

This project replaces the Alps filter in the **same stack position** with an
original KMDF filter (`Dll0508Filter`), keeping Microsoft's `i8042prt` PS/2
port driver as the function driver.

## Status

| Piece | State |
|---|---|
| Hardware identification (Vostro 1550, DLL0508, stack, INF) | ✅ Verified live — `docs/HARDWARE.md` |
| REA analysis of vendor `Apfiltr.sys` (PE triage + Ghidra decompile-all, 782 functions) | ✅ Evidence in `evidence/` + `docs/REA-ANALYSIS.md` |
| ALPS packet decoders (Linux-documented v1/v2/v3) | ✅ Implemented + unit-tested (41 checks) |
| Vendor packet layouts (GP 6-byte + MT/PinnacleAG) | ✅ Transcribed from decompilation — `docs/PROTOCOL.md` |
| KMDF filter driver | ✅ v0.1 **observe-only**: hooks the i8042prt extension points, logs raw bytes, changes no input behavior. Built with MSVC + WDK 26100 (KMDF 1.31), test-signed |
| Runtime probing (E6/E7/EC) + packet transform | 📐 Next phase — designed, classifier implemented, commands not yet sent |
| On-hardware install validation | ✅ Validated 2026-12-13 on the Vostro 1550: test-signed install loads (`mouclass → Dll0508Filter → i8042prt`), basic movement/clicks pass through; gestures/scrolling absent in observe mode (by design — they need Phase 2). Rollback restores the vendor stack. Details in `docs/BUILD.md` |

v0.1 is intentionally observe-only: installing it must not change pointer
behavior vs. stock. Transforming packets before the device's runtime mode is
probed on hardware would risk exactly the desync failures this design avoids.

## Quick start (install the test-signed driver)

Prerequisites: Windows 10 x64 (build 19041+) with the Dell Touchpad
(`ACPI\DLL0508`), an **elevated** PowerShell, a USB mouse attached, and a
System Restore point.

```powershell
# 1. Enable test signing (development machines only), then REBOOT:
bcdedit /set testsigning on

# 2. (after reboot) Install - trusts the bundled test cert, runs pnputil,
#    prints the device stack for verification:
powershell -ExecutionPolicy Bypass -File .\installer\install-driver.ps1

# 3. Move your finger on the touchpad and click.
#    Observe-only v0.1 behaves exactly like stock.

# 4. Roll back to the vendor driver at any time:
powershell -ExecutionPolicy Bypass -File .\installer\uninstall-driver.ps1
#    add -DisableTestSigning to also leave test mode (reboot after).
```

> ⚠️ Test signing is a development feature: it loads only test-signed
> drivers and shows a Test Mode watermark. Production deployment requires
> Hardware Dev Center (WHCP/attestation) signing — see `docs/BUILD.md`.
> Never test an input filter driver without a fallback pointer device.

Release zip (installer + signed package + docs) is built by
`tools/make-release.ps1` and by the GitLab pipeline (below).

## Settings application

`app\TouchpadSettings.exe` (in the release zip; source in `app/src/`,
built by `app\build-settings.cmd`) mirrors the vendor Dell Touchpad
utility panels — Device Select, Button Settings, Single-Finger /
Two-Finger / Multi-Finger Gestures, Touchpad Settings, External Mouse
Settings, taskbar-icon toggle, Version (shows Phase-2a probe results
when present). It persists to `HKLM\SOFTWARE\Dell0508Filter\Settings`;
driver-side values are consumed by the Phase 2 transform build
(double-click speed / button swap apply immediately via Windows mouse
settings; device enable/disable also tries `pnputil` when elevated).
Run it elevated (`install-driver.ps1` flow) to write HKLM settings.

## Build from source

- Visual Studio 2022 Build Tools (VC++ workload) + Windows SDK/WDK **26100**
  (KMDF 1.31 is pinned in headers, lib dir, and INF — the 26100 default
  stub 1.33 won't load on Windows 10 19044).
- `driver\build.cmd` compiles + links `Dll0508Filter.sys`
  (`/ENTRY:FxDriverEntry`, `WdfDriverEntry.lib` 1.31).
- Catalog/sign: `inf2cat /os:10_VB_X64,10_GE_X64`, then `signtool` with a
  test certificate (full steps in `docs/BUILD.md`).
- Decoder tests (any C99 compiler): `cl tests\packet_tests.c` or
  `zig cc -std=c99 -Wall -Wextra -o packet_tests.exe packet_tests.c`,
  then run it → `41 checks, 0 failures`.

## GitLab release pipeline

`.gitlab-ci.yml` defines build → test → package → release jobs. Building a
KMDF driver requires a **self-hosted Windows runner** with VS2022 + WDK 26100
(tag `windows`); GitLab SaaS shared runners cannot build it. Mirror/import
this repo to GitLab, register such a runner, and push a tag (`v*`) to produce
a GitLab Release with the packaged zip. On GitHub the file is inert until
mirrored.

## How REA was used

REA ("Reverse Engineer Anything", `rea-agents` 7.1.0) provided the evidence
harness: hash-bound PE import/certificate triage, Ghidra 12.2 provider
(doctor-validated with Temurin JDK 25), string search/xrefs, and a
`decompile-all` dump (840 functions selected, 782 written). All commands,
outputs, and caveats (incl. the Ghidra 12.2.0 `ghidra-9996` defect) are
logged in `docs/REA-ANALYSIS.md`; raw Evidence JSON is in `evidence/`.
The proprietary vendor binary itself is **not** redistributed (git-ignored
local analysis copy only).

## Repository layout

- `driver/src/` — KMDF filter source (`Dll0508Filter.c/.h`)
- `driver/shared/alps_decoder.h` — portable C99 ALPS decoder + probe classifier
- `driver/inf/` — INF matched to `ACPI\DLL0508` only
- `driver/build.cmd` — reproducible MSVC/WDK build
- `installer/` — user-facing install/uninstall scripts + test cert (public key)
- `tests/packet_tests.c` — decoder unit tests
- `docs/HARDWARE.md` — live machine evidence (PnP IDs, stack, registry, INF)
- `docs/ARCHITECTURE.md` — stack design, phases, safety rules
- `docs/PROTOCOL.md` — Linux-documented + vendor packet layouts, unknowns
- `docs/BUILD.md` — build, test-sign, install, rollback (incl. WinRE rescue)
- `docs/REA-ANALYSIS.md` — exactly how REA was used and what it produced
- `evidence/` — REA Evidence JSON + derived strings (no vendor binary)
- `tools/Get-TouchpadHardware.ps1` — reproduce the hardware evidence
- `tools/make-release.ps1` — build the release zip

## License

MIT — see `LICENSE`. Packet layouts are implemented from public Linux kernel
documentation (`drivers/input/mouse/alps.c`) and from REA-decompiled vendor
behavior facts; the filter follows Microsoft's documented i8042prt contract
(Moufiltr sample pattern). No Alps/Dell code or binary is included.
"Dell"/"Alps" names are used descriptively; no affiliation.
