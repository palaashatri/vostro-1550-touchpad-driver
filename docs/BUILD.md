# Build, test-sign, install, rollback

Target machine used for development: Dell Vostro 1550, Windows 10
Enterprise LTSC x64 (build 19044), legacy BIOS A06. All driver install
steps below require an **elevated** PowerShell (the development shell
used for analysis was intentionally non-elevated).

> Safety first: keep a USB mouse (and ideally a USB keyboard) attached
> while testing any input filter driver. Create a System Restore point
> before first install. The stock fallback is always available: the
> PS/2 keyboard is a separate stack (`kbdclass`/`i8042prt` keyboard
> device) and is not touched by this driver.

## Prerequisites

- Visual Studio 2022 with the **Windows Driver Kit (WDK)** for Windows
  10/11 (KMDF 1.31 matches `KmdfLibraryVersion=1.31` in the INF and
  ships inbox with the target OS).
- The portable toolchains used for REA/decoder work (Node 24, Ghidra,
  JDK 25, Zig) are **not** needed to build the driver; see
  `docs/REA-ANALYSIS.md` for how they were used.

## Build

1. Open `driver/` in a KMDF project (add `src/Dll0508Filter.c`, include
   `driver/shared/alps_decoder.h`), configuration `x64`, or compile
   from a WDK command prompt, e.g.:

   ```bat
   cl /kernel /W4 /D_AMD64_ /DWIN32 /DNTDDI_VERSION=0x0A000004 ^
      /I "C:\Program Files (x86)\Windows Kits\10\Include\10.0.19041.0\km" ^
      /I "C:\Program Files (x86)\Windows Kits\10\Include\10.0.19041.0\shared" ^
      /I "C:\Program Files (x86)\Windows Kits\10\Include\10.0.19041.0\um" ^
      /c src\Dll0508Filter.c
   ```

   (Adjust paths to your WDK version. The default build is
   observe-only; `DLL0508_ENABLE_TRANSFORM=1` is opt-in, see
   `docs/ARCHITECTURE.md`.)
2. Link `Dll0508Filter.sys` (`/DRIVER /KERNEL /SUBSYSTEM:NATIVE
   /ENTRY:FxDriverEntry /NODEFAULTLIB`) against `ntoskrnl.lib`,
   `hal.lib`, `wmilib.lib`, `BufferOverflowFastFailK.lib` (Win10+;
   `BufferOverflowK.lib` is Win7-era), `WdfLdr.lib`, and the KMDF stub
   `WdfDriverEntry.lib` from `Lib\wdf\kmdf\x64\1.31` — the stub's
   `FxDriverEntry` binds the framework version and calls our
   `DriverEntry`. Pin KMDF 1.31 in include dir, lib dir, and INF
   (`KmdfLibraryVersion=1.31`): WDK 26100's default stub is 1.33,
   which will not load on Windows 10 19044. Verify the 1.31 folders
   exist before building (`dir "%KITS%\Lib\wdf\kmdf\x64\1.31"`).
   Catalog with `inf2cat /driver:<pkg> /os:10_VB_X64,10_GE_X64` and
   test-sign the `.cat` with `signtool` (SHA256).

## Test-signing (development machines only)

Windows 10 x64 (≥1607) refuses production-unsigned kernel drivers.
For your own test machine:

```powershell
# Elevated PowerShell:
bcdedit /set testsigning on
# Reboot. You will see a "Test Mode" watermark.
```

The Vostro 1550's legacy BIOS has no Secure Boot policy to block this
(verify in an elevated prompt with `Confirm-SecureBootUEFI`); on
Secure-Boot machines you must disable Secure Boot in firmware first
(and expect BitLocker/HVCI caveats — Memory Integrity must be off for
unsigned/test-signed development drivers).

Create a test certificate, build the catalog, and sign:

```powershell
New-SelfSignedCertificate -Type CodeSigningCert `
  -Subject "CN=Dell0508Filter Test" -CertStoreLocation Cert:\CurrentUser\My
# Import to LocalMachine Root + TrustedPublisher, then:
inf2cat /driver:<package-dir> /os:10_X64
signtool sign /fd SHA256 /s My /sha1 <your-cert-thumbprint> /t http://timestamp.digicert.com `
  <package-dir>\Dll0508Filter.cat <package-dir>\Dll0508Filter.sys
