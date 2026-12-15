# Discovery: WDF_Violation boot loop (probe build v2)

Status: **root cause identified and fixed in source; CI compile-validated;
not re-tested on the live machine** (the owner's touchpad is running the
WHQL Dell/Alps stack). No crash dump survived, so the bugcheck code is
inferred from the reported "WDF Violation" text plus a documented KMDF
contract — see [Confidence and caveats](#confidence-and-caveats).

## TL;DR

The probe build v2 crashed during `EvtDeviceAdd` because it called

```c
WdfFdoInitWdmGetPhysicalDevice(DeviceInit)
```

**after** `WdfDeviceCreate(&DeviceInit, ...)`. `WdfDeviceCreate` sets the
`WDFDEVICE_INIT` pointer to `NULL` on success; every FDO initialization
API must be called before it. Passing the consumed `DeviceInit` violates
KMDF's **DeviceInitAPI** rule and bugchecks `0x10D` (`WDF_Violation`).

The call was introduced by commit **`f8bae14`** ("Probe diagnostics v2:
full-path registry stage writes", 2026-12-14 02:03:35 +0530) and survived
every later fix (`d6d1331`, `23cade5`, `05c6b21`, `f76de6a`). Probe v1
did not contain it, which is why v1 did not blue-screen.

The second ingredient was that the probe ran **automatically at every
device start**. There was no arm flag, so the first boot after install
executed the faulty AddDevice path, and every reboot would repeat it: a
boot loop. The fix removes the post-create `DeviceInit` access entirely
and makes the probe one-shot (armed in the registry, cleared and flushed
before any command is sent).

## Incident timeline

All times UTC+05:30 (machine local time). The machine is a Dell Vostro
1550 running Windows 10 Enterprise LTSC 19044.

| When | What happened | Evidence |
|---|---|---|
| 2026-12-13 | Probe v1 built and installed. No values appeared under the device registry key. No crash. | commit `856d40f`; prior session |
| 2026-12-14 02:03:35 | Probe v2 committed: stage diagnostics + instance-ID capture + full-path `ZwOpenKey` writes. | commit `f8bae14` |
| 2026-12-14 (after 02:03) | v2 package installed; next boot blue-screened with "WDF Violation". The owner restored a checkpoint. | owner's report at 03:04 IST |
| 2026-12-14 later | Follow-up "hardening" commits. None removed the post-create call. | `d6d1331`, `23cade5`, `05c6b21`, `f76de6a` |
| 2026-12-15 | Vendor WHQL package restored; touchpad working. Test-signed package blocked with Problem Code 52 because test signing was off after the reset. | `docs/BUILD.md` addendum, PnP state |
| 2026-12-16 | Root cause traced with `git log -S`; fix implemented; CI compile gate added. | this document |

No minidump was written or survived the checkpoint restore, so the exact
stop code string is from the owner's report, not from a dump.

## The offending code (pre-fix `f76de6a`)

`driver/src/Dll0508Filter.c`, `Dll0508Filter_EvtDeviceAdd`:

```c
    status = WdfDeviceCreate(&DeviceInit, &deviceAttributes, &device);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    /* ... queue creation ... */

#if DLL0508_ENABLE_PROBE
    {
        PDLL0508_FILTER_CONTEXT ctx = FilterGetData(device);
        ULONG required = 0;
        ctx->DeviceHandle = device;
        KeInitializeEvent(&ctx->ProbeEvent, SynchronizationEvent, FALSE);

        /* Capture instance ID now (physical device only available via
         * DeviceInit here) for later registry diagnostics. */
        (void)IoGetDevicePropertyData(
            WdfFdoInitWdmGetPhysicalDevice(DeviceInit),   /* <-- illegal */
            &Dll0508DevpropInstanceId,
            LOCALE_NEUTRAL,
            0,
            sizeof(ctx->ProbeInstanceId),
            ctx->ProbeInstanceId,
            &required,
            &propertyType);
        /* ... work item creation, then enqueue on HOOK_MOUSE ... */
    }
#endif
```

The exact line was added by `f8bae14` as:

```c
+        (void)IoGetDevicePropertyData(
+            WdfFdoInitWdmGetPhysicalDevice(DeviceInit),
+            &DEVPKEY_Device_InstanceId,
+            ...
```

`git log -S 'WdfFdoInitWdmGetPhysicalDevice' -- driver/src/Dll0508Filter.c`
returns exactly one commit: `f8bae14`. Every later commit still contains
the call (checked at each commit):

```
f8bae14  WdfFdoInitWdmGetPhysicalDevice(DeviceInit)   [introduced]
d6d1331  WdfFdoInitWdmGetPhysicalDevice(DeviceInit)   [DEVPROPKEY symbol changed]
23cade5  WdfFdoInitWdmGetPhysicalDevice(DeviceInit)   [stored in local + NULL-checked]
05c6b21  WdfFdoInitWdmGetPhysicalDevice(DeviceInit)
f76de6a  WdfFdoInitWdmGetPhysicalDevice(DeviceInit)
```

The `23cade5` "hardening" is particularly misleading: it added

```c
PDEVICE_OBJECT physicalDevice =
    WdfFdoInitWdmGetPhysicalDevice(DeviceInit);
if (physicalDevice != NULL) { ... }
```

That checks the *result* of an already-illegal call. The framework
verifies the `DeviceInit` argument, so a NULL check after the call cannot
make it legal.

## Why it is a KMDF violation

Microsoft documents the contract in three places:

1. **`WdfDeviceCreate`** (wdfdevice.h): "If **WdfDeviceCreate** encounters
   no errors, it sets the pointer to **NULL**." and "After the driver
   calls **WdfDeviceCreate**, it can no longer access the
   WDFDEVICE\_INIT structure."
   <https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/wdfdevice/nf-wdfdevice-wdfdevicecreate>

2. **DeviceInitAPI rule (KMDF)**: "For an FDO device, the framework device
   object initialization methods and the framework FDO initialization
   methods must be called before the driver calls the **WdfDeviceCreate**
   method for the device object. ... cannot be called after the driver
   calls **WdfDeviceCreate**."
   <https://learn.microsoft.com/en-us/windows-hardware/drivers/devtest/kmdf-DeviceInitAPI>

3. The FDO init API itself (`WdfFdoInitWdmGetPhysicalDevice`) is an FDO
   initialization method and reads the `WDFDEVICE_INIT` structure. With
   the consumed pointer the framework detects invalid state and raises
   the KMDF violation bugcheck (`0x10D`, `WDF_Violation`).

This is not a race, a timing issue, or a hardware interaction: it is a
deterministic API-order violation on the normal AddDevice path. That
matches the observed behavior (crash on boot, repeatable) and the v1/v2
delta (v1 had no such call).

## Contributing changes (all of them)

| Commit | Change | Role in the incident |
|---|---|---|
| `856d40f` | Implement Phase 2a probe (v1) | No instance-ID capture, no crash. It did not produce registry values. |
| `f8bae14` | Probe diagnostics v2: stage writes + instance-ID capture | **Primary cause**: added the post-create `WdfFdoInitWdmGetPhysicalDevice(DeviceInit)` call. |
| `d6d1331` | Correct internal-IOCTL API + local `DEVPROPKEY` | Kept the illegal call; only replaced `DEVPKEY_*` with a local key definition. |
| `23cade5` | "Probe hardening from adversarial review" | Kept the illegal call and added a NULL check on its result; did not fix the API order. |
| `05c6b21` | Unified `build.cmd`; probe via `DLL0508_PROBE=1` | Build/packaging only; call unchanged. |
| `f76de6a` | One-step elevated probe cycle | Automation only; made reinstalling the still-broken build easier, and the probe still ran at boot. |
| `282939e` | Post-restore recovery + safety-hold docs | Documented the crash but not the cause; no code fix. |

Two design decisions turned a single AddDevice fault into a boot loop:

1. **Automatic boot-time probing.** The work item was enqueued from
   `IOCTL_INTERNAL_I8042_HOOK_MOUSE` on every device start, with no
   persistent arm. Any defect in the probe path was therefore guaranteed
   to repeat on the next boot.
2. **Diagnostics coupled to device identity.** To write to the device's
   `Device Parameters` key, v2 needed the instance ID and reached for the
   only object that had it at that point — the already-consumed
   `DeviceInit`. The driver's own service key would have needed no PDO at
   all.

The earlier failure (v1 "no values") was in the registry-write path, not
in the probe commands. The v2 attempt to fix the write path is what added
the fatal call — a classic case of a diagnostics change expanding the
failure domain.

## What did *not* cause it

These were investigated and cleared; recording them prevents the same
false leads from recurring:

- **1-byte write-buffer sends.** Microsoft's
  `IOCTL_INTERNAL_I8042_MOUSE_WRITE_BUFFER` page says the input length
  "must be greater than 1", but the working vendor driver on this exact
  machine sends 1 byte. Decompiled `Apf_SendCmdBytes`
  (`evidence/decompiled-apfiltr/functions/0x47970.c`) does
  `ExAllocatePoolWithTag(0,1,...)`, writes one byte, and issues IOCTL
  `0xf3fc7` with a 1-byte descriptor. Our send path matches the vendor.
  The "no values" was a registry-write problem, not a send problem.
- **Hook IOCTL completion.** A review suspected that the filter must
  complete `IOCTL_INTERNAL_I8042_HOOK_MOUSE` itself. Microsoft's page says
  i8042prt sends the request "to the top of the mouse device stack"; the
  filter saves/replaces the callbacks and forwards the request down. The
  code does exactly that (Moufiltr pattern), and v0.1 worked on hardware.
- **Packet transform / decoder.** `DLL0508_ENABLE_TRANSFORM` defaults to
  0, and the probe never sets the transform flag. No decoder ran during
  the crash path.
- **The INF or service install.** The vendor package's WHQL driver loads
  fine; the only post-restore failure was the test-signed package being
  blocked with Code 52 when test signing was off — a signing-state issue,
  not the boot-loop cause.
- **`ZwSetValueKey`/`ZwOpenKey` themselves.** Kernel registry writes are
  safe at PASSIVE_LEVEL. The illegal part was how the key path was
  obtained, not the write itself.

## The fix

Implemented in `driver/src/Dll0508Filter.c` / `.h`:

1. **No post-create `DeviceInit` use at all.** The instance-ID capture,
   `WdfFdoInitWdmGetPhysicalDevice`, `IoGetDevicePropertyData`, the local
   `DEVPROPKEY`, and `<devpropdef.h>` are deleted. The only `DeviceInit`
   calls are `WdfFdoInitSetFilter` and `WdfDeviceInitSetDeviceType`,
   both before `WdfDeviceCreate`.
2. **Diagnostics moved to the driver's own service key**:
   `HKLM\SYSTEM\CurrentControlSet\Services\Dll0508Filter\Parameters`
   (`Dll0508ProbeE6/E7/EC/Class/E6Valid/Stage/Status/Result`). This needs
   only `WdfDriverOpenParametersRegistryKey` and cannot touch PnP device
   state.
3. **One-shot arm.** `EvtDeviceAdd` reads DWORD `ProbeOnConnect` from that
   key. If it is 1, the driver writes 0 and calls `ZwFlushKey` **before
   any probe command**. The work item is created and enqueued only when
   the arm was consumed. A bugcheck during probing therefore cannot repeat
   on the next boot; the installed driver falls back to observe-only.
4. **Probe reply hygiene.** ACK `0xFA` and RESEND `0xFE` are swallowed and
   not counted; the DPC is queued only on the exact expected reply count
   (no stale signal for the next entry); `F4` re-enables the device on
   every path.
5. **Transform stays gated off.** The ISR transform now requires
   `ctx->TransformActive`, which nothing sets. The probe sets `ctx->Proto`
   for diagnostics only. `TransformActive` is reserved for future Phase 2b
   mode-init, after which a protocol with a real decoder is required
   (`alps_proto_has_decoder`).
6. **Compile gate.** `.github/workflows/build.yml` builds observe-only,
   probe, and transform configurations on `windows-2022` (VS2022 + WDK
   26100) and runs the 41 decoder tests. `driver/build.cmd` now discovers
   any VS2022 edition and WDK 26100 patch directory instead of hardcoding
   BuildTools.

Safety properties after the fix:

- Shooting the probe path can produce at most one bad boot. On the next
  boot the arm is already 0, so the probe never runs.
- The observe-only build is byte-for-byte the same behavior as v0.1: it
  sends no commands and alters no packets.
- The probe never enables transform, so a mis-identified protocol cannot
  cause the driver to swallow stock PS/2 packets.

## Re-testing safely (not done on the live machine)

Do not install anything until CI is green. When hardware validation is
wanted:

1. Attach a USB mouse; create a System Restore point.
2. Enable test signing (`bcdedit /set testsigning on`), reboot.
3. Install the probe package (`tools/elevated-probe-safe-cycle.ps1` or
   `installer/install-driver.ps1` with the probe build), reboot if
   `pnputil` says 3010.
4. Run `tools/probe-run.ps1` elevated. It arms `ProbeOnConnect`, restarts
   the device, and prints the `Dll0508Probe*` values from the service
   key. The driver clears and flushes the arm before sending anything.
5. If the machine bugchecks anyway, reboot: the probe is disarmed. Roll
   back with `installer/uninstall-driver.ps1` and restore the vendor
   package. Recovery details are in `docs/BUILD.md`.

## Confidence and caveats

- **High confidence in the code defect.** The commit, the exact call, the
  Microsoft contract, the v1/v2 delta, and the survival of the call
  through every later fix are all verified.
- **Bugcheck code is inferred.** The owner's report said "WDF Violation";
  no dump survived the checkpoint restore. `0x10D` is the documented
  KMDF violation bugcheck and fits the DeviceInitAPI rule. If the owner
  can recover the stop code or a dump later, update this document.
- **The crash was not reproduced after the fix.** The project deliberately
  did not install the probe build on the live machine. CI compilation and
  unit tests are the current gate.
- **Event 219 is separate.** `Kernel-PnP 219` ("The driver
  \Driver\Dll0508Filter failed to load for the device
  ACPI\DLL0508\4&2fabce83&0") was observed after the restore, when test
  signing was off; it explains the Code 52 state, not the blue screen.

## References

- Microsoft, `WdfDeviceCreate`:
  <https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/wdfdevice/nf-wdfdevice-wdfdevicecreate>
- Microsoft, DeviceInitAPI rule (KMDF):
  <https://learn.microsoft.com/en-us/windows-hardware/drivers/devtest/kmdf-DeviceInitAPI>
- Microsoft, `IOCTL_INTERNAL_I8042_HOOK_MOUSE`:
  <https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntdd8042/ni-ntdd8042-ioctl_internal_i8042_hook_mouse>
- Microsoft, `IOCTL_INTERNAL_I8042_MOUSE_WRITE_BUFFER`:
  <https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntdd8042/ni-ntdd8042-ioctl_internal_i8042_mouse_write_buffer>
- Vendor send routine (local evidence, not redistributed):
  `evidence/decompiled-apfiltr/functions/0x47970.c`
- Incident addendum and rollback steps: `docs/BUILD.md`
- Probe design and vendor sequences: `docs/PHASE2.md`
