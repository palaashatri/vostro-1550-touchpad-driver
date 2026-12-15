# Architecture

## Stack position

```
Win32k / Raw Input
└─ mouclass.sys                  (Mouse class driver)
   └─ Dll0508Filter.sys          (THIS driver, KMDF upper filter)
      └─ i8042prt.sys            (PS/2 port function driver, keeps PnP/IRQ/power)
         └─ ACPI PDO             (ACPI\DLL0508 on the Dell Vostro 1550)
```

This is the same position the vendor `ApfiltrService` filter occupies
(verified live: `DEVPKEY_Device_Stack` =
`\Driver\mouclass, \Driver\ApfiltrService, \Driver\i8042prt, \Driver\ACPI`),
and the position Microsoft documents for PS/2 absolute pointing devices
in the Moufiltr sample. The filter never replaces `i8042prt`: the 8042
controller is shared with the PS/2 keyboard, and reimplementing the
mouse half of the port driver while `i8042prt` still owns the keyboard
half is the highest-risk option (see subagent research summary in
`docs/REA-ANALYSIS.md` references).

Precision TouchPad (Settings → Touchpad gestures) is **not** a goal of
this design: PTP devices must present HID top-level collections, which a
PS/2 ALPS chip cannot do without a separate virtual-HID project. This
driver delivers a normal mouse-class device with touchpad-correct
movement/buttons.

## Extension points used (Microsoft-documented)

| Request | What the filter does |
|---|---|
| `IOCTL_INTERNAL_MOUSE_CONNECT` | Saves mouclass `CONNECT_DATA`, substitutes its own service callback + device object, forwards the request. |
| `IOCTL_INTERNAL_I8042_HOOK_MOUSE` | Saves i8042prt's context/callbacks (`QueueMousePacket`, `IsrWritePort`, `CallContext`), substitutes its own ISR hook, forwards. |
| `IOCTL_INTERNAL_MOUSE_DISCONNECT` | Returns `STATUS_NOT_IMPLEMENTED` (same lifecycle choice as Microsoft's Moufiltr sample). |
| Everything else | Passed through untouched (`SEND_AND_FORGET`). |

Data flow: i8042prt ISR → filter ISR hook (DIRQL) → i8042prt ISR DPC →
filter service callback → saved mouclass callback → mouclass queue →
Win32k. The default queue is **parallel** dispatch: i8042prt sends the
connect/hook requests synchronously and waits, so a sequential queue
would deadlock (documented in the Moufiltr sample and implemented here).

## Phases

- **Phase 0/1 — observe (v0.1, this repo):** hooks installed; ISR hook
  copies each data byte to a preallocated ring buffer (interlocked index
  only — no paged memory, no blocking at DIRQL), chains to any upper
  hook, and always sets `ContinueProcessing=TRUE`. Service callback is
  a pure pass-through. **No commands are ever sent to the touchpad**, so
  the device stays in stock PS/2 relative mode and pointer behavior is
  unchanged. Safe to install test-signed.
- **Phase 2 — probe + transform:** a probe build may send the E6/E7/EC
  identification sequences at passive level via
  `IOCTL_INTERNAL_I8042_MOUSE_WRITE_BUFFER` (synchronized with the ISR),
  classify with `alps_classify()`, and then — only after an explicit
  Phase 2b mode-init — enable absolute mode per protocol. The probe is
  **one-shot**: `EvtDeviceAdd` consumes a registry arm
  (`ProbeOnConnect`) and flushes it before any command, so a probe
  bugcheck cannot boot-loop the machine. The ISR hook may consume bytes
  (`DLL0508_ENABLE_TRANSFORM`) only when the runtime `TransformActive`
  flag is set and the protocol has a real decoder; decode with the shared
  `alps_decoder.h`, fill `MOUSE_INPUT_DATA`, and report via the saved
  `QueueMousePacket(CallContext)`. Any unknown protocol or decode failure
  falls back to pass-through — the driver must never guess a packet
  format.
- **Phase 3 — gestures/config (optional):** tap/scroll synthesis in the
  service callback or a companion user-mode config service over a
  device interface. Out of scope for the kernel packet path.

## Safety rules baked into the design

1. Observe-only is the default build. The probe build sends commands
   only after a one-shot registry arm is consumed and flushed; transform
   is compile-time opt-in **and** runtime-gated on `TransformActive` plus
   a protocol with a pass-through-safe decoder.
2. Never touch `WDFDEVICE_INIT` after `WdfDeviceCreate`. The framework
   NULLs it; doing so is a KMDF DeviceInitAPI violation (0x10D
   `WDF_Violation`). See `docs/DISCOVERY-WDF-VIOLATION.md`.
2. The INF matches `ACPI\DLL0508` exactly — never `*PNP0F13` — so no
   other PS/2 mouse can be captured by accident.
3. ISR-hook work is O(1) byte copy in observe mode; all parsing beyond
   a 6-byte assembly (transform mode) is already bounded and lock-free.
4. Rollback is one registry/driver-package step (see `docs/BUILD.md`):
   reinstalling the Dell package or removing the `UpperFilters` value
   from the offline registry in Windows RE restores the stock stack.
   A USB mouse + the separate PS/2 keyboard stack remain usable
   throughout development.
