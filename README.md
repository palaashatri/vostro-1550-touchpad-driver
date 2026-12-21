# Dell Vostro 1550 Touchpad Driver (DLL0508)

## Build / Run / Install

Install the test-signed driver from an **elevated** PowerShell on Windows 10 x64 (build 19041+) with the Dell Touchpad (`ACPI\DLL0508`), a USB mouse attached, and a System Restore point:

```powershell
# 1. Enable test signing (development machines only), then reboot:
bcdedit /set testsigning on

# 2. After reboot: trust the bundled test cert, run pnputil,
#    and print the device stack for verification:
powershell -ExecutionPolicy Bypass -File .\installer\install-driver.ps1

# 3. Roll back to the vendor driver at any time:
powershell -ExecutionPolicy Bypass -File .\installer\uninstall-driver.ps1
```

Build from source with Visual Studio 2022 and Windows SDK/WDK 26100:

```powershell
driver\build.cmd        # observe-only filter
driver\build.cmd probe  # one-shot probe variant
tests\build.cmd         # decoder tests
```

## License

MIT. See [LICENSE](LICENSE).
