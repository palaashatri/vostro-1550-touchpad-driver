# Hardware identification — Dell Touchpad (`ACPI\DLL0508`)

All facts below were read from the host machine on 2026-12-13 with
PowerShell (`Get-PnpDevice`, `Get-CimInstance`, registry queries). No
values are inferred from web sources unless explicitly marked.

## Machine

| Item | Value |
|---|---|
| Model | Dell Vostro 1550 (`Manufacturer: Dell Inc.`, `Model: Vostro 1550`) |
| BIOS | Dell A06, released 2014-04-08 |
| CPU | Intel Core i3-2350M @ 2.30 GHz (2 cores / 4 threads) |
| RAM | 7.9 GB |
| OS | Microsoft Windows 10 Enterprise LTSC, build 19044 (10.0.19044), x64 |

## Touchpad device (PnP)

| Property | Value |
|---|---|
| Friendly name | Dell Touchpad |
| Instance ID | `ACPI\DLL0508\4&2FABCE83&0` |
| Status | OK (`CM_PROB_NONE`) |
| Class | Mouse (`{4d36e96f-e325-11ce-bfc1-08002be10318}`) |
| Manufacturer (PnP) | Alps Electric |
| Hardware IDs | `ACPI\VEN_DLL&DEV_0508`, `ACPI\DLL0508`, `*DLL0508` |
| Compatible IDs | `*SYN0600`, `*SYN0002`, `*PNP0F13` |
| Service (FDO) | `i8042prt` |
| UpperFilters | `ApfiltrService` |
| Driver key | `{4d36e96f-e325-11ce-bfc1-08002be10318}\0000` |

`*PNP0F13` is the standard PS/2 mouse ACPI ID; `i8042prt` is Microsoft's
PS/2 port driver. The touchpad therefore sits behind the PS/2 (8042)
controller, not USB/I2C/HID.

## Installed vendor driver

| Item | Value |
|---|---|
| Provider | Alps |
| Driver version | 8.1200.101.218 (driver date 2013-07-02) |
| INF | `oem3.inf` (`Apfiltr.inf`, catalog `Apfiltr.cat`) |
| Matching INF section (Win8+) | `MouFilter_Inst_W8_Dell_M12_04.ntamd64` |
| KMDF version in INF | 1.9 |
| Kernel binary | `C:\Windows\System32\drivers\Apfiltr.sys` |
| Binary size | 497,968 bytes |
| Binary SHA-256 | `240BDBB2D9F97333BD78306FFBD56C1EB0DC2B5FED045EC2B6736155B36A97F5` |
| Binary version | 8.0.0.402 (built by WinDDK) |
| Signature | Valid, signer `CN=Microsoft Windows Hardware Compatibility Publisher` |
| Service | `ApfiltrService`, kernel driver, demand start, load order group `Pointer Port`, state RUNNING |
| User-mode files | `C:\Program Files\DellTPad\` (`Apoint.exe`, `DellTPad.exe`, `DellTouchpad.exe`, DLLs) |

## Device stack

```
\Driver\mouclass
\Driver\ApfiltrService      <- Alps KMDF upper filter (this project's target position)
\Driver\i8042prt            <- Microsoft PS/2 port FDO
\Driver\ACPI                <- ACPI PDO for ACPI\DLL0508
```

`ApfiltrService` is an **upper filter** over `i8042prt`. It does not replace
the function driver. This is the same position Microsoft's Moufiltr sample
uses, and the same position this project's driver takes (see
`docs/ARCHITECTURE.md`).

## Registry parameters relevant to protocol selection

From `HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\DLL0508\4&2FABCE83&0\Device Parameters`
(the INF section above writes these via `[PAG1p4_Multi.AddReg]` and
`[MouFilter_Inst.AddReg]`):

| Value | Live value | Meaning (evidence level) |
|---|---|---|
| `XResolution` | 1056 (0x420) | Reported by vendor driver configuration |
| `YResolution` | 800 (0x320) | Reported by vendor driver configuration |
| `PinnacleAG_PacketSize` | 9 | Family default; this pad's signature uses 6-byte framing regardless (`docs/REA-VENDOR-RE.md` §3.2) |
| `FirmwareIdentified` | 1 | Vendor driver identified firmware at install/init |
| `SelectDevice` | 63 | Vendor device selection mask |
| `SupportDevices` | 4194303 (0x3FFFFF) | Vendor capability mask |

Caution: the INF writes default blocks (`PAG1p4_Multi`, APF/DOL gesture
settings, `MT_*`, `SP_*`, Pegasus/Mercury names, …) for a whole device
family. Presence of a value in the registry proves the vendor INF wrote
it; it does **not** by itself prove the running hardware mode. Runtime
probing (PS/2 E6/E7/EC sequences) is the identification path this project
implements — see `docs/PROTOCOL.md`.

## Binary evidence (strings)

Derived strings from `Apfiltr.sys` are saved in `evidence/` (the binary
itself is proprietary and is **not** redistributed in this repo). Notable
strings:

- PDB/source paths: `d:\vss2013\source\glidepoint5\sys\apfiltr.sys_kmdf\00_alps\x86_x64\`
  with modules `pinnacle.c`, `pinna1p4.c`, `mercury.c`, `registry.c`,
  `watchdog.c`, `ioctl.c`, `sideband.c`, `isrsub.c`, `pnp.c`, `moufiltr.c`,
  `kbc.c`.
- `\Device\8042PRTCTRL` — the filter opens i8042prt's control device to
  send PS/2 commands to the touchpad.
- `IOCTL_DisableTouchPad stops/resumes XY-data`.

## Protocol identification (hardware probe, 2026-12-20)

| Probe | Reply | Meaning |
|---|---|---|
| E7 | `73 02 64` | Model signature |
| EC | `88 07 9d` | ALPS v3 "Pinnacle" |

This comes from probing the pad, not from its ACPI ID. Another laptop with
`DLL0508` could answer differently, so the driver must keep probing.

## What is NOT established by this document

- The raw packets this pad sends while the vendor driver is running. Static
  analysis says 6-byte v3 packets; a capture is planned
  (`docs/PARITY-PLAN.md`, M1).
