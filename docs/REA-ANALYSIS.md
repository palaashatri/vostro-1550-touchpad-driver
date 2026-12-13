# REA analysis log — vendor `Apfiltr.sys` (Alps 8.1200.101.218)

## What REA is (and is not)

REA ([github.com/morluto/rea](https://github.com/morluto/rea), "Reverse
Engineer Anything") is agent/terminal reverse-engineering tooling: an
MCP server + CLI (`rea`, npm package `rea-agents`) that brokers access
to decompilation engines (Ghidra/Hopper/IDA/Kuna) and ships built-in
static parsers for many formats. It is **not** a driver framework or
SDK; the kernel driver in this repo is written against the Windows
Driver Kit from the protocol facts REA's evidence helps establish.

Used here: `rea-agents` **7.1.0** (npm `latest` at time of analysis),
run from a workspace-local install — deliberately *not* the guided
`rea setup` flow, so no agent/MCP configuration on this machine was
changed (REA documents one-off/local CLI use as not altering agent
registrations). Portable toolchains were kept inside this workspace's
`tools/` directory (git-ignored); nothing was installed system-wide
and no elevation was used.

## Target identity (hash-bound evidence)

| Fact | Value | Source |
|---|---|---|
| File copied for analysis | `C:\Windows\System32\drivers\Apfiltr.sys` → `evidence\target\` | live system |
| Size | 497,968 bytes | REA `inspect-pe-imports` artifact block |
| SHA-256 | `240bdbb2d9f97333bd78306ffbd56c1eb0dc2b5fed045ec2b6736155b36a97f5` | REA subject identity + `Get-FileHash` (identical) |
| Format | PE32+, amd64, image base `0x10000` | REA `inspect-pe-imports` |
| Imports | `ntoskrnl.exe` (52 functions), `HAL.dll` (2), `WDFLDR.SYS` (4) | REA `inspect-pe-imports` |
| Import hash (pefile/md5) | `0ec0ea2c14b432335df49e0fbeaee6df` | REA `inspect-pe-imports` |
| Notable imports | `IoAttachDeviceToDeviceStack`, `IoGetDeviceObjectPointer`, `IoGetDeviceProperty`, `KeSynchronizeExecution`, `Rtl*RegistryKey/Value` | REA `inspect-pe-imports` |

The import profile (WDFLDR binding + `IoGetDeviceObjectPointer`, which
the strings show opening `\Device\8042PRTCTRL`) is consistent with a
KMDF upper filter that sends PS/2 commands through i8042prt's control
device — the same architecture this project implements.

## REA commands run (provider-free PE triage)

Node: portable **v24.22.1** (`node-v24.22.1-win-x64.zip`, workspace
local). Its SHA-256
(`d2046d28c2c3dcd211ac5145c0bf30e2047ef9dfb306693c8c6e2eccd8b95fa5`)
was verified against <https://nodejs.org/dist/v24.22.1/SHASUMS256.txt>
before use. REA 7.1.0 requires Node `^22.23.4 || ^24.22.1 || >=26.12.1`.

```powershell
$node = ".\tools\node-dist\node-v24.22.1-win-x64\node.exe"
$rea  = ".\tools\rea\node_modules\rea-agents\scripts\rea.mjs"

& $node $rea providers --json
#   -> evidence\rea-providers.json (143,040 bytes, exit 0)
#   Ghidra listed unavailable/not_configured before setup (expected).

& $node $rea inspect-pe-imports <abs>\evidence\target\Apfiltr.sys --json
#   -> evidence\rea-pe-imports.json (21,208 bytes, exit 0)

& $node $rea inspect-pe-certificates <abs>\evidence\target\Apfiltr.sys --json
#   -> evidence\rea-pe-certificates.json (27,024 bytes, exit 0)
```

Each Evidence record carries the target SHA-256, provider id
(`rea-pe-imports` v1), coverage and limitations fields — the chain a
reader can re-verify against `evidence\target\Apfiltr.sys` (kept
local-only, git-ignored, never redistributed).

Supplementary (non-REA) string extraction was done with PowerShell
regex over the same bytes — ASCII (≥5 printable chars) and UTF-16LE
strings saved to `evidence\apfiltr-ascii-strings.txt` /
`evidence\apfiltr-utf16-strings.txt`. Load-bearing strings: PDB paths
`...\glidepoint5\sys\apfiltr.sys_kmdf\00_alps\x86_x64\pinnacle.c`,
`pinna1p4.c`, `mercury.c`, `kbc.c`, `isrsub.c`, `ioctl.c`, `sideband.c`,
`\Device\8042PRTCTRL`, `IOCTL_DisableTouchPad stops/resumes XY-data`.
String presence proves those modules/logic exist in the binary; it
does not by itself prove which mode DLL0508 runs in (see
`docs/PROTOCOL.md` unknowns).

## Ghidra lane (deep analysis)

REA's documented non-commercial native route on Windows is an
operator-installed Ghidra driven by REA; REA installs neither Ghidra
nor Java itself. Workspace-local installs used:

| Tool | Version | Source |
|---|---|---|
| Ghidra | `12.2_PUBLIC` (build 2026-10-16, tag `Ghidra_12.2_build`) | github.com/NationalSecurityAgency/ghidra releases (543 MB zip) |
| JDK | Temurin **25.0.5.1+2** LTS x64 | Adoptium API `assets/latest/25/...` (first attempt via the generic `/binary/latest/` endpoint returned a 53-byte error body; the assets-API URL worked) |

```powershell
$env:GHIDRA_INSTALL_DIR = "<ws>\tools\ghidra-dist\ghidra_12.2_PUBLIC"
$env:JAVA_HOME = "<ws>\tools\jdk-dist\jdk-25.0.5.1+2"
& $node $rea doctor --provider ghidra --json
#   -> evidence\rea-doctor-ghidra.json (exit 0)
#   scope_checks all healthy for ghidra: win32/x64, version 12.2,
#   analyzeHeadless present, native decompiler reports
#   "pe x86_64, which matches win32/x64", Java 25.0.5.1 64-bit JDK.
```

Caveat recorded by REA's own docs: Ghidra 12.2.0 has a known decompiler
defect (`ghidra-9996`, certain `-O0` switch jump tables losing flow
references). Any switch-heavy dispatch decompilation below must be
cross-checked before being trusted for packet-layout decisions.

### First Ghidra-backed analysis of the `.sys`

<!-- SECTION-GHIDRA-RESULT: filled in when the analyze run completes. -->

Run (bounded, evidence saved to `evidence\rea-analyze-ghidra.json`):

```powershell
& $node $rea analyze <abs>\evidence\target\Apfiltr.sys --provider ghidra --json
```

Result: _pending at time of writing — this section is updated with the
actual outcome (including whether REA's Windows Ghidra lane admits a
`.sys` target, function inventory for the `pinna1p4`/`pinnacle` paths,
and any packet-layout evidence) when the run completes. No conclusion
in this repo depends on decompilation that has not been recorded here._

## Clean-room boundary (honest statement)

The same agent/session drove REA and then wrote the driver, so this is
**not** a split-environment clean room. Mitigations applied instead:

- Driver code was written from Microsoft's documented i8042prt filter
  contract and the public Linux kernel ALPS protocol documentation —
  both cited in `docs/ARCHITECTURE.md` / `docs/PROTOCOL.md`.
- REA/string evidence was used only for interoperability facts
  (identities, stack position, module/mode leads, and — once recorded
  above — packet bit layouts), never by copying vendor code text.
- The proprietary binary is not in this repo (git-ignored local copy);
  derived strings and REA Evidence JSON are retained for audit.

For a strict clean-room fork, follow REA's own guidance: separate
analysis/implementation environments with filesystem restrictions.
