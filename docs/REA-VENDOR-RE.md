# Deep reverse-engineering of the installed Dell/ALPS touchpad filter (`Apfiltr.sys`)

Target: **the default, currently installed** Dell ALPS touchpad driver on this machine
(`ACPI\DLL0508\4&2fabce83&0`, `oem4.inf` → `C:\Windows\System32\drivers\Apfiltr.sys`).
Everything below is derived from the shipped binary + installed INF/registry, using
**REA 7.1.0** ([reverse-engineer-anything](https://github.com/morluto/rea)) and
**GhidraMCP 2.0 + Ghidra 12.2** (headless, loopback HTTP backend).

> **Corrected 2026-12-25.** The first version of this report treated the pad's
> signature as unobserved and assumed the 9-byte packet mode. Both were wrong:
>
> - The signature was recorded on hardware on 2026-12-20: **E7 = `73 02 64`,
>   EC = `88 07 9d`** (`docs/LEDGER.md` §1; raw output in the local log
>   `tools/manual-bringup.log`).
> - With EC byte 3 = `0x9d`, `Apfiltr.sys` uses the **6-byte** collector
>   `FUN_00023788`, not the 9-byte one. Its bit layout matches Linux ALPS v3,
>   except for pressure scaling and the bitmap-packet test (§6.0).
> - Two formula errors were fixed: the X low bits (§6.1) and the 6-byte Y
>   bitmap shift (§6.2).
>
> Sections marked **not used by this pad** are kept as reference only.

> **Evidence files not in this repository.** Files cited below under
> `evidence/ghidramcp/`, `evidence/target/` and `evidence/decompiled-apfiltr/`, the
> `evidence/*-live.json` files, `evidence/ghidramcp-serve.log` and
> `tools/manual-bringup.log` exist only on the analysis machine. Some contain vendor
> material, such as sections copied from Dell's INF. The binary's SHA-256 (§1) and
> the function addresses let you repeat the analysis on your own copy.

## 1. Identity, toolchain, and evidence chain

| Fact | Value | Evidence |
|---|---|---|
| Live device | `ACPI\DLL0508\4&2fabce83&0`, `UpperFilters={ApfiltrService}`, `Service=i8042prt` | `pnputil /enum-devices /class Mouse`, registry enum key |
| Installed INF | `oem4.inf` (`apfiltr.inf`), Alps, `8.1200.101.218`, `ApfiltrService` filter | `pnputil /enum-drivers`, `C:\Windows\INF\oem4.inf` |
| Binary | `C:\Windows\System32\drivers\Apfiltr.sys`, 497,968 B, PE32+ amd64, image base `0x10000` | `Get-FileHash`, REA `inspect-pe-imports` |
| SHA-256 | `240bdbb2d9f97333bd78306ffbd56c1eb0dc2b5fed045ec2b6736155b36a97f5` | `Get-FileHash` + `evidence/ghidramcp/program_info.json` |
| Imports | 58: `ntoskrnl.exe` (52), `HAL.dll` (2), `WDFLDR.SYS` (4) | `evidence/ghidramcp/imports.json`, `evidence/rea-pe-imports.json` |
| Analysis | 782 procedures, 58 external, entry `0x710c4` | `evidence/ghidramcp/program_info.json` |
| REA readiness | `doctor --provider ghidra` healthy (Ghidra 12.2, Java 25.0.5.1, native decompiler `pe x86_64`) | `evidence/rea-doctor-ghidra-live.json` (exit 0) |
| REA overview | `ev_573888ca3fbc8c1e079769b8b1ee60154dc6ac64649e4c6c04a056611a77e747` | `evidence/rea-analyze-ghidra-live.json` |
| REA string search | `ev_9725f8ddbe3a1199d8b80eeeaf4cf4a059496cb196c5847ec11905e23b42fb6a` (36 `PinnacleAG` hits) | `evidence/rea-search-pinnacleag-live.json` |
| REA decompile | `ev_ab1ba8404f6cdd563dffed4421baa4b52ed75f7a0e6ffa8f153ff228b0840a29` (`0x1d390`) | `evidence/rea-decompile-0x1d390-live.json` |
| GhidraMCP 2.0 | `{"status":"ok","version":"2.0.0","ghidra_version":"12.2","mode":"headless"}` on `127.0.0.1:8080` | `evidence/ghidramcp/program_info.json`, `evidence/ghidramcp-serve.log` |
| Annotations | **35 functions renamed and commented** in the Ghidra database via GhidraMCP | `evidence/ghidramcp/annotations-applied.json`, `evidence/ghidramcp/renamed-functions.json` |

Reproduction (local, no system-wide install, no elevation):
```powershell
$env:GHIDRA_INSTALL_DIR = "<ws>\tools\ghidra-dist\ghidra_12.2_PUBLIC"
$env:JAVA_HOME = "<ws>\tools\jdk-dist\jdk-25.0.5.1+2"
& tools\node-dist\node-v24.22.1-win-x64\node.exe tools\rea\node_modules\rea-agents\scripts\rea.mjs doctor --provider ghidra --json
& tools\node-dist\node-v24.22.1-win-x64\node.exe tools\rea\node_modules\rea-agents\scripts\rea.mjs analyze <abs>\evidence\target\Apfiltr.sys --provider ghidra --json
# GhidraMCP 2.0 extension installed in <ghidra>\Ghidra\Extensions\GhidraMCP;
# tools\ghidramcp\scripts\GhidraMcpServe.java starts HeadlessBackend.start(currentProgram, 8080)
& "$env:GHIDRA_INSTALL_DIR\support\analyzeHeadless.bat" <proj> ApfiltrMCP -process Apfiltr.sys -noanalysis -postScript GhidraMcpServe.java -scriptPath <ws>\tools\ghidramcp\scripts
# Query via tools\ghidramcp\mcp-call.mjs <endpoint> [k=v ...]; annotate via apply-annotations.mjs
```
All GhidraMCP responses and extracted tables are kept locally in `evidence/ghidramcp/`.
The vendor binary copy stays in `evidence/target/` (git-ignored, never redistributed).

## 2. Driver architecture and lifecycle

`Apfiltr.sys` is a **KMDF 1.x upper filter** on `i8042prt` (not a function driver):

* `ApfDriverEntry` (`0x710c4`) → `FxDriverEntryWorker` (`0x70f9c`, FLIRT-matched MS VC++ 2019 library) → `WdfVersionBind` → `ApfWdfDriverEntry` (`0x8c008`) → `WdfDriverCreate` with `EvtDriverDeviceAdd = ApfEvtDeviceAdd` (`0x873c0`).
* `ApfEvtDeviceAdd` allocates the ~0x9000-byte device context (`PTR_DAT_000830b8`, first pointer at `+0x8` = WDFDEVICE, `+0x10` = lower device object), calls `ApfLoadRegistry` (`0x41924`), creates WDF queues/timers/interrupts and installs `ApfEvtPnpPowerCallbacks` (`0x87e40`, `moufiltr.c`) plus `ApfEvtIoctlDispatch` (`0x88a5c`, `ioctl.c`).
* Source-module names recovered from strings/asserts (all under `d:\vss2013\source\glidepoint5\sys\apfiltr.sys_kmdf\00_alps\x86_x64\`): `moufiltr.c`, `pnp.c`, `registry.c`, `isrsub.c`, `kbc.c`, `ioctl.c`, `sideband.c`, `watchdog.c`, `pinnacle.c`, `pinna1p4.c`, `mercury.c`.
* **PS/2 command transport**: the driver opens `\Device\8042PRTCTRL` (string at `0x76790`, copied into context `+0x75f0` by `ApfInitDefaults` at `0x408cc`) via `IoGetDeviceObjectPointer` (`FUN_00040b5a`), then sends command bytes with `ApfIsrWritePort` (`0x4f584`, `Apf_IsrWritePort` debug string) or `ApfSendCmdBytes` (`0x47970`, `Apf_SendCmdBytes` debug string, pool tag `ApfA` = 0x41706669). Command execution is paced by a WDF one-shot timer (`ApfCmdTimerCallback` `0x47884`, `ApfCmdTimerArm` `0x478e0`) using state fields `+0x7c` (state), `+0x80` (last state), `+0x8d` (pending byte), `+0x8f` (expect/fail ACK), `+0xd0` (ACK seen), `+0xd4` (state at ACK), `+0xd8` (last command), and a 5-byte-stride command queue at `+0x7464` with count at `+0x7450`.

## 3. Hardware identification and mode selection (decoded tables)

### 3.1 E7 signature → feature flags

`ApfParseE7Signature` (`0x483ec`, states `0x14..0x1a`) sends `E7`, `E7`, `E9` and stores the 3-byte E7 reply at `devExt+0xf8, +0xf9, +0xfa`. `ApfLookupE7Signature` (`0x4f4d8`) scans a **25-entry table at `0x81750`** (3-byte signatures) with a parallel **32-bit feature-flag table at `0x817a0`**, and requires the matching bit to be set in `SupportDevices` (`devExt+0x78`, default `0x1fffff`, DLL0508 INF `0x003fffff`). Returns a 1-based index or 0. `FixedAlpsDeviceID` (`+0x7854`, default 0; `-1` = use probed ID) can override the signature.

| # | E7 signature | Feature flags | # | E7 signature | Feature flags |
|---|---|---|---|---|---|
| 1 | `22 02 14` | `0x00800881` | 14 | `73 02 14` | `0xa20134ad` |
| 2 | `32 02 14` | `0x00800081` | 15 | `73 02 50` | `0xa60134ad` |
| 3 | `33 02 0a` | `0x000014ad` | 16 | `73 02 64` | `0x800414ad` |
| 4 | `53 02 0a` | `0x100014ad` | 17 | `73 00 28` | `0xa00194ad` |
| 5 | `63 02 0a` | `0x100014ad` | 18 | `73 00 14` | `0xa00194ad` |
| 6 | `63 02 28` | `0x520114ad` | 19 | `62 02 14` | `0xa10014ad` |
| 7 | `63 02 3c` | `0x580114ad` | 20 | `52 01 14` | `0xa10014ad` |
| 8 | `63 02 50` | `0x560114ad` | 21 | `52 02 14` | `0xa10014ad` |
| 9 | `63 02 64` | `0x560114ad` | 22 | `73 03 50` | `0x000014bd` |
| 10 | `63 03 c8` | `0x500314ad` | 23 | `73 03 0a` | `0x800414ad` |
| 11 | `63 02 14` | `0x100114ad` | 24 | `73 03 64` | `0x000014bd` |
| 12 | `53 02 14` | `0x100114ad` | 25 | `73 03 c8` | `0x000014bd` |
| 13 | `73 02 0a` | `0xa00134ad` | | | |

**This pad**: the E7 reply recorded on hardware is **`73 02 64`** → entry 16, flags
`0x800414ad`. Bit 0x12 is set, so `ApfSelectInitProfile` (`0x4a624`) selects init
**profile 0**, `(32,32,928,672)`. `FixedAlpsDeviceID`, which could override the
signature, is not set in the live registry.

`oem4.inf` also sets `HKLM\Software\Alps\Apoint,"Target_ID"=0x00500273` (bytes
`73 02 50`) and `"EmulateDeviceType"=0xA00114AD`. An earlier version of this report
used `Target_ID` to infer entry 15 and profile 3. The INF serves a whole device
family, so those values do not identify the hardware. `73 03 50` is the
Linux-documented Dolphin v5 signature (entry 22, flags `0x000014bd`), also enabled
by the INF.

`ApfSelectInitProfile` loads one of six 16-byte profile records from `0x818b0`
(`Xmin, Ymin, Xmax, Ymax`):
`0:(32,32,928,672)`, `1:(10,20,1000,750)`, `2:(64,64,1024,768)`,
`3:(32,32,992,736)`, `4:(44,44,980,724)`, `5:(0,0,0,0)` into `+0x7408..0x7414`.
`ApfComputeActiveArea` (`0x4a558`) then computes calibration bounds `+0x73f8..0x7404`
from `XOffset` (0x80), `YOffset` (0x80), `XResolution` (0x420=1056),
`YResolution` (0x320=800) and clamps them to the profile when `Calib_Enable` is set.

### 3.2 EC signature → configuration subkey & packet collector

The 3-byte EC command-mode reply is stored at `devExt+0x101, +0x102, +0x103`.
It selects the registry subkey and, separately, the packet path. `ApfPacketDispatch`
(`0x1e330`) tests `+0x103` on its own: only `0x89` and `0x8a` reach the
`PacketSize` collector `ApfGpCollector` (`0x1e198`). Every other non-MT value goes
to `FUN_00023788`.

| EC bytes (`+0x101..+0x103`) | Registry subkey (`ApfLoadModeRegistry`, `0x20a18`) | Packet path |
|---|---|---|
| **`88 07 9d` (this pad)** | **`HKR\APF\AGP`** | **6-byte framing, `FUN_00023788` (§6.0)** |
| `88 07 xx`, other `xx > 0x8a` | `HKR\APF\AGP` | 6-byte framing, `FUN_00023788` |
| `88 07 89`, `88 07 8a` | `HKR\APF\AG` | `PacketSize` framing (`+0x158`), `ApfGpCollector` |
| `88 07 xx`, `xx < 0x89` | `HKR\APF\AG` | 6-byte framing, `FUN_00023788` |
| `88 08 xx` | `HKR\APF\T3S` | GP fixed 6-byte (`ApfGpFixed6Complete`), from either collector |
| `88 b? xx` (`b & 0xb0 == 0xb0`) | `HKR\APF\T3B` | MT 6-byte (`ApfMtCollector` / `ApfMtDecode2Finger`) |

`PAG1p4_Multi.AddReg` in `oem4.inf` sets `PinnacleAG_PacketSize=9` in the device's
top-level `HKR` key (it is not under `APF\AGP`). An earlier version of this report
took that as proof of a 9-byte mode. It is not: `FUN_00023788` wraps its byte index
with a hard-coded `% 6` and never uses `PacketSize` for framing. The value only
selects which bytes `ApfGpDecodePosition` reads, and 9 selects `p3`/`p4`, the normal
6-byte positions.

## 4. Initialization command state machines

`+0x8d` is the pending command/byte register, `+0x7c` the state variable, and
`ApfCmdTimerCallback` sends `+0x8d` to `\Device\8042PRTCTRL` on timer expiry
(copies `+0x7c` → `+0x80`, then calls `ApfIsrWritePort`). Received bytes (`0xfa` =
PS/2 ACK, `0xfc`/`0xfd` etc.) drive state transitions with `+0x8f` controlling
ACK failure handling. Representative machines:

* `ApfCmdSeq_49680` (`0x49680`): five parallel lanes with states `0xd2..0x d8`,
  `0xd9..0xdf`, `0xe0..0xe6`, `0xe7..0xed`, `0xee..0xf4`. Issues `E6`, `F3`, `E6`
  and per-lane delay/command bytes from the tables at `0x81804`
  (`0a 14 28 3c 50 64 c8` = 10,20,40,60,80,100,200 ms) and `0x81810`.
* `ApfCmdSeq_48ea0` (`0x48ea0`): states `0x3c..0x99`; issues `E7/E7/E9`, `E8`,
  `F2`, `F3`, `F5`, and sensitivity bytes from `(&DAT_00081810)[min(TouchSensitivity,9)]`
  (`TouchSensitivity=8` → `0xc8`, see debug table). `+0x31cc` (`ZThresholdMode=3`)
  selects the `F2` command byte; state `0x85` sets `+0x3004=1` and `+0x12c |= 0x20`
  before `E6`/`F5`.
* `ApfParseE7Signature` (`0x483ec`): states `0x14..0x1a`; on signature completion
  resolves flags, checks `FixedAlpsDeviceID`, applies `0x81854` table, then calls
  `ApfSelectInitProfile` (`0x4a624`) via `FUN_0004a624`.
* `ApfCmdSeq_45b6c`, `0x48aa4`, `0x49eb8`, `0x4a0a8`, `0x4aefc`, `0x4b034`,
  `0x4b4cc`, `0x4bf74`, `0x4dd94`, `0x4e2e0`, `0x4e44c`, `0x4ed88`, `0x4ef24`,
  `0x4f018`, `0x4f670` are the other per-device/per-protocol init machines. They
  issue the documented ALPS `E6/E7/EC/E8/E9/EA/F0/F2/F3/F4/F5` sequences and
  register writes; selecting which one runs depends on probed E7/EC bytes.

## 5. Packet input path and state machines

`ApfInputByteFilter` (`0x56aa4`) is the per-byte PS/2 stream callback (timestamps
via `SharedUserData·InterruptTime` at `fffff78000000320`). It calls
`ApfPacketDispatch` (`0x1e330`) for each byte:

```
ApfPacketDispatch(devExt, context, byte, &consume):
  ecWord = (+0x101 == 0x88 && (+0x102 & 0xb0) == 0xb0)
           ? ((+0x102 << 8) | +0x103) : 0
  if ecWord != 0:  return ApfMtCollector(...)        # buffer DAT_000844a8, 6 bytes
  else:            GP collector (buffer DAT_00084330)
                   sync: state==0 requires (b & 0x8f) == 0x8f, later bytes bit7 clear;
                   3 sync failures -> state 10 (quarantine), +0x8d=0xff, *consume=0
                   on each byte:
                     +0x103 in {0x89, 0x8a} -> ApfGpCollector (PacketSize framing)
                     otherwise              -> FUN_00023788   (6-byte framing)  <- this pad
```
`FUN_00023788` is described in §6.0.

`ApfGpCollector` (`0x1e198`, **not used by this pad**) computes `sVar4` from
`+0x101..+0x103`:
* `sVar4 != 0` → `ApfGpFixed6Complete` (`0x682d0`, 6-byte fixed framing).
* `sVar4 == 0` → state index `+0x3000` advances `% PacketSize`; completion when
  `index+1 == PacketSize` (indices 7/8 for 9-byte packets) →
  `ApfGpPacketSizeComplete` (`0x1d9b4`).

`ApfMtCollector` (`0x6b0e8`) requires `(b0 & 0x48) == 0x48` at index 0/3,
checks `b2` and `b5` bit6, and calls `ApfMtDecode2Finger` (`0x6b1f8`);
3 sync failures → quarantine state 10.

## 6. Exact packet decodes (bit-level)

Notation: `p0..p8` = bytes of `DAT_00084330` (GP) or `DAT_000844a8` (MT).

### 6.0 This pad: 6-byte framing (`88 07 9d`, `FUN_00023788`)

Packets are always 6 bytes. When byte 5 arrives:

1. `p5 == 0x3f` → trackstick packet (this laptop has no stick).
2. `(p3 & 0x0f) == 0x0f && (p5 & 0xfc) == 0x40` → bitmap packet, `FUN_00023d40`:
   ```
   Xmap = (p4 & 0x7e) << 8 | (p1 & 0x7f) << 2 | ((p0 >> 4) & 3)     # 15 bits
   Ymap = (p3 & 0x70) << 4 | (p2 & 0x7f) << 1 | (p4 & 1)            # 11 bits
   fingerCount = (p5 & 3) + 1        # +0x3028; +0x316e keeps the raw p5 & 3
   ```
3. Otherwise → position packet, `ApfGpDecodePosition` (formulas in §6.1). `p4` bit 6
   announces a following bitmap packet; `p0` bit 6 is stored as a flag at `+0x316f`.

Compared with Linux ALPS v3 (`alps_decode_pinnacle`) and `alps_decode_v3()` here:

| Field | Result |
|---|---|
| X, Y | Identical |
| X/Y bitmap, finger count | Identical |
| Pressure | **Differs**: vendor `(p5 & 0x3f) * 2`, Linux and ours `p5 & 0x7f` |
| Bitmap-packet test | **Differs**: vendor tests `p3`/`p5` as above, Linux and ours test `p0` bit 6 |

The last row means a position packet with `p0` bit 6 set is decoded by the vendor
driver but dropped by Linux and by ours. Linux documents that case as suspect data
such as a resting palm. How often it occurs on this pad needs a capture.

### 6.1 GP position decode, and the 9-byte mode (9-byte part not used by this pad)

`ApfGpDecodePosition` (`0x1d390`) is shared by the 6-byte and `PacketSize` paths.
With `size&3 != 0` ⇒ `iVar4 = 4`, `iVar5 = 3`:

```
if ((+0x130 & 1) && p5 == 0x3f):        # interleaved trackstick (SP) packet
    X = ((p0 & 0x20) << 2) | (p1 & 0x7f)
    Y = ((p0 & 0x10) << 3) | (p2 & 0x7f)
    Z = p4 & 0x7f
    btn = (b&0xfc)*2 | (b&1) ... (p3 shuffle, see pseudocode)
else:                                   # normal GP position
    X = (((p4 & 0x30) | ((p0 >> 2) & 0x0c)) >> 2) | ((p1 & 0x7f) << 4)
    Y = (p4 & 0x0f) | ((p2 & 0x7f) << 4)
    Z = (p5 & 0x3f) * 2
    btnByte(+0x3082) = ((p3 & 0xf0) << 1) | ((p3 & 0x03) << 4) | (p3 & 0x04)
    +0x3010 = X >> 1 ; +0x3014 = Y >> 1 ; +0x3018 = Z
    +0x301c = ((p3 >> 1) & 0x38) | (p3 & 0x07)
    if ecWord > 0x8a:                   # AGP extended flags
        +0x301c |= (p0 & 0x40) | ((p4 & 0x40) << 1)
```
X and Y are the same as Linux ALPS v3: `(p0 >> 2) & 0x0c` followed by `>> 2` takes
**`p0` bits 5:4**. (An earlier version said bits 3:2. Those bits are always 1 because
of the sync check, so that reading could not be right.) Only `Z = (p5 & 0x3f) * 2`
differs.

**9-byte mode only, not used by this pad:** `ApfGpAssembleTouchBitmap` (`0x1dac0`) reconstructs a **16-bit X / 12-bit Y finger
bitmap** over 3 consecutive packets, with phase counter `+0x3168` = 0,1,2 and
state index `s = +0x3000` (7 or 8 at completion):

```
w = ((p3 & 0x3f) << 7) | (p[s] & 0x7f)       # 13-bit sliding window
phase 0: Xbits[7:0]  = w >> 5 ; Ybits[4:0]  = w & 0x1f
phase 1: Xbits[15:8] = (w & 0x1fe0) >> 5 ; Ybits[9:5] = (w & 0x1f) << 5
phase 2: Ybits[11:10]= (w & 3) << 10
```
Results stored at `+0x3130` (X bitmap), `+0x3134` (Y bitmap), copied to
`+0x3114`/`+0x3120` (with `MT_CirqueLogicEnable` / `MT_BoxPadding` post-processing).
This is a semi-MT touch bitmap, **not** two independent finger coordinates.

### 6.2 GP fixed 6-byte mode (`88 08 xx`, not used by this pad)

`ApfGpFixed6Complete` (`0x682d0`):
* Bitmap packet when `(p3 & 0x0f) == 0x0f && (p5 & 0xc0) == 0x40` →
  `ApfGpBitmap6Decode` (`0x6891c`):
  ```
  Xmap = (p5 & 0x10)<<11 | (p4 & 0x7e)<<8 | (p1 & 0x7f)<<2 | ((p0 >> 4) & 3)
  Ymap = (p5 & 0x20)<<6 | (p3 & 0x70)<<4 | (p2 & 0x7f)<<1 | (p4 & 1)
  NFB1 = p5 & 3 ; NFB2 = (p5 >> 2) & 3 ; fingerCount = max(NFB1, NFB2)
  ```
* Otherwise `ApfGpDecodePosition` (`0x1d390`) as above.
* `p5 == 0x3f` sets flag `0x2000000` (`+0x134`) for interleaved SP packets.

### 6.3 MT 2-finger mode (`88 b? xx`, `+0x102 & 0xb0 == 0xb0`, not used by this pad)

`ApfMtDecode2Finger` (`0x6b1f8`): packet ID from `p4` bit6/bit0 and `p0` bit4/`p1`
bit6; `F1x = (((p2&0x3f)*2 | (p2&0x80))<<4) | ((p3>>1)&0x18 | p3&7)`,
`F1y = 0x7ff - ((p1<<3) | (p0&7))`,
`F2x = (((p4&0x3f | p3&0x80)*2 | (p4&0x80))<<3) + id-specific low bits`,
`F2y = 0x7ff - (((p5&0x3f)*2 | (p5&0x80))<<3) + patches`,
finger count `(p5&3)+1`; SP trackstick sub-decoder present but Vostro 1550 has no stick.

### 6.4 Plain PS/2 absolute fallback

`ApfPlainPs2PacketComplete` (`0x57cbc`) decodes standard 6-byte absolute packets
when feature-flag bit `0x15` is clear:
`X = ((p3 & 0x78) << 4) | p1`, `Y = ((p4 & 0x78) << 4) | p2`, `Z = p5`,
`btn = ((p3&1)<<2 | (p3&2))<<2 | (p3&4)`.

### 6.5 Scrolling subsystem (detailed; missing from the open-source driver)

Our clean-room `driver/src/Dll0508Filter.c` (`Dll0508Filter_ReportPosition`,
lines ~1473–1545) treats *any* `Fingers >= 2` contact as a 2-axis fixed-step
wheel generator: one `WHEEL_DELTA` (120) per `ScrollStep` = 80 raw counts,
with sign inversion bits `ScrollFlags & 0x03`. The vendor implements a much
richer, registry-driven scroll stack:

| Feature | Vendor implementation (address / values) | Not in our driver |
|---|---|---|
| **Zone-gated 2-finger scroll** | `FUN_00050884` + `FUN_00051e24` + `FUN_00051980` classify 4 edge/zone directions (`+0x6fa4` bits 0/1), gate by `EnableWheel` (`+0x6f3c`, live `3`), `Scroll_HV` (`+0x6f40`, live `3` = V+H), `Scroll_Type` (`+0x6f90`, default 0), and run a 4-state machine at `+0x6f98` (idle / vertical / horizontal / lock) | Any 2-finger drag scrolls; no zone or state gating |
| **Cell-quantized scroll** | `FUN_00050884`: `notches = ((sign*CellSize/2 - startCoord) + curCoord) / CellSize` using `Scroll_V_CellSize` (`+0x6fa8`, default `0x4b`=75) and `Scroll_H_CellSize` (`+0x6fac`, default `100`) | Raw-count step accumulator (`ScrollStep=80`) |
| **Decide / cancel / angle rejection** | `ScrollDecideThreshold_X/Y` (`+0x6f6c/+0x6f70`, live `0x23`=35), `ScrollCancelThreshold_X/Y` (`+0x6f5c/+0x6f60`, live `0`), `ScrollCancelAngle_X/Y` (`+0x6f64/+0x6f68`, live `0x1e`=30°) with angle via `FUN_0002df08`, `Scroll_HoldTime` (`+0x6fb4`) and WDF timer `+0x6fb8` | No axis dominance, diagonal rejection, or cancel thresholds |
| **Threshold-driven wheel / AdvancedGPScroll** | `GP_ScrollThreshold_V/H` (`+0x6f58/+0x6f54`, live `0x32`=50), `AdvancedGPScroll_Thresh` (`+0x708c`, packed 16-bit V/H divisors, default `50`/`150`), `FUN_0004fb4c`, `FUN_00050dc8`, `FUN_000501a4`: `wheelDelta = (accum * 120) / divisor`, encoded `0x78`/`0xff88` (16-bit) or `0x780000`/`0xff880000` (32-bit) via sideband message `0x82` (`FUN_00054400`), then zeroing the consumed delta | No Z/contact-threshold gating or adaptive wheel scaling |
| **Scroll lock / hold timer** | `ScrollLock_Enable` (`+0x6f7c`, default 0), `ScrollLock_Threshold` (`+0x6f88`, default 1), `ScrollLock_Period` (`+0x6f8c`, default/live `100` ms), timer `+0x6f80` created in `ApfEvtDeviceAdd`; `FUN_0002e768` / `FUN_00052904` lock axis and strip `0x47500000` (GP) / `0x53500000` (SP) tags before forwarding | `ScrollActive` simply resets on finger lift; no lock/hold window |
| **1-finger / press-and-slide Z edge scroll** | `PadVScroll_Enable` (`+0x6fd4`, default 0), `PadVScroll_Area_Xmin/Ymin/Xmax/Ymax` (`+0x6fd8..0x6fe4`), `PadVScroll_Threshold` (`+0x6fe8`, `0x32`), `PadVScroll_Cancel_X/Y` (`+0x6fec/+0x6ff0`), state `+0x6ff4/+0x6ff8` in `FUN_0004fc84` / `FUN_0004fe8c`; plus `ZAdjust_*` (`+0x6c0c..0x6c18`), `ZThresholdMode=3`, `EnablePadScrollHV=3`, `OfficeScrollSrc=1` | Z/pressure ignored for scrolling; no pad-zone vertical scroll |
| **Wheel divider / acceleration** | `FUN_00030eec`: accumulates external wheel notches `ButtonData / 0x78`, resets after `WheelDividerResetTime` (`+0x7058`, live 0), emits amplified `0x82` wheel once `WheelDividerRate` (`+0x704c`, default/live 2) is reached | No wheel divider |
| **Gesture / edge scrolling** | `MT_Pan_*` (`MT_Pan_init_move=0x410050`, `filterX/Y`, `thresh_vh`, `keep_Timeout`), `MT_Flick_*`, `MT_Twist_*`, `EdgeAction_*` (30+ params `+0x7278..0x7370`: `AreaW_*=0x46`, `Distance_Horiz=0x1e`, `Distance_Vert=0x14`, `Angle_*=0x32`), `2F-ScrollLock.AddReg` / `3F-Gestures_E3_M12.AddReg` INF sections | No pan/flick/edge-action scroll |

Direction inversion is driven by `Scroll_HV` bits, `InvertScrollFlag` (live `0`,
set to `0` for M12_04), `EasyScroll` (live `0x7A980014`) and `OfficeScrollSrc`,
not by the custom `ScrollFlags` value our driver uses. Note that part of the
vendor scroll output is sent as sideband message `0x82` to the Apoint/DellTPad
companion rather than directly as `MOUSE_WHEEL`; a standalone replacement must
map those semantics onto standard `MOUSE_WHEEL`/`MOUSE_HWHEEL` reports.

### 6.6 Multi-finger gesture engine (detailed; absent from the open-source driver)

The vendor binary contains a full ~143-value `MT_*` gesture subsystem
(`ApfLoadGestureRegistry` `0x2bdd4`, plus 40 `EdgeAction_*` and 12 `ZigZag_*`
values; `evidence/ghidramcp/registry-reads.json`). Our clean-room driver only
uses the finger count from the semi-MT bitmap to emit 2-finger wheel events and
1/2/3-finger tap clicks; it has **no** pan, pinch, twist, cover, flick, palm
rejection, Cirque logic, or edge-action recognition.

Pipeline recovered from GhidraMCP:

1. **Blob extraction** — `FUN_00026e88` converts the touch bitmap
   (`+0x3114`/`+0x3120`; on this pad 15×11, built by `FUN_00023d40`) into a
   bounding box in a 160×120 half-cell-smoothed space (`bit*10`, `+5` if the
   adjacent bit is also set, `±5` on trailing edge). On this pad the finger count
   starts from `+0x316e = p5 & 3`, with `MT_BoxIndex`/`MT_BoxArray_*`.
2. **Two alternate recognizer front-ends** selected in `ApfReportMouseDelta`
   (`0x59190`) by EC sub-signature `+0x103`:
   - `+0x103 ∈ {0x89, 0x8a}` → `FUN_0002aefc` (Cirque/palm-enhanced path;
     calls `FUN_0002b464` when `MT_CirqueLogicEnable +0x7890 != 0`);
     **not used by this pad**;
   - otherwise → `FUN_000268cc` (general multi-finger path with `MT_3Press_*`,
     `MT_Flick_*`, `MT_Cover_*`); **this pad** (`0x9d`).
   Both call `FUN_0002ace0` (gating), `FUN_00066d88` (bitmap shift/mask),
   `FUN_000267b0` (track/release counters `MT_CountOnTrack +0x81f6`,
   `MT_ReleaseCount +0x81fa`, `ZThreshold +0x73bc`) and write a **gesture code
   into `devExt+0x83c0`**.
3. **Gesture families** (all read by `ApfLoadGestureRegistry` `0x2bdd4` into
   `+0x81da..0x8ed8`; DLL0508 INF sets values under `HKR,"APF\AGP"`):
   - **Pan / 2-finger scroll**: `MT_Pan_enable=1`, `MT_Pan_init_move=0x00410050`,
     `MT_Pan_filterX/Y`, `MT_Pan_thresh_vh`, `MT_Pan_resolution`,
     `MT_Pan_resol_mm`, `MT_Pan_keep_Timeout`, `MT_Pan_init_move_3F/4F`.
   - **Pinch zoom**: `MT_Pinch_enable=1`, `MT_Pinch_init_move`,
     `MT_Pinch_resolution`, `MT_Pinch_VH_aspect`, `MT_Pinch_resol_mm`.
   - **Twist / rotation**: `MT_Twist_enable`, `MT_Twist_init_angle`,
     `MT_Twist_resol_angle`, `MT_Twist_enough_cnt`, `MT_Twist_ignored`.
   - **3-finger cover / 3-press**: `MT_Cover_enable=1`,
     `MT_Cover_num_nodes=0x000A000D`, `MT_Cover_packet`, `MT_Cover_pos_change`,
     `MT_3Press_enable=1`, `MT_3Press_thresh_pcount=0x1e`, `MT_3Press_xy_max=0x46`.
   - **Multi-tap**: `MT_2tap_enable`/`num_required=3`/`boxmov`/`tap_speed`,
     `MT_3tap_*`, `MT_CountOnSimul`, `MT_RecogStopDist=0x02800380`.
   - **Flicks (44 parameters across 5 families)**: `MT_Flick_*`, `MT_2Flick_*`
     (`enable=3`), `MT_3Flick_*` (`enable=3`), `MT_4Flick_*`, `MT_5Flick_*` —
     `movement`, `diff_delta`, `deform_cnt`, `req_count`, `horiz_ag`, `type`,
     `thresh_boxmove`.
   - **Palm rejection**: `MT_PalmCheck=3`, `MT_Palm_lf_size`,
     `MT_Palm_area_type/w/n`, `MT_Palm_onlyLFB`, `PalmRejection_Enable/Time`.
   - **Cirque / pivot / zigzag / edge actions**: `MT_CirqueLogicEnable=1`,
     `MT_Pivot_*` (`MT_Pivot_enough_cnt=2`), `ZigZag_*` (12 values,
     `FUN_0001587c`), `EdgeAction_*` (40 values, `FUN_0006f900`).
4. **Action dispatch** — `FUN_00052904` maps the gesture code (`+0x83c0`) via
   two 9-entry flag arrays (`local_50`, `local_78`) to sideband messages
   (`FUN_00054400`, e.g. `0x82` wheel, `0x2da` scroll cancel) and to standard
   `MOUSE_INPUT_DATA` button/wheel flags; `FUN_0002e768` strips the vendor
   `0x47500000` (GP) / `0x53500000` (SP) `ExtraInformation` tags before
   forwarding to the lower stack.

## 7. Event reporting to the PS/2 mouse stack

`ApfReportMouseDelta` (`0x59190`) builds the final `MOUSE_INPUT_DATA`-shaped report
(`param_2`, 0x18 bytes):

* `+0x4` (`ButtonFlags`): set by `ApfComputeButtonFlags` (`0x52214`) from the
  internal button byte `+0x3082` vs previous `+0x3080`, producing standard
  `MOUSE_LEFTBUTTON_DOWN/UP` (1/2), `MOUSE_RIGHTBUTTON_DOWN/UP` (4/8),
  `MOUSE_MIDDLEBUTTON_DOWN/UP` (0x10/0x20).
* `+0xc` = `rawX(+0x30a0) - prevX(+0x308c)`,
  `+0x10` = `rawY(+0x30a4) - prevY(+0x3090)` (relative motion).
* `+0x14` (`ExtraInformation`) = `0x47500000` ("GP") or `0x53500000` ("SP"),
  ORed with vendor extended flags `+0x2f28` (computed by `ApfComputeButtonFlags`).
* `FUN_00051f04` zeroes motion when `IgnoreOuterAreaData` is set and coordinates
  fall outside the active area `+0x73f8..0x7404`.
* Cursor-speed scaling, jump filter, palm rejection, tap/scroll detection and
  gestures (from `Tapping`, `TapSettings`, `GP_ScrollThreshold_V/H`,
  `CursorSpeedScale_GP`, `MT_Pan_*`, `MT_Pinch_*`, `MT_PalmCheck`, etc.) are
  applied between decode and report in the 0x52000–0x72000 code region.

## 8. Registry surface and IOCTL interface

* `ApfLoadRegistry` (`0x41924`) opens the device's PlugPlay registry key and
  performs **786 registry reads for 709 unique value names** into the device
  context; the complete name→offset map is in `evidence/ghidramcp/registry-reads.json`.
  `ApfLoadModeRegistry` (`0x20a18`) then opens the mode-specific subkey
  (`APF\T3B`, `APF\T3S`, `APF\AG`, `APF\AGP`) and overrides ~65 fields including
  `PinnacleAG_PacketSize`, `PinnacleAG_*_thresh`, `RawModeFilterLevel`,
  `CursorSpeedScale_GP`, `HorizSensitivity`, `VertSensitivity`.
  DLL0508's installed values are in `evidence/ghidramcp/oem4-DLL0508-sections.txt`
  and live `HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\DLL0508\...\Device Parameters`.
  Of the 709 names, **151 are set on this machine** (126 in the top-level key and 27
  in `APF\AGP`, two of them in both; counted 2026-12-25). The rest use built-in
  defaults. Where both keys set a name, the `APF\AGP` value is read later:
  `CursorSpeedScale_GP` is 150 at the top level and 100 in `APF\AGP`.
* `ApfEvtIoctlDispatch` (`0x88a5c`) handles **124 vendor-private IOCTLs** in the
  range `0xD8262408..0xD8262B0C` (full table in `evidence/ghidramcp/ioctl-table.json`).
  Unknown codes return `STATUS_INVALID_DEVICE_REQUEST` (`0xC0000010`),
  unimplemented ones `STATUS_NOT_IMPLEMENTED` (`0xC0000002`).
  `ApfIoctlDisableTouchPad` (`0x38444`, IOCTL `0xD8262488`) takes a 4-byte input
  (0 = resume XY, 1/2 = stop XY, bit1/bit2 special cases for `73 03 c8`) and
  masks `devExt+0x3184`; `DisableTouchPad_Type` (`+0x80c0`) selects alternate
  bitmap-masking mode.

## 9. Annotated function map (GhidraMCP)

35 functions were renamed and given decompiler comments via GhidraMCP
(`evidence/ghidramcp/annotations-applied.json`). Core map:

| Address | Name | Role |
|---|---|---|
| `0x710c4` | `ApfDriverEntry` | PE entry |
| `0x8c008` | `ApfWdfDriverEntry` | WdfDriverCreate |
| `0x873c0` | `ApfEvtDeviceAdd` | KMDF device init |
| `0x87e40` | `ApfEvtPnpPowerCallbacks` | PnP/power IRP preprocess |
| `0x88a5c` | `ApfEvtIoctlDispatch` | 124 IOCTLs |
| `0x38444` | `ApfIoctlDisableTouchPad` | `0xD8262488` |
| `0x408cc` | `ApfInitDefaults` | ~400 defaults |
| `0x41924` | `ApfLoadRegistry` | 786 value reads |
| `0x406ec` | `ApfReadRegistryDword` | single DWORD read |
| `0x20a18` | `ApfLoadModeRegistry` | `APF\AGP` etc. |
| `0x2bdd4` | `ApfLoadGestureRegistry` | MT_* settings |
| `0x2d364` | `ApfApplyFirmwareConfig` | E7-dependent config |
| `0x483ec` | `ApfParseE7Signature` | E7 probe |
| `0x4f4d8` | `ApfLookupE7Signature` | 25-entry signature table |
| `0x4a624` | `ApfSelectInitProfile` | 6 profile bounds |
| `0x4a558` | `ApfComputeActiveArea` | active area clamp |
| `0x4f584` | `ApfIsrWritePort` | PS/2 byte writer |
| `0x47970` | `ApfSendCmdBytes` | PS/2 command sender |
| `0x47884` / `0x478e0` | `ApfCmdTimerCallback` / `ApfCmdTimerArm` | command pacing |
| `0x49680`, `0x48ea0` | `ApfCmdSeq_49680`, `ApfCmdSeq_48ea0` | init state machines |
| `0x56aa4` | `ApfInputByteFilter` | per-byte stream callback |
| `0x1e330` | `ApfPacketDispatch` | MT/GP decision |
| `0x23788` | (not renamed) | **6-byte GP collector, used by this pad** |
| `0x23d40` | (not renamed) | **15x11 bitmap decode, used by this pad** |
| `0x1e198` | `ApfGpCollector` | `PacketSize` GP framing, EC byte 3 `0x89`/`0x8a` only |
| `0x1d9b4` | `ApfGpPacketSizeComplete` | 9-byte GP completion |
| `0x1d390` | `ApfGpDecodePosition` | GP X/Y/Z/buttons |
| `0x1dac0` | `ApfGpAssembleTouchBitmap` | 16x12 sliding-window bitmap (9-byte mode) |
| `0x682d0` / `0x6891c` | `ApfGpFixed6Complete` / `ApfGpBitmap6Decode` | 6-byte GP + bitmap |
| `0x6b0e8` / `0x6b1f8` | `ApfMtCollector` / `ApfMtDecode2Finger` | 2-finger MT |
| `0x57cbc` | `ApfPlainPs2PacketComplete` | plain PS/2 6-byte |
| `0x59190` | `ApfReportMouseDelta` | MOUSE_INPUT_DATA |
| `0x52214` | `ApfComputeButtonFlags` | button down/up flags |

## 10. Limitations, unknowns, and clean-room boundary

* **Signature observed, vendor packets not.** E7 `73 02 64` and EC `88 07 9d` were
  read from this pad by `Dll0508Filter` on 2026-12-20. The path that
  `Apfiltr.sys` takes for that signature is static analysis: no packets have been
  captured while the vendor driver was running, so the 6-byte framing and the init
  registers it writes still need a capture (`docs/PARITY-PLAN.md`, M1).
* The recorded E6 reply (`00 03 64`) fails the ALPS E6 check because the probe omits
  the `E8 00` prefix that Linux sends. It is diagnostic only (issue #18).
* **Ghidra 12.2.0 defect `ghidra-9996`** (switch jump-table flow references) is
  recorded by REA; switch-heavy decompilation (e.g. `ApfEvtIoctlDispatch`) was
  cross-checked by if-chain structure and string/xref evidence, but should not be
  treated as original source.
* No PDB (`Apfiltr.pdb`, GUID `6c5a3801-890f-452c-97fe-48410bcc4835`) is
  available; names above are analyst-assigned from observed behavior, plus
  FLIRT-matched MS VC++ library names.
* Gesture/tap/scroll internals (`0x52000..0x72000`) and the Apoint/DELL user-mode
  companion protocol are only mapped at entry points and registry dependencies;
  a full behavioral reconstruction would require additional passes.
* This is not a split-environment clean room: the same agent ran REA/GhidraMCP and
  writes project docs. Implementation work must remain based on documented
  interoperability facts (this report + Linux ALPS docs + WDK contract), not
  verbatim vendor pseudocode. The proprietary binary is git-ignored and never
  redistributed.

## 11. Concrete gaps this exposes in the current clean-room driver

For this pad, `driver/src/Dll0508Filter.c` already probes the signature, runs the
Linux v3 register init, and decodes the same 6-byte position and bitmap layouts as
the vendor driver (§6.0). Packet decoding is therefore not the main gap. What the
vendor driver has and ours lacks:

1. **Contact and tap filtering**: pressure and contact-count thresholds before a
   touch counts as a tap or as motion (`EnoughZCntForTap`, `ZAdjust_ZThresh`).
2. **Scroll intent**: decide thresholds, angle limits and an axis lock before
   wheel events start (§6.5).
3. **Pointer filtering**: jump filter and cursor-speed scaling (§7).
4. **Gestures beyond taps and two-finger scroll** (§6.6).
5. **Recovery after sleep**: ours returns to basic mouse mode until it is
   triggered again (issue #19).

Two small decode differences (pressure scale, bitmap-packet test) are in §6.0. The
vendor IOCTL surface and `ExtraInformation` tags only matter to Dell's own
companion apps.

## 12. Roadmap

See [PARITY-PLAN.md](PARITY-PLAN.md). The roadmap that used to be here assumed the
9-byte mode and an unknown signature, and has been replaced.
