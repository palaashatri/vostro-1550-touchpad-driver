# Dell Vostro 1550 Touchpad Driver (DLL0508)

A clean-room, open-source Windows driver for the Dell Touchpad in the Dell Vostro 1550 (`ACPI\DLL0508`, Alps Electric, PS/2), reverse-engineered with [REA](https://github.com/morluto/rea) from the installed vendor driver and rebuilt from public protocol documentation. It replaces the Alps filter in the same stack position with an original KMDF filter (`Dll0508Filter`), keeping Microsoft's `i8042prt` PS/2 port driver as the function driver.

## Features

- Hardware identification for the Vostro 1550 / DLL0508, verified live (PnP IDs, stack, registry, INF)
- Portable C99 ALPS packet decoders (Linux-documented v1/v2/v3) with 41 unit checks
- KMDF filter driver v0.1, observe-only: hooks the `i8042prt` extension points, logs raw bytes and changes no input behaviour
- One-shot Phase 2a probe (E6/E7/EC), armed only via `ProbeOnConnect`, with results written to the service `Parameters` key
- Settings application mirroring the vendor Dell Touchpad utility panels
- CI compile gate on `windows-2022` with WDK 26100, running the decoder tests

## Requirements

- Windows 10 x64 (build 19041+) with the Dell Touchpad and a USB mouse attached
- Elevated PowerShell and a System Restore point
- To build: Visual Studio 2022 and Windows SDK/WDK 26100 (KMDF 1.31)

## Install

```powershell
# 1. Enable test signing (development machines only), then reboot:
bcdedit /set testsigning on

# 2. After the reboot, trust the bundled test certificate,
#    run pnputil and print the device stack for verification:
powershell -ExecutionPolicy Bypass -File .\installer\install-driver.ps1

# 3. Roll back to the vendor driver at any time:
powershell -ExecutionPolicy Bypass -File .\installer\uninstall-driver.ps1
```

Test signing is a development feature; production deployment requires Hardware Dev Center (WHCP/attestation) signing. See [docs/BUILD.md](docs/BUILD.md) for the full procedure, including WinRE rescue.

## Build

```powershell
driver\build.cmd            # observe-only Dll0508Filter.sys
driver\build.cmd probe      # one-shot probe variant
driver\build.cmd transform  # compile-check the still-gated transform
tests\build.cmd             # decoder tests
```

## Usage

After installing, v0.1 behaves exactly like the stock touchpad: it observes packets only. The settings application (`app\TouchpadSettings.exe` in the release zip, source in `app\src\`, built by `app\build-settings.cmd`) mirrors the vendor Dell Touchpad utility panels and persists to `HKLM\SOFTWARE\Dell0508Filter\Settings`.

## License

MIT. See [LICENSE](LICENSE).