```

Redistributing a driver anyone else can load on a stock Windows 10/11
machine requires Hardware Dev Center signing (attestation at minimum,
full HLK/WHCP for Windows Update). That is outside this repo's scope;
see Microsoft's "Driver signing policy" documentation.

## Install (replaces the vendor filter for DLL0508 only)

```powershell
pnputil /add-driver .\Dll0508Filter.inf /install
# Verify the stack now shows the new filter:
Get-PnpDeviceProperty -InstanceId 'ACPI\DLL0508\4&2FABCE83&0' `
  -KeyName DEVPKEY_Device_Stack,DEVPKEY_Device_UpperFilters
# Expected: \Driver\mouclass, \Driver\Dll0508Filter, \Driver\i8042prt, \Driver\ACPI
```

The INF matches `ACPI\DLL0508` exactly and writes
`UpperFilters=Dll0508Filter`, so the vendor `ApfiltrService` filter is
replaced for this device while it is active. The vendor package
remains in the driver store for rollback.

## Rollback

Easiest (system running, keyboard works):

```powershell
pnputil /delete-driver oemXX.inf /uninstall   # our package (find its oem name first)
# then reinstall/select the Dell Touchpad driver (oem3.inf, Apfiltr)
pnputil /add-driver D:\Dell\Apfiltr.inf /install
```

If input is lost at boot, boot Windows Recovery Environment, load the
offline registry hive
`HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\DLL0508\...`, delete the
`UpperFilters` value (or set it back to `ApfiltrService`), and reboot.

## Hardware validation log (2026-12-13, Dell Vostro 1550)

- Built with MSVC 14.44 + WDK 26100 (`driver/build.cmd`), KMDF 1.31 stub
  (`FxDriverEntry`), clean at `/W4` (only benign WDK-header C4324).
- Test-signed (SHA256, `inf2cat /os:10_VB_X64,10_GE_X64`, sign `.sys` →
  catalog → sign `.cat`); certificate trusted machine-wide; test-signing
  enabled (legacy BIOS — no Secure Boot conflict).
- `pnputil /add-driver` published `oem10.inf` (exit 3010 = reboot needed);
  after reboot: stack `mouclass → Dll0508Filter → i8042prt → ACPI`,
  service `RUNNING`, device OK. **Basic movement + clicks verified by
  the machine owner.** Two-finger/edge scrolling and gestures do not work
  in this observe-only build — expected: they require the vendor filter's
  extended device mode (Phase 2 probe/transform in `docs/ARCHITECTURE.md`).
- Rollback: package deleted, `UpperFilters` restored to
  `ApfiltrService`, vendor `oem3.inf` confirmed in store, test-signing
  turned off. Running stack flips back after the rollback reboot.

### Incident addendum (2026-12-14): probe v2 WDF_Violation boot loop

The Phase 2a probe v2 build was installed and the machine blue-screened
on the next boot (owner-reported "WDF Violation"; no minidump survived
the checkpoint restore). The root cause is now identified: commit
`f8bae14` added `WdfFdoInitWdmGetPhysicalDevice(DeviceInit)` **after**
`WdfDeviceCreate` in `Dll0508Filter_EvtDeviceAdd`. `WdfDeviceCreate`
sets `DeviceInit` to `NULL`; FDO init APIs must be called before it
(KMDF DeviceInitAPI rule), so this is a deterministic `0x10D`
`WDF_Violation`. The probe also ran at every device start, with no
one-shot arm, which is why the fault looped on boot. Full timeline,
code, evidence, and the list of commits that kept the call are in
[`docs/DISCOVERY-WDF-VIOLATION.md`](DISCOVERY-WDF-VIOLATION.md).

Fixed by removing all post-create `DeviceInit` access (including the
instance-ID capture) and writing diagnostics to the driver's service
`Parameters` key instead. The probe now requires a one-shot
`ProbeOnConnect` DWORD that `EvtDeviceAdd` clears and flushes **before**
any command is sent, so a probe bugcheck cannot repeat on the next boot.

**Safety hold: no probe build has been re-installed on the live machine.**
CI (`.github/workflows/build.yml`) compiles observe-only, probe, and
transform configurations and runs the decoder tests. Before any future
driver test: fresh System Restore point, USB mouse attached, test
signing enabled deliberately, and document the run. Rollback remains
`installer/uninstall-driver.ps1` (vendor WHQL package restore).

## Decoder tests (no WDK needed)

```bat
zig cc -std=c99 -Wall -Wextra -o packet_tests.exe packet_tests.c
packet_tests.exe   :: 41 checks, 0 failures
```

Verified with Zig 0.15.1 on the development machine. Any C99 compiler
works; the test file has no Windows dependencies.
