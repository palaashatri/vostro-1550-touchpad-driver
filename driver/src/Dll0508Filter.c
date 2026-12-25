/*
 * Dll0508Filter.c - KMDF upper filter for Dell Touchpad (ACPI\DLL0508).
 *
 * Written for this project from the Microsoft-documented i8042prt
 * filter contract (IOCTL_INTERNAL_MOUSE_CONNECT /
 * IOCTL_INTERNAL_I8042_HOOK_MOUSE). See docs/ARCHITECTURE.md for the
 * phased design and docs/PROTOCOL.md for packet formats.
 *
 * v0.1 behavior (default build): observe-only. The ISR hook copies each
 * data byte into a ring buffer, chains to any upper hook, and always
 * lets i8042prt process the byte normally. No device commands are sent
 * and no packets are altered, so installing this filter does not change
 * pointer behavior vs. the stock PS/2 path.
 *
 * Probe builds (DLL0508_ENABLE_PROBE) additionally run the Phase 2a
 * identification sequence, but ONLY when the one-shot ProbeOnConnect
 * registry arm was present: the arm is read, cleared, and flushed in
 * the bring-up work item before any command is sent (EvtDeviceAdd does
 * not consume it - the install-time re-enumeration did that before).
 *
 * Transform builds (DLL0508_ENABLE_PROBE + DLL0508_ENABLE_TRANSFORM,
 * pull in the probe workset) additionally put a probed ALPS v3
 * "Pinnacle" pad into 6-byte absolute mode using the public Linux
 * alps.c hw_init sequence, then decode position/bitmap packets in the
 * ISR hook: single finger -> relative motion (buttons included),
 * two or more fingers -> cursor suppressed and vertical/horizontal
 * wheel events synthesized from finger movement. Transform activates
 * only after successful identification AND register init; any failure
 * exits command mode, re-enables the pad in stock mode, and leaves
 * TransformStatus=1 as a boot-loop brake (see Dll0508Filter.h).
 */
#include "Dll0508Filter.h"

#if DLL0508_ENABLE_TRANSFORM
/* M2 refactor: map legacy context field names onto the portable core state
 * so the ISR/service path and power callbacks keep their existing structure
 * while pointer/tap/scroll decisions live in driver/shared/alps_core.c. */
#define PrevX             Core.prev_x
#define PrevY             Core.prev_y
#define PrevButtons       Core.prev_buttons
#define PositionValid     Core.position_valid
#define MoveAccumX        Core.move_accum_x
#define MoveAccumY        Core.move_accum_y
#define TouchActive       Core.touch_active
#define TouchMaxFingers   Core.touch_max_fingers
#define TouchStartX       Core.touch_start_x
#define TouchStartY       Core.touch_start_y
#define TouchStartTicks   Core.touch_start_ticks
#define TouchMoved        Core.touch_moved
#define TouchExpired      Core.touch_expired
#define TouchButtonSeen   Core.touch_button_seen
#define TouchTapBlocked   Core.touch_tap_blocked
#define TapLockoutTicks   Core.tap_lockout_ticks
#define FingerCount       Core.finger_count
#define ScrollActive      Core.scroll_active
#define ScrollLastX       Core.scroll_last_x
#define ScrollLastY       Core.scroll_last_y
#define ScrollAccumX      Core.scroll_accum_x
#define ScrollAccumY      Core.scroll_accum_y
#define WheelEvents       Core.wheel_events
#endif

#if DLL0508_ENABLE_PROBE || DLL0508_ENABLE_TRANSFORM
static VOID Dll0508Filter_CmdDpcRoutine(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2);

static BOOLEAN Dll0508Filter_ReadAndClearProbeArm(_In_ WDFDRIVER Driver);

static VOID Dll0508Filter_CopyWide(
    _Out_ PWCHAR Destination,
    _In_ ULONG DestinationChars,
    _In_ PCWSTR Source);

static BOOLEAN
Dll0508Filter_ReadULongValue(
    _In_ PDLL0508_FILTER_CONTEXT Ctx,
    _In_ PCWSTR ValueName,
    _In_ ULONG DefaultValue,
    _Out_ ULONG *Value);

static NTSTATUS
Dll0508Filter_WriteULongValue(
    _In_ PDLL0508_FILTER_CONTEXT Ctx,
    _In_ PCWSTR ValueName,
    _In_ ULONG Value);

static VOID Dll0508Filter_DelayMs(_In_ LONG Milliseconds);

#if DLL0508_ENABLE_TRANSFORM
static VOID Dll0508Filter_ApplyTuning(_In_ PDLL0508_FILTER_CONTEXT Ctx);
#endif
#endif

/* Manual bring-up trigger control device name (user-mode path
 * \\.\Dll0508Bringup). Created in DriverEntry. A dedicated control
 * device is required because a PnP device interface resolves to the
 * TOP of the device stack (mouclass), which rejects unknown IOCTLs with
 * STATUS_INVALID_DEVICE_REQUEST before they can reach this filter. */

/*
 * Driver-wide bring-up state (see Dll0508Filter.h for why this is not
 * per-device context). Zero-initialized at driver load; survives
 * device stop/start cycles within a boot, resets on driver reload.
 */
static volatile LONG g_BringupActive;
static volatile LONG g_AttemptThisBoot;
static volatile LONG g_BringupSeq;
/* Context of the most recent AddDevice incarnation. PnP recreates the
 * device object at boot (observed live 2026-12-16: two AddDevice
 * calls, bring-up on the first incarnation wedged sending to its
 * tearing-down I/O target). A work item whose context is no longer
 * current must abort silently; the newest incarnation runs its own. */
static volatile PVOID g_CurrentCtx;
static volatile LONGLONG g_LastAddTick; /* unbiased tick of last AddDevice */
/* Driver handle captured in DriverEntry. Registry helpers must use
 * this, never WdfDeviceGetDriver(deadDeviceHandle): a work item on a
 * dying incarnation dereferencing its deleted device handle is a
 * use-after-free (candidate cause of the 2026-12-16 blue screen). */
static WDFDRIVER g_DriverHandle;
/* Serializes the control-device trigger (reading g_CurrentCtx +
 * enqueueing its work item) against EvtDeviceReleaseHardware /
 * EvtDeviceSurpriseRemoval clearing g_CurrentCtx, so the trigger can
 * never dereference a context whose device is being torn down. */
static KSPIN_LOCK g_CtxLock;
/* Driver-wide control device (\\.\Dll0508Bringup) and the number of live
 * filter devices; the control device is deleted with the last filter
 * device and recreated by the next EvtDeviceAdd. */
static volatile PVOID g_ControlDevice;
static volatile LONG g_FilterDeviceCount;

#if DLL0508_ENABLE_PROBE || DLL0508_ENABLE_TRANSFORM
static VOID
Dll0508Filter_EvtControlDeviceIoControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
    );
#endif

static WDFDRIVER
Dll0508Filter_GetDriverHandle(_In_ PDLL0508_FILTER_CONTEXT Ctx)
{
    if (g_DriverHandle != NULL) {
        return g_DriverHandle;
    }
#if DLL0508_ENABLE_PROBE || DLL0508_ENABLE_TRANSFORM
    return WdfDeviceGetDriver(Ctx->DeviceHandle);
#else
    UNREFERENCED_PARAMETER(Ctx);
    return NULL;
#endif
}

#if DLL0508_ENABLE_PROBE || DLL0508_ENABLE_TRANSFORM
static VOID
Dll0508Filter_SetCurrentCtx(_In_ PDLL0508_FILTER_CONTEXT Ctx)
{
    KIRQL oldIrql;

    KeAcquireSpinLock(&g_CtxLock, &oldIrql);
    (void)InterlockedExchangePointer(&g_CurrentCtx, Ctx);
    KeReleaseSpinLock(&g_CtxLock, oldIrql);
}

static VOID
Dll0508Filter_ClearCurrentCtx(_In_ PDLL0508_FILTER_CONTEXT Ctx)
{
    KIRQL oldIrql;

    KeAcquireSpinLock(&g_CtxLock, &oldIrql);
    (void)InterlockedCompareExchangePointer(&g_CurrentCtx, NULL, Ctx);
    KeReleaseSpinLock(&g_CtxLock, oldIrql);
}
#endif

#ifdef ALLOC_PRAGMA
#pragma alloc_text(INIT, DriverEntry)
#pragma alloc_text(PAGE, Dll0508Filter_EvtDeviceAdd)
#pragma alloc_text(PAGE, Dll0508Filter_EvtIoInternalDeviceControl)
#pragma alloc_text(PAGE, Dll0508Filter_EvtDeviceD0Entry)
#pragma alloc_text(PAGE, Dll0508Filter_EvtDeviceD0Exit)
#pragma alloc_text(PAGE, Dll0508Filter_EvtDevicePrepareHardware)
#pragma alloc_text(PAGE, Dll0508Filter_EvtDeviceReleaseHardware)
#pragma alloc_text(PAGE, Dll0508Filter_EvtDeviceSurpriseRemoval)
#if DLL0508_ENABLE_PROBE || DLL0508_ENABLE_TRANSFORM
/* EvtControlDeviceIoControl is deliberately NOT pageable: it raises to
 * DISPATCH_LEVEL under g_CtxLock (issue: paged code at DISPATCH). */
#pragma alloc_text(PAGE, Dll0508Filter_EvtProbeWorkItem)
#endif
#endif

/* Control-device setup diagnostic (INIT safe): records the last step
 * reached and its NTSTATUS in the service Parameters key, readable
 * after boot. Best-effort; never affects DriverEntry's return. */
#if DLL0508_ENABLE_PROBE || DLL0508_ENABLE_TRANSFORM
static VOID
Dll0508Filter_RecordControlSetup(
    _In_ WDFDRIVER Driver,
    _In_ ULONG Step,
    _In_ NTSTATUS Status
    )
{
    WDFKEY key = NULL;
    UNICODE_STRING name;

    if (Driver == NULL) {
        return;
    }
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(
            Driver, KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        return;
    }
    RtlInitUnicodeString(&name, L"Dll0508ControlStep");
    (void)WdfRegistryAssignULong(key, &name, Step);
    RtlInitUnicodeString(&name, L"Dll0508ControlStatus");
    (void)WdfRegistryAssignULong(key, &name, (ULONG)Status);
    WdfRegistryClose(key);
}
#endif

#if DLL0508_ENABLE_PROBE || DLL0508_ENABLE_TRANSFORM
/* Creates \\.\Dll0508Bringup (see rules below). Safe to call again after the
 * control device was deleted with the last filter device. */
static VOID
Dll0508Filter_CreateControlDevice(_In_ WDFDRIVER Driver)
{
    PWDFDEVICE_INIT controlInit;
    WDFDEVICE controlDevice = NULL;
    WDF_IO_QUEUE_CONFIG controlQueueConfig;
    NTSTATUS controlStatus;
    DECLARE_CONST_UNICODE_STRING(
        sddl, L"D:P(A;;GA;;;SY)(A;;GA;;;BA)");
    DECLARE_CONST_UNICODE_STRING(
        ntDeviceName, L"\\Device\\Dll0508Bringup");
    DECLARE_CONST_UNICODE_STRING(
        symlink, L"\\DosDevices\\Dll0508Bringup");

    controlInit = WdfControlDeviceInitAllocate(Driver, &sddl);
    if (controlInit == NULL) {
        Dll0508Filter_RecordControlSetup(Driver, 1,
                                         STATUS_INSUFFICIENT_RESOURCES);
    } else {
        controlStatus = WdfDeviceInitAssignName(controlInit,
                                                &ntDeviceName);
        Dll0508Filter_RecordControlSetup(Driver, 2, controlStatus);
        if (!NT_SUCCESS(controlStatus)) {
            WdfDeviceInitFree(controlInit);
        } else {
            controlStatus = WdfDeviceCreate(&controlInit,
                                            WDF_NO_OBJECT_ATTRIBUTES,
                                            &controlDevice);
            Dll0508Filter_RecordControlSetup(Driver, 3,
                                             controlStatus);
            if (!NT_SUCCESS(controlStatus)) {
                WdfDeviceInitFree(controlInit);
            } else {
                controlStatus = WdfDeviceCreateSymbolicLink(controlDevice,
                                                            &symlink);
                Dll0508Filter_RecordControlSetup(Driver, 4,
                                                 controlStatus);
                if (NT_SUCCESS(controlStatus)) {
                    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(
                        &controlQueueConfig, WdfIoQueueDispatchSequential);
                    controlQueueConfig.EvtIoDeviceControl =
                        Dll0508Filter_EvtControlDeviceIoControl;
                    controlStatus = WdfIoQueueCreate(
                        controlDevice,
                        &controlQueueConfig,
                        WDF_NO_OBJECT_ATTRIBUTES,
                        WDF_NO_HANDLE);
                    Dll0508Filter_RecordControlSetup(Driver, 5,
                                                     controlStatus);
                }
                if (!NT_SUCCESS(controlStatus)) {
                    /* Partially built (link or queue failed): delete it so
                     * a later EvtDeviceAdd can retry under the same name
                     * instead of colliding with a half-made object. */
                    WdfObjectDelete(controlDevice);
                } else {
                    WdfControlFinishInitializing(controlDevice);
                }
                if (NT_SUCCESS(controlStatus)) {
                    (void)InterlockedExchangePointer(
                        (PVOID volatile *)&g_ControlDevice, controlDevice);
                    Dll0508Filter_RecordControlSetup(Driver, 6,
                                                     STATUS_SUCCESS);
                }
            }
        }
    }
}
#endif

#if DLL0508_ENABLE_CAPTURE
/* Capture-only control device \\.\Dll0508Capture (M1 of PARITY-PLAN.md).
 * Read-only: exposes timestamped raw PS/2 bytes from the ISR ring so a
 * user-mode recorder can log what the pad sends while ApfiltrService runs.
 * This build contains no command-sending code. */
/*
 * One 16-byte record per raw pad byte. Pad[0..3] carry the cumulative count
 * of bytes lost because the reader fell behind the ring (little endian
 * uint32), counted only by the IOCTL; Pad[4..6] are zero. Recordings made
 * before this layout have zeros there, which reads as "0 lost".
 */
typedef struct _DLL0508_CAPTURE_ENTRY {
    ULONGLONG Ticks;    /* KeQueryInterruptTime, 100 ns units */
    UCHAR Byte;
    UCHAR Pad[7];       /* [0..3] lost bytes, LE uint32; [4..6] zero */
} DLL0508_CAPTURE_ENTRY;

C_ASSERT(sizeof(DLL0508_CAPTURE_ENTRY) == 16);

static volatile PVOID g_CaptureDevice;
static volatile LONG g_CaptureFilterCount;
static WDFDEVICE g_CaptureCtxDevice;

static VOID
Dll0508Filter_EvtCaptureIoControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
    )
{
    PDLL0508_FILTER_CONTEXT ctx;
    DLL0508_CAPTURE_ENTRY *out = NULL;
    size_t maxEntries, count = 0, i;
    ULONG write, read, available, gone, lost;
    KIRQL oldIrql;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Queue);
    UNREFERENCED_PARAMETER(InputBufferLength);

    if (IoControlCode != DLL0508_READ_CAPTURE_IOCTL) {
        WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
        return;
    }
    status = WdfRequestRetrieveOutputBuffer(Request, sizeof(DLL0508_CAPTURE_ENTRY),
                                             (PVOID *)&out, NULL);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }
    maxEntries = OutputBufferLength / sizeof(DLL0508_CAPTURE_ENTRY);

    KeAcquireSpinLock(&g_CtxLock, &oldIrql);
    ctx = (PDLL0508_FILTER_CONTEXT)g_CurrentCtx;
    if (ctx == NULL) {
        KeReleaseSpinLock(&g_CtxLock, oldIrql);
        WdfRequestComplete(Request, STATUS_DEVICE_NOT_CONNECTED);
        return;
    }
    write = (ULONG)ctx->RingWrite;
    KeMemoryBarrier();
    read = (ULONG)ctx->CaptureRead;
    /* Consumer fell behind: the oldest bytes were overwritten. Count them
     * here (the ISR does not count) and skip to the oldest kept. */
    lost = capture_ring_overwritten(read, write, DLL0508_RING_SIZE);
    read += lost;
    available = write - read;
    if ((size_t)available > maxEntries) available = (ULONG)maxEntries;
    for (count = 0; count < (size_t)available; count++) {
        ULONG idx = (read + (ULONG)count) & DLL0508_RING_MASK;
        out[count].Ticks = ctx->RingTime[idx];
        out[count].Byte = ctx->Ring[idx];
    }
    /* The ISR keeps running on another CPU. Drop every copied entry that it
     * may have overwritten meanwhile and count it as lost, so the returned
     * bytes and the loss count always describe the same data. */
    KeMemoryBarrier();
    gone = capture_ring_overwritten(read, (ULONG)ctx->RingWrite,
                                    DLL0508_RING_SIZE);
    if (gone > 0) {
        if ((size_t)gone >= count) {
            /* Nothing is left to carry the new loss count. Fail the read, so
             * the caller cannot take it for "no data, no loss". The cursor
             * has not moved, so the next read counts these bytes. */
            KeReleaseSpinLock(&g_CtxLock, oldIrql);
            WdfRequestComplete(Request, STATUS_DATA_OVERRUN);
            return;
        }
        count -= gone;
        RtlMoveMemory(out, out + gone, count * sizeof(*out));
        lost += gone;
        read += gone;
    }
    lost = lost + (ULONG)InterlockedExchangeAdd(&ctx->RingLost, (LONG)lost);
    for (i = 0; i < count; i++) {
        out[i].Pad[0] = (UCHAR)(lost & 0xFFu);
        out[i].Pad[1] = (UCHAR)((lost >> 8) & 0xFFu);
        out[i].Pad[2] = (UCHAR)((lost >> 16) & 0xFFu);
        out[i].Pad[3] = (UCHAR)((lost >> 24) & 0xFFu);
        out[i].Pad[4] = 0;
        out[i].Pad[5] = 0;
        out[i].Pad[6] = 0;
    }
    InterlockedExchange(&ctx->CaptureRead, (LONG)(read + (ULONG)count));
    KeReleaseSpinLock(&g_CtxLock, oldIrql);

    WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS,
                                      count * sizeof(DLL0508_CAPTURE_ENTRY));
}

static VOID
Dll0508Filter_CreateCaptureDevice(_In_ WDFDRIVER Driver)
{
    PWDFDEVICE_INIT init;
    WDFDEVICE device = NULL;
    WDF_IO_QUEUE_CONFIG queueConfig;
    NTSTATUS status;
    DECLARE_CONST_UNICODE_STRING(sddl, L"D:P(A;;GA;;;SY)(A;;GA;;;BA)");
    DECLARE_CONST_UNICODE_STRING(name, L"\\Device\\Dll0508Capture");
    DECLARE_CONST_UNICODE_STRING(symlink, L"\\DosDevices\\Dll0508Capture");

    init = WdfControlDeviceInitAllocate(Driver, &sddl);
    if (init == NULL) return;
    status = WdfDeviceInitAssignName(init, &name);
    if (NT_SUCCESS(status)) {
        status = WdfDeviceCreate(&init, WDF_NO_OBJECT_ATTRIBUTES, &device);
    }
    if (!NT_SUCCESS(status)) {
        if (device == NULL) WdfDeviceInitFree(init);
        return;
    }
    status = WdfDeviceCreateSymbolicLink(device, &symlink);
    if (NT_SUCCESS(status)) {
        WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchSequential);
        queueConfig.EvtIoDeviceControl = Dll0508Filter_EvtCaptureIoControl;
        status = WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    }
    if (!NT_SUCCESS(status)) {
        WdfObjectDelete(device);
        return;
    }
    WdfControlFinishInitializing(device);
    (void)InterlockedExchangePointer((PVOID volatile *)&g_CaptureDevice, device);
}

static VOID
Dll0508Filter_EvtCaptureCleanup(_In_ WDFOBJECT Object)
{
    PDLL0508_FILTER_CONTEXT ctx = FilterGetData((WDFDEVICE)Object);
    KIRQL oldIrql;

    KeAcquireSpinLock(&g_CtxLock, &oldIrql);
    (void)InterlockedCompareExchangePointer((PVOID volatile *)&g_CurrentCtx, NULL, ctx);
    KeReleaseSpinLock(&g_CtxLock, oldIrql);

    if (InterlockedDecrement(&g_CaptureFilterCount) == 0 &&
        KeGetCurrentIrql() == PASSIVE_LEVEL) {
        WDFDEVICE dev = (WDFDEVICE)InterlockedExchangePointer(
            (PVOID volatile *)&g_CaptureDevice, NULL);
        if (dev != NULL) WdfObjectDelete(dev);
    }
}
#endif /* DLL0508_ENABLE_CAPTURE */

NTSTATUS
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath
    )
{
    WDF_DRIVER_CONFIG config;
    NTSTATUS status;

    WDF_DRIVER_CONFIG_INIT(&config, Dll0508Filter_EvtDeviceAdd);
    KeInitializeSpinLock(&g_CtxLock);

    status = WdfDriverCreate(DriverObject,
                             RegistryPath,
                             WDF_NO_OBJECT_ATTRIBUTES,
                             &config,
                             &g_DriverHandle);
    if (!NT_SUCCESS(status)) {
        DLL0508_DBG(("Dll0508Filter: WdfDriverCreate failed 0x%x\n", status));
        return status;
    }

#if DLL0508_ENABLE_CAPTURE
    Dll0508Filter_CreateCaptureDevice(g_DriverHandle);
#endif

#if DLL0508_ENABLE_PROBE || DLL0508_ENABLE_TRANSFORM
    /* Manual bring-up trigger: control device \\.\Dll0508Bringup.
     * A control device is required because a PnP device interface
     * resolves to the TOP of the device stack (mouclass), which rejects
     * unknown IOCTLs before they can reach this filter. Control-device
     * rules (see "Using Control Device Objects"):
     *  - only allowed init methods: AssignName (NOT SetDeviceType);
     *  - WdfDeviceCreateSymbolicLink requires a device name, so call
     *    WdfDeviceInitAssignName first or link creation is rejected;
     *  - default queue + symlink, then WdfControlFinishInitializing
     *    (the framework delivers no I/O before that call).
     * Never fails DriverEntry; if setup fails only the user-mode
     * trigger is lost (still zero boot-time sends). */
    Dll0508Filter_CreateControlDevice(g_DriverHandle);

#endif
    return status;
}

#if DLL0508_ENABLE_PROBE || DLL0508_ENABLE_TRANSFORM
#define DLL0508_PROBE_ARM_VALUE_NAME L"ProbeOnConnect"

/*
 * Reads the one-shot probe arm flag from the driver's service Parameters
 * key. When the value is DWORD 1 it is cleared and flushed to disk BEFORE
 * returning TRUE, so a bugcheck during probing cannot repeat on the next
 * boot. Any failure returns FALSE (fail closed): a probe that cannot be
 * made one-shot is not worth a boot-loop risk.
 *
 * Called from the bring-up work item at PASSIVE_LEVEL, before any device
 * command is sent. Deliberately NOT called from EvtDeviceAdd: AddDevice
 * runs again at install-time re-enumeration, before the hook IOCTL that
 * proves the stack is connected, and consumed the arm there (observed
 * live: ProbeOnConnect read 0 after such a boot, work item never ran).
 */
static BOOLEAN
Dll0508Filter_ReadAndClearProbeArm(
    _In_ WDFDRIVER Driver
    )
{
    WDFKEY key = NULL;
    UNICODE_STRING valueName;
    ULONG value = 0;
    NTSTATUS status;

    status = WdfDriverOpenParametersRegistryKey(
        Driver,
        KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_WRITE,
        WDF_NO_OBJECT_ATTRIBUTES,
        &key);
    if (!NT_SUCCESS(status)) {
        return FALSE;
    }

    RtlInitUnicodeString(&valueName, DLL0508_PROBE_ARM_VALUE_NAME);
    status = WdfRegistryQueryULong(key, &valueName, &value);
    if (NT_SUCCESS(status) && value == 1) {
        status = WdfRegistryAssignULong(key, &valueName, 0);
        if (NT_SUCCESS(status)) {
            /* Persist the cleared flag before any command is sent. */
            status = ZwFlushKey(WdfRegistryWdmGetHandle(key));
        }
        if (NT_SUCCESS(status)) {
            WdfRegistryClose(key);
            return TRUE;
        }
        DLL0508_DBG(("Dll0508Filter: probe arm clear/flush failed 0x%x\n",
                     status));
    }
    WdfRegistryClose(key);
    return FALSE;
}

static BOOLEAN
Dll0508Filter_ReadULongValue(
    _In_ PDLL0508_FILTER_CONTEXT Ctx,
    _In_ PCWSTR ValueName,
    _In_ ULONG DefaultValue,
    _Out_ ULONG *Value
    )
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    ULONG value = DefaultValue;
    NTSTATUS status;

    *Value = DefaultValue;
    if (Ctx->DeviceHandle == NULL) {
        return FALSE;
    }
    status = WdfDriverOpenParametersRegistryKey(
        Dll0508Filter_GetDriverHandle(Ctx),
        KEY_QUERY_VALUE,
        WDF_NO_OBJECT_ATTRIBUTES,
        &key);
    if (!NT_SUCCESS(status)) {
        return FALSE;
    }
    RtlInitUnicodeString(&name, ValueName);
    status = WdfRegistryQueryULong(key, &name, &value);
    WdfRegistryClose(key);
    if (!NT_SUCCESS(status)) {
        return FALSE;
    }
    *Value = value;
    return TRUE;
}

static NTSTATUS
Dll0508Filter_WriteULongValue(
    _In_ PDLL0508_FILTER_CONTEXT Ctx,
    _In_ PCWSTR ValueName,
    _In_ ULONG Value
    )
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    NTSTATUS status;

    if (Ctx->DeviceHandle == NULL) {
        return STATUS_INVALID_HANDLE;
    }
    status = WdfDriverOpenParametersRegistryKey(
        Dll0508Filter_GetDriverHandle(Ctx),
        KEY_SET_VALUE,
        WDF_NO_OBJECT_ATTRIBUTES,
        &key);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    RtlInitUnicodeString(&name, ValueName);
    status = WdfRegistryAssignULong(key, &name, Value);
    if (NT_SUCCESS(status)) {
        /* Best-effort flush with retries: the TransformStatus brake
         * only survives a bugcheck if flushed, but early-boot flushes
         * can fail transiently even when the assign succeeded
         * (observed live 2026-12-16: assign landed, flush failed,
         * bring-up aborted, duplicate run braked on the value).
         * Assign success is what control flow needs this boot;
         * flush failure only weakens crash persistence. */
        ULONG attempt;

        for (attempt = 0; attempt < 3; attempt++) {
            NTSTATUS flushStatus =
                ZwFlushKey(WdfRegistryWdmGetHandle(key));

            if (NT_SUCCESS(flushStatus)) {
                break;
            }
            Dll0508Filter_DelayMs(100);
        }
    }
    WdfRegistryClose(key);
    return status;
}

#if DLL0508_ENABLE_TRANSFORM
static LONG
Dll0508Filter_ClampLong(
    _In_ LONG Value,
    _In_ LONG Min,
    _In_ LONG Max
    )
{
    if (Value < Min) {
        return Min;
    }
    if (Value > Max) {
        return Max;
    }
    return Value;
}

/*
 * Read the live-tunable values from the service Parameters key and apply
 * them to the ISR context. Called once during bring-up (before
 * TransformActive is set) and again from the control-device reload IOCTL
 * so the settings application can tune pointer speed, scrolling, and tap
 * recognition without re-initializing the touchpad.
 */
static VOID
Dll0508Filter_ApplyTuning(
    _In_ PDLL0508_FILTER_CONTEXT Ctx
    )
{
    ULONG scrollStep = (ULONG)DLL0508_DEFAULT_SCROLL_STEP;
    ULONG scrollFlags = 0;
    ULONG pointerSpeed = (ULONG)DLL0508_DEFAULT_POINTER_SPEED;
    ULONG pointerAccel = (ULONG)DLL0508_DEFAULT_POINTER_ACCEL;
    ULONG tapEnabled = (ULONG)DLL0508_DEFAULT_TAP_ENABLED;
    ULONG tapMoveMax = (ULONG)DLL0508_DEFAULT_TAP_MOVE_MAX;
    ULONG tapTimeMs = (ULONG)DLL0508_DEFAULT_TAP_TIME_MS;
    ULONG vendorParity = (ULONG)DLL0508_DEFAULT_VENDOR_PARITY;
    ULONG enableThreePress = (ULONG)DLL0508_DEFAULT_ENABLE_THREE_PRESS;
    ULONG enableThreeFlick = (ULONG)DLL0508_DEFAULT_ENABLE_THREE_FLICK;
    ULONG enablePinch = (ULONG)DLL0508_DEFAULT_ENABLE_PINCH;
    LONG value;

    /* PASSIVE_LEVEL only: this function reads the registry. The ISR never
     * calls it; BuildCoreConfig reads the fields stored below instead. */
    (void)Dll0508Filter_ReadULongValue(
        Ctx, DLL0508_VENDOR_PARITY_VALUE,
        (ULONG)DLL0508_DEFAULT_VENDOR_PARITY, &vendorParity);
    (void)Dll0508Filter_ReadULongValue(
        Ctx, DLL0508_ENABLE_THREE_PRESS_VALUE,
        (ULONG)DLL0508_DEFAULT_ENABLE_THREE_PRESS, &enableThreePress);
    (void)Dll0508Filter_ReadULongValue(
        Ctx, DLL0508_ENABLE_THREE_FLICK_VALUE,
        (ULONG)DLL0508_DEFAULT_ENABLE_THREE_FLICK, &enableThreeFlick);
    (void)Dll0508Filter_ReadULongValue(
        Ctx, DLL0508_ENABLE_PINCH_VALUE,
        (ULONG)DLL0508_DEFAULT_ENABLE_PINCH, &enablePinch);

    (void)Dll0508Filter_ReadULongValue(
        Ctx, DLL0508_SCROLL_STEP_VALUE,
        (ULONG)DLL0508_DEFAULT_SCROLL_STEP, &scrollStep);
    (void)Dll0508Filter_ReadULongValue(
        Ctx, DLL0508_SCROLL_FLAGS_VALUE, 0, &scrollFlags);
    (void)Dll0508Filter_ReadULongValue(
        Ctx, DLL0508_POINTER_SPEED_VALUE,
        (ULONG)DLL0508_DEFAULT_POINTER_SPEED, &pointerSpeed);
    (void)Dll0508Filter_ReadULongValue(
        Ctx, DLL0508_POINTER_ACCEL_VALUE,
        (ULONG)DLL0508_DEFAULT_POINTER_ACCEL, &pointerAccel);
    (void)Dll0508Filter_ReadULongValue(
        Ctx, DLL0508_TAP_ENABLED_VALUE,
        (ULONG)DLL0508_DEFAULT_TAP_ENABLED, &tapEnabled);
    (void)Dll0508Filter_ReadULongValue(
        Ctx, DLL0508_TAP_MOVE_MAX_VALUE,
        (ULONG)DLL0508_DEFAULT_TAP_MOVE_MAX, &tapMoveMax);
    (void)Dll0508Filter_ReadULongValue(
        Ctx, DLL0508_TAP_TIME_MS_VALUE,
        (ULONG)DLL0508_DEFAULT_TAP_TIME_MS, &tapTimeMs);

    value = Dll0508Filter_ClampLong((LONG)scrollStep,
                                    DLL0508_MIN_SCROLL_STEP,
                                    DLL0508_MAX_SCROLL_STEP);
    InterlockedExchange(&Ctx->ScrollStep, value);

    InterlockedExchange(&Ctx->ScrollFlags, (LONG)(scrollFlags & 0x03u));

    value = Dll0508Filter_ClampLong((LONG)pointerSpeed,
                                    DLL0508_MIN_POINTER_SPEED,
                                    DLL0508_MAX_POINTER_SPEED);
    InterlockedExchange(&Ctx->PointerSpeed, value);

    value = Dll0508Filter_ClampLong((LONG)pointerAccel,
                                    DLL0508_MIN_POINTER_ACCEL,
                                    DLL0508_MAX_POINTER_ACCEL);
    InterlockedExchange(&Ctx->PointerAccel, value);

    value = Dll0508Filter_ClampLong((LONG)tapMoveMax,
                                    DLL0508_MIN_TAP_MOVE_MAX,
                                    DLL0508_MAX_TAP_MOVE_MAX);
    InterlockedExchange(&Ctx->TapMoveMax, value);

    value = Dll0508Filter_ClampLong((LONG)tapTimeMs,
                                    DLL0508_MIN_TAP_TIME_MS,
                                    DLL0508_MAX_TAP_TIME_MS);
    InterlockedExchange(&Ctx->TapTimeMs, value);

    InterlockedExchange(&Ctx->TapEnabled, (tapEnabled != 0) ? 1 : 0);

    InterlockedExchange(&Ctx->VendorParity, (vendorParity != 0) ? 1 : 0);
    InterlockedExchange(&Ctx->EnableThreePress, (enableThreePress != 0) ? 1 : 0);
    InterlockedExchange(&Ctx->EnableThreeFlick, (enableThreeFlick != 0) ? 1 : 0);
    InterlockedExchange(&Ctx->EnablePinch, (enablePinch != 0) ? 1 : 0);
}
#endif /* DLL0508_ENABLE_TRANSFORM */

static VOID
Dll0508Filter_CopyWide(
    _Out_ PWCHAR Destination,
    _In_ ULONG DestinationChars,
    _In_ PCWSTR Source
    )
{
    ULONG i = 0;

    if (DestinationChars == 0) {
        return;
    }
    while (Source[i] != L'\0' && i + 1 < DestinationChars) {
        Destination[i] = Source[i];
        i++;
    }
    Destination[i] = L'\0';
}

static VOID
Dll0508Filter_Hex3(
    _In_ const UCHAR Bytes[3],
    _Out_ PWCHAR Text,
    _In_ ULONG TextChars
    )
{
    static const WCHAR hexDigits[] = L"0123456789abcdef";
    ULONG i;

    if (TextChars < 7) {
        if (TextChars > 0) {
            Text[0] = L'\0';
        }
        return;
    }
    for (i = 0; i < 3; i++) {
        Text[i * 2] = hexDigits[(Bytes[i] >> 4) & 0xF];
        Text[i * 2 + 1] = hexDigits[Bytes[i] & 0xF];
    }
    Text[6] = L'\0';
}

static NTSTATUS
Dll0508Filter_ProbeWriteValue(
    _In_ PDLL0508_FILTER_CONTEXT Ctx,
    _In_ PCWSTR ValueName,
    _In_ PCWSTR ValueData
    )
{
    /*
     * Diagnostics live in the driver's own service Parameters key
     * (HKLM\SYSTEM\CurrentControlSet\Services\Dll0508Filter\Parameters).
     * Best-effort: failures only affect diagnostics, never control flow.
     */
    WDFKEY key = NULL;
    UNICODE_STRING name;
    NTSTATUS status;
    ULONG lengthChars = 0;

    status = WdfDriverOpenParametersRegistryKey(
        Dll0508Filter_GetDriverHandle(Ctx),
        KEY_SET_VALUE,
        WDF_NO_OBJECT_ATTRIBUTES,
        &key);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    RtlInitUnicodeString(&name, ValueName);
    while (ValueData[lengthChars] != L'\0') {
        lengthChars++;
    }
    status = ZwSetValueKey(WdfRegistryWdmGetHandle(key),
                           &name,
                           0,
                           REG_SZ,
                           (PVOID)ValueData,
                           (lengthChars + 1) * sizeof(WCHAR));
    WdfRegistryClose(key);
    return status;
}

/*
 * Append-only stage history in the registry (Dll0508Hist00..15 ring +
 * Dll0508HistNext counter). Unlike the single Dll0508ProbeStage value,
 * this preserves the ORDER of events across bring-up runs, device
 * recreations, and even driver reloads within a boot - the single
 * value only ever showed the last writer ("braked"), hiding which
 * run wrote what. PASSIVE_LEVEL only (registry access).
 */
static VOID
Dll0508Filter_HistAppend(
    _In_ PDLL0508_FILTER_CONTEXT Ctx,
    _In_ PCWSTR Stage
    )
{
    static const WCHAR prefix[] = L"Dll0508Hist";
    WCHAR name[16];
    WCHAR text[64];
    ULONG next = 0;
    ULONG slot;
    ULONG i;
    ULONG len = 0;
    ULONGLONG seconds = KeQueryUnbiasedInterruptTime() / 10000000ULL;
    WCHAR digits[24];
    ULONG digitCount = 0;

    (void)Dll0508Filter_ReadULongValue(Ctx, L"Dll0508HistNext", 0, &next);
    slot = next % 16;
    for (i = 0; i < 11; i++) {
        name[i] = prefix[i];
    }
    name[11] = (WCHAR)(L'0' + (slot / 10));
    name[12] = (WCHAR)(L'0' + (slot % 10));
    name[13] = L'\0';
    /* "stage@seconds-since-boot" - timing distinguishes a timed PnP
     * device recreation from one triggered by our own sends. */
    while (Stage[len] != L'\0' && len < ARRAYSIZE(text) - 12) {
        text[len] = Stage[len];
        len++;
    }
    text[len++] = L'@';
    if (seconds == 0) {
        digits[digitCount++] = L'0';
    }
    while (seconds > 0) {
        digits[digitCount++] = (WCHAR)(L'0' + (seconds % 10));
        seconds /= 10;
    }
    while (digitCount > 0) {
        text[len++] = digits[--digitCount];
    }
    text[len] = L'\0';
    (void)Dll0508Filter_ProbeWriteValue(Ctx, name, text);
    (void)Dll0508Filter_WriteULongValue(Ctx, L"Dll0508HistNext", next + 1);
}

static VOID
Dll0508Filter_ProbeStage(
    _In_ PDLL0508_FILTER_CONTEXT Ctx,
    _In_ PCWSTR Stage,
    _In_ NTSTATUS Status
    )
{
    WCHAR statusText[16];
    static const WCHAR hexDigits[] = L"0123456789abcdef";
    ULONG value = (ULONG)Status;
    ULONG i;

    for (i = 0; i < 8; i++) {
        statusText[i] = hexDigits[(value >> ((7 - i) * 4)) & 0xF];
    }
    statusText[8] = L'\0';
    (void)Dll0508Filter_ProbeWriteValue(Ctx, L"Dll0508ProbeStage", Stage);
    (void)Dll0508Filter_ProbeWriteValue(Ctx, L"Dll0508ProbeStatus", statusText);
    Dll0508Filter_HistAppend(Ctx, Stage);
}

static VOID
Dll0508Filter_DelayMs(_In_ LONG Milliseconds)
{
    LARGE_INTEGER delay;

    delay.QuadPart = -((LONGLONG)Milliseconds * 10000LL);
    (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
}
#endif /* DLL0508_ENABLE_PROBE || DLL0508_ENABLE_TRANSFORM */

#if DLL0508_ENABLE_PROBE || DLL0508_ENABLE_TRANSFORM
/* Device-object cleanup: guarantees the global incarnation pointer never
 * dangles, even when PrepareHardware/ReleaseHardware never ran (e.g. the
 * lower stack failed to start). May run at DISPATCH_LEVEL. */
static VOID
Dll0508Filter_EvtDeviceCleanup(_In_ WDFOBJECT Object)
{
    Dll0508Filter_ClearCurrentCtx(FilterGetData((WDFDEVICE)Object));

    /* Last filter device gone: delete the driver-wide control device so
     * \\.\Dll0508Bringup disappears and the driver can unload on
     * uninstall/update. WdfObjectDelete on a control device needs
     * PASSIVE_LEVEL; if the framework ever calls this at DISPATCH we
     * simply skip (the unload then waits for the next reboot, as before). */
    if (InterlockedDecrement(&g_FilterDeviceCount) == 0 &&
        KeGetCurrentIrql() == PASSIVE_LEVEL) {
        WDFDEVICE control = (WDFDEVICE)InterlockedExchangePointer(
            (PVOID volatile *)&g_ControlDevice, NULL);

        if (control != NULL) {
            WdfObjectDelete(control);
        }
    }
}
#endif

NTSTATUS
Dll0508Filter_EvtDeviceAdd(
    _In_ WDFDRIVER Driver,
    _Inout_ PWDFDEVICE_INIT DeviceInit
    )
{
    WDF_OBJECT_ATTRIBUTES deviceAttributes;
    WDF_IO_QUEUE_CONFIG queueConfig;
    WDF_PNPPOWER_EVENT_CALLBACKS pnpPowerCallbacks;
    NTSTATUS status;
    WDFDEVICE device;

    UNREFERENCED_PARAMETER(Driver);
    PAGED_CODE();

    /* Every DeviceInit API is called before WdfDeviceCreate. The
     * framework consumes (NULLs) DeviceInit on success; touching it
     * afterwards violates the KMDF DeviceInitAPI rule and bugchecks
     * 0x10D (WDF_Violation). See docs/DISCOVERY-WDF-VIOLATION.md.
     * Note: the probe arm is NOT read here (see work-item comment). */
    WdfFdoInitSetFilter(DeviceInit);
    WdfDeviceInitSetDeviceType(DeviceInit, FILE_DEVICE_MOUSE);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpPowerCallbacks);
    pnpPowerCallbacks.Size = sizeof(pnpPowerCallbacks);
    pnpPowerCallbacks.EvtDeviceD0Entry = Dll0508Filter_EvtDeviceD0Entry;
    pnpPowerCallbacks.EvtDeviceD0Exit = Dll0508Filter_EvtDeviceD0Exit;
    pnpPowerCallbacks.EvtDevicePrepareHardware =
        Dll0508Filter_EvtDevicePrepareHardware;
    pnpPowerCallbacks.EvtDeviceReleaseHardware =
        Dll0508Filter_EvtDeviceReleaseHardware;
    pnpPowerCallbacks.EvtDeviceSurpriseRemoval =
        Dll0508Filter_EvtDeviceSurpriseRemoval;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpPowerCallbacks);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&deviceAttributes,
                                            DLL0508_FILTER_CONTEXT);
#if DLL0508_ENABLE_PROBE || DLL0508_ENABLE_TRANSFORM
    deviceAttributes.EvtCleanupCallback = Dll0508Filter_EvtDeviceCleanup;
#elif DLL0508_ENABLE_CAPTURE
    deviceAttributes.EvtCleanupCallback = Dll0508Filter_EvtCaptureCleanup;
#endif

    status = WdfDeviceCreate(&DeviceInit, &deviceAttributes, &device);
    if (!NT_SUCCESS(status)) {
        DLL0508_DBG(("Dll0508Filter: WdfDeviceCreate failed 0x%x\n", status));
        return status;
    }

#if DLL0508_ENABLE_CAPTURE
    {
        KIRQL oldIrql;
        InterlockedIncrement(&g_CaptureFilterCount);
        KeAcquireSpinLock(&g_CtxLock, &oldIrql);
        (void)InterlockedExchangePointer(&g_CurrentCtx, FilterGetData(device));
        KeReleaseSpinLock(&g_CtxLock, oldIrql);
    }
#endif

#if DLL0508_ENABLE_PROBE || DLL0508_ENABLE_TRANSFORM
    /* Counted from here on: the cleanup callback (which decrements) now
     * exists for this device even if a later step fails. */
    InterlockedIncrement(&g_FilterDeviceCount);
    if (g_ControlDevice == NULL) {
        Dll0508Filter_CreateControlDevice(Driver);
    }
#endif

    /* Parallel dispatch is required for PS/2 port filters: i8042prt
     * sends the hook/connect requests synchronously to the top of the
     * stack and waits; a sequential queue can deadlock here. */
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig,
                                           WdfIoQueueDispatchParallel);
    queueConfig.EvtIoInternalDeviceControl =
        Dll0508Filter_EvtIoInternalDeviceControl;

    status = WdfIoQueueCreate(device,
                              &queueConfig,
                              WDF_NO_OBJECT_ATTRIBUTES,
                              WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) {
        DLL0508_DBG(("Dll0508Filter: WdfIoQueueCreate failed 0x%x\n", status));
        return status;
    }

    /* User-mode manual trigger lives on the driver-wide control device
     * \\.\Dll0508Bringup created in DriverEntry (a PnP device interface
     * would resolve to the top of the stack, mouclass, which rejects
     * unknown IOCTLs before they reach this filter). */

#if DLL0508_ENABLE_PROBE || DLL0508_ENABLE_TRANSFORM
    {
        PDLL0508_FILTER_CONTEXT ctx = FilterGetData(device);
        WDF_WORKITEM_CONFIG workConfig;
        WDF_OBJECT_ATTRIBUTES workAttributes;

        ctx->DeviceHandle = device;
        Dll0508Filter_SetCurrentCtx(ctx);
        {
            ULONGLONG tick = KeQueryUnbiasedInterruptTime();

            InterlockedExchange64(&g_LastAddTick, (LONGLONG)tick);
        }
#if DLL0508_ENABLE_TRANSFORM
        InterlockedExchange(&ctx->ScrollStep, DLL0508_DEFAULT_SCROLL_STEP);
        InterlockedExchange(&ctx->ScrollFlags, 0);
        InterlockedExchange(&ctx->PointerSpeed,
                            DLL0508_DEFAULT_POINTER_SPEED);
        InterlockedExchange(&ctx->PointerAccel,
                            DLL0508_DEFAULT_POINTER_ACCEL);
        InterlockedExchange(&ctx->TapEnabled,
                            DLL0508_DEFAULT_TAP_ENABLED);
        InterlockedExchange(&ctx->TapMoveMax,
                            DLL0508_DEFAULT_TAP_MOVE_MAX);
        InterlockedExchange(&ctx->TapTimeMs,
                            DLL0508_DEFAULT_TAP_TIME_MS);
        InterlockedExchange(&ctx->VendorParity,
                            DLL0508_DEFAULT_VENDOR_PARITY);
        InterlockedExchange(&ctx->EnableThreePress,
                            DLL0508_DEFAULT_ENABLE_THREE_PRESS);
        InterlockedExchange(&ctx->EnableThreeFlick,
                            DLL0508_DEFAULT_ENABLE_THREE_FLICK);
        InterlockedExchange(&ctx->EnablePinch,
                            DLL0508_DEFAULT_ENABLE_PINCH);
#endif
#if DLL0508_ENABLE_PROBE
        /* Bring-up work item exists; the arm itself is read (and
         * cleared) inside the work item, not here. */
        ctx->ProbeArmed = TRUE;
#endif
        KeInitializeEvent(&ctx->CmdEvent, SynchronizationEvent, FALSE);
        KeInitializeDpc(&ctx->CmdDpc,
                        Dll0508Filter_CmdDpcRoutine,
                        ctx);

        WDF_WORKITEM_CONFIG_INIT(&workConfig,
                                 Dll0508Filter_EvtProbeWorkItem);
        /* Bring-up blocks for seconds (sends + reply waits); do not
         * hold the device serialization lock while doing so. */
        workConfig.AutomaticSerialization = FALSE;
        WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(
            &workAttributes, DLL0508_PROBE_WORK_CONTEXT);
        workAttributes.ParentObject = device;
        status = WdfWorkItemCreate(&workConfig,
                                   &workAttributes,
                                   &ctx->ProbeWorkItem);
        if (NT_SUCCESS(status)) {
            ProbeGetData(ctx->ProbeWorkItem)->Ctx = ctx;
            Dll0508Filter_ProbeStage(ctx, L"adddevice", STATUS_SUCCESS);
        } else {
            /* Bring-up is optional diagnostics/experiment; never fail
             * AddDevice. */
            DLL0508_DBG(("Dll0508Filter: workitem failed 0x%x\n", status));
            status = STATUS_SUCCESS;
            ctx->ProbeWorkItem = NULL;
#if DLL0508_ENABLE_PROBE
            ctx->ProbeArmed = FALSE;
#endif
        }
    }
#endif
    return status;
}

static VOID
Dll0508Filter_PassThrough(
    _In_ WDFREQUEST Request,
    _In_ WDFDEVICE Device
    )
{
    WDF_REQUEST_SEND_OPTIONS options;
    BOOLEAN sent;

    WDF_REQUEST_SEND_OPTIONS_INIT(&options,
                                  WDF_REQUEST_SEND_OPTION_SEND_AND_FORGET);
    sent = WdfRequestSend(Request, WdfDeviceGetIoTarget(Device), &options);
    if (!sent) {
        NTSTATUS status = WdfRequestGetStatus(Request);
        DLL0508_DBG(("Dll0508Filter: forward failed 0x%x\n", status));
        WdfRequestComplete(Request, status);
    }
}

VOID
Dll0508Filter_EvtIoInternalDeviceControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
    )
{
    PDLL0508_FILTER_CONTEXT ctx;
    WDFDEVICE device;
    NTSTATUS status = STATUS_SUCCESS;

    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);
    PAGED_CODE();

    device = WdfIoQueueGetDevice(Queue);
    ctx = FilterGetData(device);

    switch (IoControlCode) {
    case IOCTL_INTERNAL_MOUSE_CONNECT: {
        PCONNECT_DATA connectData;
        size_t length;

        /* Only one class connection is supported. */
        if (ctx->UpperConnectData.ClassService != NULL) {
            status = STATUS_SHARING_VIOLATION;
            break;
        }
        status = WdfRequestRetrieveInputBuffer(Request,
                                               sizeof(CONNECT_DATA),
                                               (PVOID *)&connectData,
                                               &length);
        if (!NT_SUCCESS(status)) {
            break;
        }
        ctx->UpperConnectData = *connectData;
        /* Redirect mouclass reports through our service callback.
         * The modified CONNECT_DATA is forwarded down with the IRP.
         * CONNECT_DATA.ClassService is PVOID in kbdmou.h; the cast is
         * the documented Moufiltr pattern (warnings 4055/4152). */
#pragma warning(push)
#pragma warning(disable:4055 4152)
        connectData->ClassDeviceObject = WdfDeviceWdmGetDeviceObject(device);
        connectData->ClassService = (PVOID)Dll0508Filter_ServiceCallback;
#pragma warning(pop)
        break;
    }
    case IOCTL_INTERNAL_MOUSE_DISCONNECT:
        /* Mouclass owns disconnect; fail the request rather than
         * forwarding it (same lifecycle choice as Microsoft's
         * Moufiltr sample). */
        status = STATUS_NOT_IMPLEMENTED;
        break;
    case IOCTL_INTERNAL_I8042_HOOK_MOUSE: {
        PINTERNAL_I8042_HOOK_MOUSE hookMouse;
        size_t length;

        status = WdfRequestRetrieveInputBuffer(
            Request,
            sizeof(INTERNAL_I8042_HOOK_MOUSE),
            (PVOID *)&hookMouse,
            &length);
        if (!NT_SUCCESS(status)) {
            break;
        }
        ctx->UpperHookContext = hookMouse->Context;
        ctx->UpperIsrHook = hookMouse->IsrRoutine;
        ctx->IsrWritePort = hookMouse->IsrWritePort;
        ctx->CallContext = hookMouse->CallContext;
        ctx->QueueMousePacket = hookMouse->QueueMousePacket;
        hookMouse->Context = ctx;
        hookMouse->IsrRoutine = Dll0508Filter_IsrHook;
#if DLL0508_ENABLE_PROBE || DLL0508_ENABLE_TRANSFORM
        ctx->HookSeen = TRUE;
        /* Manual-trigger design: do NOT enqueue bring-up at boot.
         * PnP recreates this device object (and reloads the driver)
         * seconds after boot; sends from a work item on the dying
         * incarnation wedged and crashed shutdown/boot repeatedly
         * (observed live 2026-12-16). Bring-up runs only when the
         * user fires the control-device IOCTL well after boot. */
#endif
        break;
    }
    default:
        break;
    }

    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }
    Dll0508Filter_PassThrough(Request, device);
}

#if DLL0508_ENABLE_PROBE || DLL0508_ENABLE_TRANSFORM
/*
 * User-mode manual trigger on the driver's control device
 * (\\.\Dll0508Bringup, created in DriverEntry). Enqueues the bring-up
 * work item; the work item itself enforces the one-shot arm + brake
 * gates, so firing this without an arm is a harmless no-op. This is
 * the ONLY enqueue site for bring-up (boot callbacks never enqueue):
 * PnP recreates the device object and reloads the driver seconds
 * after boot, and sends racing that churn wedged/crashed the machine
 * repeatedly (observed live 2026-12-16, incl. two system restores).
 *
 * g_CtxLock makes the lookup + enqueue atomic with respect to
 * EvtDeviceReleaseHardware / SurpriseRemoval clearing g_CurrentCtx, so
 * the device context can never be freed underneath us. The work item
 * itself is parented to the PnP device; if the device is torn down
 * after enqueue, KMDF drains the work item before freeing the context
 * and the worker's IsSuperseded/StopInit checks make it return
 * silently. WdfWorkItemEnqueue is legal at DISPATCH_LEVEL.
 */
static VOID
Dll0508Filter_EvtControlDeviceIoControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
    )
{
    KIRQL oldIrql;
    PDLL0508_FILTER_CONTEXT ctx;
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;

    UNREFERENCED_PARAMETER(Queue);
    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);

    if (IoControlCode == DLL0508_TRIGGER_BRINGUP_IOCTL) {
        KeAcquireSpinLock(&g_CtxLock, &oldIrql);
        ctx = (PDLL0508_FILTER_CONTEXT)g_CurrentCtx;
        if (ctx != NULL && ctx->ProbeWorkItem != NULL) {
            WdfWorkItemEnqueue(ctx->ProbeWorkItem);
            status = STATUS_SUCCESS;
        }
        KeReleaseSpinLock(&g_CtxLock, oldIrql);
    } else if (IoControlCode == DLL0508_RELOAD_SETTINGS_IOCTL) {
#if DLL0508_ENABLE_TRANSFORM
        /* Take a reference on the PnP device under the same lock that
         * protects g_CurrentCtx, then drop the lock before doing
         * PASSIVE-level registry I/O so the context cannot be freed
         * underneath the update. */
        ctx = NULL;
        KeAcquireSpinLock(&g_CtxLock, &oldIrql);
        if (g_CurrentCtx != NULL) {
            ctx = (PDLL0508_FILTER_CONTEXT)g_CurrentCtx;
            if (ctx->DeviceHandle != NULL) {
                WdfObjectReference(ctx->DeviceHandle);
            } else {
                ctx = NULL;
            }
        }
        KeReleaseSpinLock(&g_CtxLock, oldIrql);
        if (ctx != NULL) {
            Dll0508Filter_ApplyTuning(ctx);
            WdfObjectDereference(ctx->DeviceHandle);
            status = STATUS_SUCCESS;
        } else {
            status = STATUS_DEVICE_NOT_CONNECTED;
        }
#else
        status = STATUS_NOT_SUPPORTED;
#endif
    }
    WdfRequestComplete(Request, status);
}
#endif

NTSTATUS
Dll0508Filter_EvtDeviceD0Entry(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE PreviousState
    )
{
    UNREFERENCED_PARAMETER(PreviousState);
    PAGED_CODE();

#if DLL0508_ENABLE_TRANSFORM
    {
        PDLL0508_FILTER_CONTEXT ctx = FilterGetData(Device);

        /* No registry writes or work-item enqueues from PnP callbacks:
         * keep this minimal (manual trigger design). StopInit clear
         * only re-arms the superseded/stop checks for a later manual
         * trigger after resume. */
        InterlockedExchange(&ctx->StopInit, 0);
        InterlockedExchange(&ctx->InitStarted, 0);
        /* After a power cycle i8042prt resets the pad to stock mode, so
         * a stale TransformActive (set by a bring-up that raced D0Exit)
         * would swallow the reset bytes. Always start inactive. */
        InterlockedExchange(&ctx->TransformActive, 0);
        ctx->PacketLen = 0;
        ctx->MultiPending = FALSE;
    }
#else
    UNREFERENCED_PARAMETER(Device);
#endif
    return STATUS_SUCCESS;
}

NTSTATUS
Dll0508Filter_EvtDeviceD0Exit(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE TargetState
    )
{
    UNREFERENCED_PARAMETER(TargetState);
    PAGED_CODE();

#if DLL0508_ENABLE_TRANSFORM
    {
        PDLL0508_FILTER_CONTEXT ctx = FilterGetData(Device);
        ULONG transformStatus = 0;

        InterlockedExchange(&ctx->StopInit, 1);
        InterlockedExchange(&ctx->TransformActive, 0);
        ctx->PacketLen = 0;
        ctx->MultiPending = FALSE;
        ctx->PositionValid = FALSE;
        ctx->ScrollActive = FALSE;
        ctx->MoveAccumX = 0;
        ctx->MoveAccumY = 0;
        ctx->TouchActive = FALSE;
        ctx->TouchTapBlocked = FALSE;
        ctx->TapLockoutTicks = 0;
        ctx->ScrollAccumX = 0;
        ctx->ScrollAccumY = 0;
        alps_core_reset_transient(&ctx->Core);
        /* Clean exit: allow the next boot to re-initialize. A bugcheck
         * skips this callback, leaving 1/2 behind as the brake. */
        if (Dll0508Filter_ReadULongValue(ctx,
                                         DLL0508_TRANSFORM_STATUS_VALUE,
                                         DLL0508_STATUS_IDLE,
                                         &transformStatus) &&
            transformStatus == DLL0508_STATUS_ACTIVE) {
            (void)Dll0508Filter_WriteULongValue(
                ctx, DLL0508_TRANSFORM_STATUS_VALUE, DLL0508_STATUS_IDLE);
        }
    }
#else
    UNREFERENCED_PARAMETER(Device);
#endif
    return STATUS_SUCCESS;
}

/* No-op prepare: registering it enables EvtDeviceReleaseHardware
 * delivery (KMDF only calls Release for resources acquired here). */
NTSTATUS
Dll0508Filter_EvtDevicePrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
    )
{
    UNREFERENCED_PARAMETER(ResourcesRaw);
    UNREFERENCED_PARAMETER(ResourcesTranslated);
    PAGED_CODE();
#if DLL0508_ENABLE_PROBE || DLL0508_ENABLE_TRANSFORM
    /* Re-publish the current incarnation after a stop/start rebalance
     * (ReleaseHardware clears it). */
    Dll0508Filter_SetCurrentCtx(FilterGetData(Device));
#else
    UNREFERENCED_PARAMETER(Device);
#endif
    return STATUS_SUCCESS;
}

/*
 * Incarnation-death signals available in KMDF 1.31 (there is no
 * EvtDeviceRemove field in WDF_PNPPOWER_EVENT_CALLBACKS): hardware
 * release on stop/remove, and surprise removal. Both clear the
 * current-incarnation pointer so a work item on this context aborts
 * via the superseded check instead of sending on a dying target.
 */
NTSTATUS
Dll0508Filter_EvtDeviceReleaseHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesTranslated
    )
{
    UNREFERENCED_PARAMETER(ResourcesTranslated);
    PAGED_CODE();

#if DLL0508_ENABLE_PROBE || DLL0508_ENABLE_TRANSFORM
    {
        PDLL0508_FILTER_CONTEXT ctx = FilterGetData(Device);

#if DLL0508_ENABLE_TRANSFORM
        InterlockedExchange(&ctx->StopInit, 1);
#endif
        Dll0508Filter_ClearCurrentCtx(ctx);
    }
#else
    UNREFERENCED_PARAMETER(Device);
#endif
    return STATUS_SUCCESS;
}

VOID
Dll0508Filter_EvtDeviceSurpriseRemoval(
    _In_ WDFDEVICE Device
    )
{
    PAGED_CODE();

#if DLL0508_ENABLE_PROBE || DLL0508_ENABLE_TRANSFORM
    {
        PDLL0508_FILTER_CONTEXT ctx = FilterGetData(Device);

        Dll0508Filter_ClearCurrentCtx(ctx);
    }
#else
    UNREFERENCED_PARAMETER(Device);
#endif
}

#if DLL0508_ENABLE_TRANSFORM
static VOID
Dll0508Filter_QueueInput(
    _In_ PDLL0508_FILTER_CONTEXT Ctx,
    _In_ PMOUSE_INPUT_DATA CurrentInput,
    _In_ USHORT Flags,
    _In_ USHORT ButtonFlags,
    _In_ USHORT ButtonData,
    _In_ LONG LastX,
    _In_ LONG LastY
    )
{
    CurrentInput->Flags = Flags;
    CurrentInput->ButtonFlags = ButtonFlags;
    CurrentInput->ButtonData = ButtonData;
    CurrentInput->RawButtons = 0;
    CurrentInput->ExtraInformation = 0;
    CurrentInput->LastX = LastX;
    CurrentInput->LastY = LastY;
    Ctx->QueueMousePacket(Ctx->CallContext);
}

/*
 * Portable core adapter (M2 of docs/PARITY-PLAN.md).
 * All pointer/tap/scroll decisions live in driver/shared/alps_core.c;
 * this front-end only supplies configuration, timestamps and an event sink
 * that queues MOUSE_INPUT_DATA through the saved mouclass callback.
 */
typedef struct _DLL0508_CORE_ADAPTER {
    PDLL0508_FILTER_CONTEXT Ctx;
    PMOUSE_INPUT_DATA CurrentInput;
} DLL0508_CORE_ADAPTER, *PDLL0508_CORE_ADAPTER;

static VOID
Dll0508Filter_CoreEmit(
    _In_ PVOID User,
    _In_ const alps_core_event_t *Ev
    )
{
    PDLL0508_CORE_ADAPTER a = (PDLL0508_CORE_ADAPTER)User;
    USHORT wheelData = (USHORT)(Ev->data * DLL0508_WHEEL_DELTA);

    if (Ev->kind == ALPS_CORE_EVT_ZOOM) {
        /* Pinch zoom is dropped. Zoom is Ctrl+wheel, and a mouse driver
         * cannot send Ctrl; a plain MOUSE_WHEEL would scroll instead of
         * zoom. No companion app exists to add the modifier, so emit nothing. */
        return;
    }

    Dll0508Filter_QueueInput(a->Ctx, a->CurrentInput,
                             MOUSE_MOVE_RELATIVE,
                             (USHORT)Ev->button_flags,
                             wheelData, Ev->dx, Ev->dy);
}

#if DLL0508_ENABLE_VENDOR_PARITY
/* Vendor decoding is used only when this pad's probed E7/EC signature
 * matches E7 73 02 64 + EC 88 07 9d (docs/REA-VENDOR-RE.md 6.0).
 * Other pads keep Linux-compatible v3 decoding. */
static UINT32
Dll0508Filter_DecodeFlags(
    _In_ PDLL0508_FILTER_CONTEXT Ctx
    )
{
    if (Ctx->ProbeE7Ok && Ctx->ProbeECOk &&
        Ctx->ProbeE7[0] == 0x73 && Ctx->ProbeE7[1] == 0x02 && Ctx->ProbeE7[2] == 0x64 &&
        Ctx->ProbeEC[0] == 0x88 && Ctx->ProbeEC[1] == 0x07 && Ctx->ProbeEC[2] >= 0x90) {
        return ALPS_DECODE_VENDOR_V3;
    }
    return 0;
}
#endif

/*
 * Runs at DIRQL from the ISR (via ReportPosition). It must not call the
 * registry or any PASSIVE_LEVEL function: every value comes from context
 * fields that Dll0508Filter_ApplyTuning stored at PASSIVE_LEVEL.
 */
static VOID
Dll0508Filter_BuildCoreConfig(
    _In_ PDLL0508_FILTER_CONTEXT Ctx,
    _Out_ alps_core_config_t *cfg
    )
{
    alps_core_config_init(cfg);
    cfg->pointer_speed = (Ctx->PointerSpeed > 0)
        ? (UINT32)Ctx->PointerSpeed : (UINT32)DLL0508_DEFAULT_POINTER_SPEED;
    cfg->pointer_accel = (Ctx->PointerAccel > 0)
        ? (UINT32)Ctx->PointerAccel : 0u;
    cfg->pointer_accel_range = (UINT32)DLL0508_POINTER_ACCEL_RANGE;
    cfg->scroll_step = (Ctx->ScrollStep > 0)
        ? (UINT32)Ctx->ScrollStep : (UINT32)DLL0508_DEFAULT_SCROLL_STEP;
    cfg->scroll_flags = (UINT32)Ctx->ScrollFlags;
    cfg->tap_enabled = (Ctx->TapEnabled != 0) ? 1u : 0u;
    cfg->tap_move_max = (Ctx->TapMoveMax > 0)
        ? (UINT32)Ctx->TapMoveMax : (UINT32)DLL0508_DEFAULT_TAP_MOVE_MAX;
    cfg->tap_time_ms = (Ctx->TapTimeMs > 0)
        ? (UINT32)Ctx->TapTimeMs : (UINT32)DLL0508_DEFAULT_TAP_TIME_MS;
    cfg->tap_lockout_ms = (UINT32)(DLL0508_TAP_LOCKOUT_TICKS / 10000ULL);

#if DLL0508_ENABLE_VENDOR_PARITY
    /* Vendor-aligned tuning runs only when VendorParity=1 (default 0) and
     * the pad's probed signature matches. The gesture switches stay off
     * unless their own value is set to 1. */
    if (Ctx->VendorParity != 0 && Dll0508Filter_DecodeFlags(Ctx) != 0) {
        UINT32 scrollStep;
        UINT32 tapMoveMax;

        alps_core_config_vendor_defaults(cfg);

        /* Keep the user's sliders in force (Touchpad Settings). */
        cfg->pointer_speed = (Ctx->PointerSpeed > 0)
            ? (UINT32)Ctx->PointerSpeed : cfg->pointer_speed;
        cfg->pointer_accel = (Ctx->PointerAccel > 0)
            ? (UINT32)Ctx->PointerAccel : 0u;
        scrollStep = (Ctx->ScrollStep > 0)
            ? (UINT32)Ctx->ScrollStep : (UINT32)DLL0508_DEFAULT_SCROLL_STEP;
        cfg->scroll_step = scrollStep;
        cfg->scroll_flags = (UINT32)Ctx->ScrollFlags;
        cfg->tap_enabled = (Ctx->TapEnabled != 0) ? 1u : 0u;
        /* Vendor cell sizes scale with the ScrollStep slider: the default
         * slider (80) gives the vendor 75 and 100 counts. */
        cfg->scroll_cell_v = (DLL0508_VENDOR_CELL_V * scrollStep) /
                             (UINT32)DLL0508_DEFAULT_SCROLL_STEP;
        if (cfg->scroll_cell_v < 1u) cfg->scroll_cell_v = 1u;
        cfg->scroll_cell_h = (DLL0508_VENDOR_CELL_H * scrollStep) /
                             (UINT32)DLL0508_DEFAULT_SCROLL_STEP;
        if (cfg->scroll_cell_h < 1u) cfg->scroll_cell_h = 1u;
        /* Vendor tap travel scales with the TapMoveMax slider (default 30). */
        tapMoveMax = (Ctx->TapMoveMax > 0)
            ? (UINT32)Ctx->TapMoveMax : (UINT32)DLL0508_DEFAULT_TAP_MOVE_MAX;
        cfg->tap_move_max = (DLL0508_VENDOR_TAP_MOVE_MAX * tapMoveMax) /
                            (UINT32)DLL0508_DEFAULT_TAP_MOVE_MAX;
        if (cfg->tap_move_max < 1u) cfg->tap_move_max = 1u;
        cfg->tap_time_ms = (Ctx->TapTimeMs > 0)
            ? (UINT32)Ctx->TapTimeMs : cfg->tap_time_ms;

        /* Gesture switches, each its own off switch (default 0). */
        cfg->enable_three_press = (Ctx->EnableThreePress != 0) ? 1u : 0u;
        cfg->enable_three_flick = (Ctx->EnableThreeFlick != 0) ? 1u : 0u;
        cfg->enable_pinch = (Ctx->EnablePinch != 0) ? 1u : 0u;
    }
#endif
}

static VOID
Dll0508Filter_ReportPosition(
    _In_ PDLL0508_FILTER_CONTEXT Ctx,
    _In_ PMOUSE_INPUT_DATA CurrentInput,
    _In_ const alps_packet_t *Pos,
    _In_ LONG Fingers,
    _In_opt_ const alps_packet_t *Bitmap
    )
{
    alps_core_config_t cfg;
    DLL0508_CORE_ADAPTER adapter;

    Dll0508Filter_BuildCoreConfig(Ctx, &cfg);
    adapter.Ctx = Ctx;
    adapter.CurrentInput = CurrentInput;
    if (Bitmap != NULL) {
        alps_core_process_pair(&Ctx->Core, &cfg, Pos, (UINT32)Fingers,
                               Bitmap, KeQueryInterruptTime(),
                               Dll0508Filter_CoreEmit, &adapter);
    } else {
        alps_core_process_packet(&Ctx->Core, &cfg, Pos, (UINT32)Fingers,
                                 KeQueryInterruptTime(),
                                 Dll0508Filter_CoreEmit, &adapter);
    }
}

#endif /* DLL0508_ENABLE_TRANSFORM */

BOOLEAN
Dll0508Filter_IsrHook(
    _In_ PVOID Context,
    _In_ PMOUSE_INPUT_DATA CurrentInput,
    _In_ POUTPUT_PACKET CurrentOutput,
    _In_ UCHAR StatusByte,
    _In_ PUCHAR DataByte,
    _Inout_ PBOOLEAN ContinueProcessing,
    _In_ PMOUSE_STATE MouseState,
    _In_ PMOUSE_RESET_SUBSTATE ResetSubState
    )
{
    PDLL0508_FILTER_CONTEXT ctx = (PDLL0508_FILTER_CONTEXT)Context;
    BOOLEAN result = TRUE;

    UNREFERENCED_PARAMETER(CurrentOutput);
    UNREFERENCED_PARAMETER(StatusByte);
    UNREFERENCED_PARAMETER(ResetSubState);
#if !DLL0508_ENABLE_TRANSFORM
    UNREFERENCED_PARAMETER(MouseState);
#endif

    /* Observe: stash the byte. Runs at the mouse ISR's IRQL, so only
     * interlocked scalar ops and preallocated memory are used here. */
    if (DataByte != NULL) {
        /* Only this ISR moves RingWrite. Store the entry first, then publish
         * it, so a reader never sees a slot that is not filled yet. */
        LONG index = ctx->RingWrite;
        ctx->Ring[index & (LONG)DLL0508_RING_MASK] = *DataByte;
#if DLL0508_ENABLE_CAPTURE
        /* Lost bytes are counted only by the capture IOCTL, once. */
        ctx->RingTime[index & (LONG)DLL0508_RING_MASK] = KeQueryInterruptTime();
#endif
        InterlockedIncrement(&ctx->RingWrite);
        InterlockedIncrement(&ctx->ObservedBytes);
    }

#if DLL0508_ENABLE_PROBE || DLL0508_ENABLE_TRANSFORM
    /* Command reply collection: while a bring-up transaction expects
     * replies, capture data bytes and swallow them so i8042prt does
     * not assemble them into mouse packets. 0xFA (ACK) and 0xFE
     * (RESEND) are command-protocol bytes, never valid reply data, so
     * they are swallowed without counting. Transactions expecting no
     * data still swallow protocol bytes (and anything else the
     * disabled pad emits) until the sender clears CmdState. */
    if (DataByte != NULL && *DataByte == 0xFA) {
        InterlockedIncrement(&ctx->TotalAcks);
    }
    if (ctx->CmdState == 1 && DataByte != NULL &&
        *DataByte != 0xFA && *DataByte != 0xFE) {
        UCHAR cmdByte = *DataByte;
        LONG cmdIndex = InterlockedIncrement(&ctx->CmdReceived) - 1;

        if (cmdIndex >= 0 && cmdIndex < (LONG)ARRAYSIZE(ctx->CmdReply)) {
            ctx->CmdReply[cmdIndex] = cmdByte;
        }
        if (ctx->CmdExpected > 0 &&
            cmdIndex + 1 == ctx->CmdExpected) {
            /* KeSetEvent is DISPATCH_LEVEL-max; the ISR hook runs
             * at DIRQL. Queue the DPC (legal at DIRQL) to signal.
             * Exact match only: extra bytes must not queue a stale
             * signal for the next transaction. */
            (void)KeInsertQueueDpc(&ctx->CmdDpc, NULL, NULL);
        }
        *ContinueProcessing = FALSE;
        return TRUE;
    }
    /* FA/FE during a transaction fall through (ContinueProcessing
     * TRUE below): i8042prt must see ACK/RESEND to complete its
     * write queue. Swallowing them stalls its write thread and
     * appears to provoke device resets (vendor chains them too).
     * Data reply bytes above remain swallowed. */
#endif

    if (ctx->UpperIsrHook != NULL) {
        result = ctx->UpperIsrHook(ctx->UpperHookContext,
                                   CurrentInput,
                                   CurrentOutput,
                                   StatusByte,
                                   DataByte,
                                   ContinueProcessing,
                                   MouseState,
                                   ResetSubState);
        if (!result || !*ContinueProcessing) {
            return result;
        }
    }

#if DLL0508_ENABLE_TRANSFORM
    /*
     * Transform path: only active after probed v3 identification and
     * successful register init (TransformActive set by the work item).
     *
     * Reporting contract: fill *CurrentInput, call QueueMousePacket
     * with the saved CallContext, then set *ContinueProcessing=FALSE
     * so i8042prt does not also parse the byte as a PS/2 packet
     * (the pad emits 6-byte ALPS packets i8042prt cannot parse).
     *
     * v3 packet pairing (kernel alps_process_touchpad_packet_v3_v5):
     * a position packet with byte4 bit6 set (multi_touch) is followed
     * by a bitmap packet carrying the finger count for that position;
     * buffer it until the bitmap arrives. A following position packet
     * instead just clears the pending flag and is processed normally.
     * Trackstick packets (p[5]==0x3f) are swallowed (this pad model
     * has no trackstick; if one appears, loss is safer than garbage).
     */
    if (ctx->TransformActive &&
        ctx->Proto == ALPS_PROTO_V3 &&
        DataByte != NULL &&
        CurrentInput != NULL && ctx->QueueMousePacket != NULL) {
        alps_packet_t pkt;

        /* Command-protocol and reset traffic must reach i8042prt or its
         * write queue stalls / a device reset never completes. 0xFA and
         * 0xFE can never start a valid v3 packet (first byte needs
         * (b & 0xC8) == 0x08), so at a packet boundary they are protocol
         * bytes. While i8042prt itself is mid-sequence (reset: AA 00
         * follow the ACK) its MouseState is non-idle: pass everything. */
        if ((ctx->PacketLen == 0 &&
             (*DataByte == 0xFA || *DataByte == 0xFE)) ||
            (MouseState != NULL && (ULONG)(*MouseState) != 0)) {
            *ContinueProcessing = TRUE;
            return result;
        }

        if (ctx->PacketLen >= sizeof(ctx->Packet)) {
            ctx->PacketLen = 0;
        }
        ctx->Packet[ctx->PacketLen++] = *DataByte;
        if (ctx->PacketLen < sizeof(ctx->Packet)) {
            /* Partial packet: swallow the byte while assembling. */
            *ContinueProcessing = FALSE;
            return TRUE;
        }
        if (!alps_decode_ex(ALPS_PROTO_V3,
#if DLL0508_ENABLE_VENDOR_PARITY
                            Dll0508Filter_DecodeFlags(ctx),
#else
                            0,
#endif
                            ctx->Packet, sizeof(ctx->Packet), &pkt)) {
            /* Resync: drop the oldest byte, retry on subsequent bytes.
             * The dropped byte is not passed to i8042prt; in transform
             * mode the device emits only ALPS packets. */
            ULONG i;
            InterlockedIncrement(&ctx->SyncErrors);
            for (i = 0; i + 1 < sizeof(ctx->Packet); i++) {
                ctx->Packet[i] = ctx->Packet[i + 1];
            }
            ctx->PacketLen = (ULONG)sizeof(ctx->Packet) - 1;
            ctx->MultiPending = FALSE;
            *ContinueProcessing = FALSE;
            return TRUE;
        }
        InterlockedIncrement(&ctx->ValidPackets);
        ctx->PacketLen = 0;
        if (pkt.kind == ALPS_PACKET_TRACKSTICK) {
            ctx->MultiPending = FALSE;
            *ContinueProcessing = FALSE;
            return TRUE;
        }
        if (pkt.kind == ALPS_PACKET_BITMAP) {
            if (ctx->MultiPending) {
                alps_packet_t pos;
                LONG fingers = (LONG)alps_v3_bitmap_finger_count(
                    pkt.x_map, pkt.y_map);

                /* The run count can miss overlapping/adjacent fingers or
                 * be empty when a map is zero. The directed bitmap packet
                 * also encodes the firmware finger count (p[5] & 3, +1);
                 * use the larger value so a two-finger contact is not
                 * misread as one finger (which made two-finger taps come
                 * out as left clicks). */
                if ((LONG)pkt.fingers > fingers) {
                    fingers = (LONG)pkt.fingers;
                }
                ctx->MultiPending = FALSE;
                if (alps_decode_ex(ALPS_PROTO_V3,
#if DLL0508_ENABLE_VENDOR_PARITY
                                   Dll0508Filter_DecodeFlags(ctx),
#else
                                   0,
#endif
                                   ctx->MultiData, sizeof(ctx->MultiData), &pos) &&
                    pos.kind == ALPS_PACKET_POSITION) {
                    Dll0508Filter_ReportPosition(ctx, CurrentInput,
                                                 &pos, fingers, &pkt);
                }
            }
            *ContinueProcessing = FALSE;
            return TRUE;
        }
        /* Position packet. */
        if (pkt.multi_touch) {
            ULONG i;
            for (i = 0; i < sizeof(ctx->MultiData); i++) {
                ctx->MultiData[i] = ctx->Packet[i];
            }
            ctx->MultiPending = TRUE;
            *ContinueProcessing = FALSE;
            return TRUE;
        }
        ctx->MultiPending = FALSE;
        Dll0508Filter_ReportPosition(ctx, CurrentInput, &pkt, 0, NULL);
        *ContinueProcessing = FALSE;
        return TRUE;
    }
#endif /* DLL0508_ENABLE_TRANSFORM */

    *ContinueProcessing = TRUE;
    return result;
}

VOID
Dll0508Filter_ServiceCallback(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PMOUSE_INPUT_DATA InputDataStart,
    _In_ PMOUSE_INPUT_DATA InputDataEnd,
    _Inout_ PULONG InputDataConsumed
    )
{
    WDFDEVICE device = WdfWdmDeviceGetWdfDeviceHandle(DeviceObject);
    PDLL0508_FILTER_CONTEXT ctx =
        (device != NULL) ? FilterGetData(device) : NULL;

    if (ctx == NULL || ctx->UpperConnectData.ClassService == NULL) {
        /* No saved connection (should not happen in normal flow):
         * consume the packets so mouclass does not spin on them. */
        *InputDataConsumed = (ULONG)(InputDataEnd - InputDataStart);
        return;
    }
    /* CONNECT_DATA.ClassService is PVOID (kbdmou.h); call through the
     * PSERVICE_CALLBACK_ROUTINE typedef, per the Moufiltr contract. */
    ((PSERVICE_CALLBACK_ROUTINE)ctx->UpperConnectData.ClassService)(
        ctx->UpperConnectData.ClassDeviceObject,
        InputDataStart,
        InputDataEnd,
        InputDataConsumed);
}

#if DLL0508_ENABLE_PROBE || DLL0508_ENABLE_TRANSFORM
/*
 * Bring-up work item: Phase 2a identification, and (transform builds
 * with EnableTransform=1) the Linux ALPS v3 absolute-mode init.
 *
 * Identification sequence (vendor queue entries, DAT_00082af0 table):
 *   F5 (disable), E6 E6 E9 -> 3 reply bytes (E6 report),
 *   E7 E7 E7 E9 -> 3 (E7 signature), EC EC EC E9 -> 3 (firmware id;
 *   leaves the pad in command mode), then either register init (v3
 *   gestures) or EA (exit command mode), F3 64 (rate, init path only),
 *   F4 (enable, always).
 * Replies are collected by the ISR hook (CmdState == 1). The device is
 * disabled during bring-up so no motion packets interleave.
 */
static VOID
Dll0508Filter_CmdDpcRoutine(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2
    )
{
    PDLL0508_FILTER_CONTEXT ctx = (PDLL0508_FILTER_CONTEXT)DeferredContext;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);
    if (ctx != NULL) {
        (void)KeSetEvent(&ctx->CmdEvent, IO_NO_INCREMENT, FALSE);
    }
}

/*
 * Send one PS/2 byte and wait for its ACK. This mirrors the vendor
 * driver's Apf_SendCmdBytes (evidence/decompiled-apfiltr/functions/
 * 0x47970.c): WdfIoTargetSendInternalIoctlSynchronously on the default
 * lower target with a 1-byte WDF_MEMORY_DESCRIPTOR and a bounded
 * timeout (150 ms). Synchronous send is safe now that the ISR hook
 * passes 0xFA/0xFE through to i8042prt: i8042prt completes the write
 * request after seeing the device ACK. (The previous fire-and-forget
 * attempt timed out every ACK and hid the send NTSTATUS; the earlier
 * deadlock happened when the hook still swallowed 0xFA.)
 */
static BOOLEAN
Dll0508Filter_SendByteWaitAck(
    _In_ PDLL0508_FILTER_CONTEXT Ctx,
    _In_ UCHAR Command
    )
{
    WDF_MEMORY_DESCRIPTOR input;
    WDF_REQUEST_SEND_OPTIONS options;
    WDFIOTARGET target;
    NTSTATUS status;
    LONG acksBefore = Ctx->TotalAcks;
    LONG acksAfter;
    ULONG i;

    target = WdfDeviceGetIoTarget(Ctx->DeviceHandle);
    if (target == NULL) {
        (void)Dll0508Filter_WriteULongValue(Ctx, L"Dll0508SendFailStage", 1);
        (void)Dll0508Filter_WriteULongValue(Ctx, L"Dll0508SendFailStatus", 0);
        (void)Dll0508Filter_WriteULongValue(Ctx, L"Dll0508SendFailCmd", Command);
        return FALSE;
    }
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&input, &Command, sizeof(Command));
    WDF_REQUEST_SEND_OPTIONS_INIT(&options,
                                  WDF_REQUEST_SEND_OPTION_TIMEOUT |
                                  WDF_REQUEST_SEND_OPTION_SYNCHRONOUS);
    options.Timeout = -150LL * 10000; /* 150 ms */
    status = WdfIoTargetSendInternalIoctlSynchronously(
        target,
        NULL,
        IOCTL_INTERNAL_I8042_MOUSE_WRITE_BUFFER,
        &input,
        NULL,
        &options,
        NULL);
    if (!NT_SUCCESS(status)) {
        DLL0508_DBG(("Dll0508Filter: send %02x status %08x\n",
                     Command, status));
        (void)Dll0508Filter_WriteULongValue(Ctx, L"Dll0508SendFailStage", 2);
        (void)Dll0508Filter_WriteULongValue(Ctx, L"Dll0508SendFailStatus",
                                            (ULONG)status);
        (void)Dll0508Filter_WriteULongValue(Ctx, L"Dll0508SendFailCmd",
                                            Command);
        (void)Dll0508Filter_WriteULongValue(Ctx, L"Dll0508SendAckBefore",
                                            (ULONG)acksBefore);
        (void)Dll0508Filter_WriteULongValue(Ctx, L"Dll0508SendAckAfter",
                                            (ULONG)Ctx->TotalAcks);
        return FALSE;
    }
    for (i = 0; i < 150; i++) {
        if (Ctx->TotalAcks != acksBefore) {
            return TRUE;
        }
        Dll0508Filter_DelayMs(1);
    }
    acksAfter = Ctx->TotalAcks;
    DLL0508_DBG(("Dll0508Filter: ack timeout for %02x\n", Command));
    (void)Dll0508Filter_WriteULongValue(Ctx, L"Dll0508SendFailStage", 3);
    (void)Dll0508Filter_WriteULongValue(Ctx, L"Dll0508SendFailStatus", 0);
    (void)Dll0508Filter_WriteULongValue(Ctx, L"Dll0508SendFailCmd", Command);
    (void)Dll0508Filter_WriteULongValue(Ctx, L"Dll0508SendAckBefore",
                                        (ULONG)acksBefore);
    (void)Dll0508Filter_WriteULongValue(Ctx, L"Dll0508SendAckAfter",
                                        (ULONG)acksAfter);
    return FALSE;
}

/* Send bytes with no expected data reply, waiting for each byte's ACK
 * in the ISR hook. ACK/RESEND bytes are swallowed by the hook. */
static BOOLEAN
Dll0508Filter_SendNoReply(
    _In_ PDLL0508_FILTER_CONTEXT Ctx,
    _In_reads_(Count) const UCHAR *Commands,
    _In_ ULONG Count
    )
{
    ULONG i;

    KeClearEvent(&Ctx->CmdEvent);
    InterlockedExchange(&Ctx->CmdReceived, 0);
    Ctx->CmdExpected = 0;
    InterlockedExchange(&Ctx->CmdState, 1);
    for (i = 0; i < Count; i++) {
        if (!Dll0508Filter_SendByteWaitAck(Ctx, Commands[i])) {
            InterlockedExchange(&Ctx->CmdState, 0);
            return FALSE;
        }
    }
    InterlockedExchange(&Ctx->CmdState, 0);
    return TRUE;
}

/* Send bytes and collect ExpectedReplies data bytes (ACK/RESEND are
 * filtered by the ISR hook). */
static BOOLEAN
Dll0508Filter_SendWithReplies(
    _In_ PDLL0508_FILTER_CONTEXT Ctx,
    _In_reads_(Count) const UCHAR *Commands,
    _In_ ULONG Count,
    _In_ ULONG ExpectedReplies,
    _Out_writes_(ReplyCapacity) UCHAR *Replies,
    _In_ ULONG ReplyCapacity
    )
{
    LARGE_INTEGER timeout;
    NTSTATUS status;
    ULONG i;
    ULONG copyCount;
    ULONG extra = 0;

    /* Each GETINFO-style F2 (ALPS nibble 0xA) answers with one device-ID
     * byte ahead of the real reply. Count and skip those, otherwise the
     * reply window is off by one and the register read fails. */
    for (i = 0; i < Count; i++) {
        if (Commands[i] == 0xF2) {
            extra++;
        }
    }
    if (ExpectedReplies + extra > ARRAYSIZE(Ctx->CmdReply)) {
        return FALSE;
    }

    KeClearEvent(&Ctx->CmdEvent);
    InterlockedExchange(&Ctx->CmdReceived, 0);
    Ctx->CmdExpected = (LONG)(ExpectedReplies + extra);
    InterlockedExchange(&Ctx->CmdState, 1);

    for (i = 0; i < Count; i++) {
        if (!Dll0508Filter_SendByteWaitAck(Ctx, Commands[i])) {
            InterlockedExchange(&Ctx->CmdState, 0);
            return FALSE;
        }
    }
    if (ExpectedReplies == 0) {
        InterlockedExchange(&Ctx->CmdState, 0);
        return TRUE;
    }
    timeout.QuadPart = -500LL * 10000; /* 500 ms */
    status = KeWaitForSingleObject(&Ctx->CmdEvent,
                                   Executive,
                                   KernelMode,
                                   FALSE,
                                   &timeout);
    InterlockedExchange(&Ctx->CmdState, 0);
    if (status != STATUS_SUCCESS ||
        Ctx->CmdReceived < (LONG)(ExpectedReplies + extra)) {
        return FALSE;
    }
    copyCount = ExpectedReplies;
    if (copyCount > ReplyCapacity) {
        copyCount = ReplyCapacity;
    }
    RtlCopyMemory(Replies, &Ctx->CmdReply[extra], copyCount);
    return TRUE;
}

/*
 * ALPS v3 command-mode nibble encoding (kernel alps_v3_nibble_commands;
 * commands are PS/2 bytes: SETPOLL F0, RESET_DIS F6, SETSCALE21 E7,
 * SETRATE F3 <rate>, GETINFO F2, SETRES E8 <res>, SETSCALE11 E6).
 */
static ULONG
Dll0508Filter_AppendNibble(
    _Out_writes_(2) UCHAR *Sequence,
    _In_ ULONG Count,
    _In_ ULONG Nibble
    )
{
    switch (Nibble & 0xF) {
    case 0x0: Sequence[Count++] = 0xF0; break;
    case 0x1: Sequence[Count++] = 0xF6; break;
    case 0x2: Sequence[Count++] = 0xE7; break;
    case 0x3: Sequence[Count++] = 0xF3; Sequence[Count++] = 0x0A; break;
    case 0x4: Sequence[Count++] = 0xF3; Sequence[Count++] = 0x14; break;
    case 0x5: Sequence[Count++] = 0xF3; Sequence[Count++] = 0x28; break;
    case 0x6: Sequence[Count++] = 0xF3; Sequence[Count++] = 0x3C; break;
    case 0x7: Sequence[Count++] = 0xF3; Sequence[Count++] = 0x50; break;
    case 0x8: Sequence[Count++] = 0xF3; Sequence[Count++] = 0x64; break;
    case 0x9: Sequence[Count++] = 0xF3; Sequence[Count++] = 0xC8; break;
    case 0xA: Sequence[Count++] = 0xF2; break;
    case 0xB: Sequence[Count++] = 0xE8; Sequence[Count++] = 0x00; break;
    case 0xC: Sequence[Count++] = 0xE8; Sequence[Count++] = 0x01; break;
    case 0xD: Sequence[Count++] = 0xE8; Sequence[Count++] = 0x02; break;
    case 0xE: Sequence[Count++] = 0xE8; Sequence[Count++] = 0x03; break;
    default:  Sequence[Count++] = 0xE6; break; /* 0xF */
    }
    return Count;
}

/* EC + 4 address nibbles (bits 12..0), then caller appends payload. */
static ULONG
Dll0508Filter_AppendSetAddr(
    _Out_writes_(9) UCHAR *Sequence,
    _In_ ULONG Addr
    )
{
    ULONG count = 0;
    LONG shift;

    Sequence[count++] = 0xEC; /* addr_command for v3 (RESET_WRAP) */
    for (shift = 12; shift >= 0; shift -= 4) {
        count = Dll0508Filter_AppendNibble(Sequence, count,
                                           (Addr >> shift) & 0xF);
    }
    return count;
}

/* Read one command-mode register; verifies the echoed address. */
static BOOLEAN
Dll0508Filter_RegRead(
    _In_ PDLL0508_FILTER_CONTEXT Ctx,
    _In_ ULONG Addr,
    _Out_ UCHAR *Value
    )
{
    UCHAR sequence[12];
    UCHAR reply[3];
    ULONG count;

    count = Dll0508Filter_AppendSetAddr(sequence, Addr);
    sequence[count++] = 0xE9; /* GETINFO */
    if (!Dll0508Filter_SendWithReplies(Ctx, sequence, count,
                                       3, reply, sizeof(reply))) {
        return FALSE;
    }
    if (reply[0] != (UCHAR)((Addr >> 8) & 0xFF) ||
        reply[1] != (UCHAR)(Addr & 0xFF)) {
        DLL0508_DBG(("Dll0508Filter: reg %03x echo %02x %02x\n",
                     Addr, reply[0], reply[1]));
        return FALSE;
    }
    *Value = reply[2];
    return TRUE;
}

static BOOLEAN
Dll0508Filter_RegWrite(
    _In_ PDLL0508_FILTER_CONTEXT Ctx,
    _In_ ULONG Addr,
    _In_ UCHAR Value
    )
{
    UCHAR sequence[16];
    ULONG count;

    count = Dll0508Filter_AppendSetAddr(sequence, Addr);
    count = Dll0508Filter_AppendNibble(sequence, count, (Value >> 4) & 0xF);
    count = Dll0508Filter_AppendNibble(sequence, count, Value & 0xF);
    return Dll0508Filter_SendNoReply(Ctx, sequence, count);
}

/* EC EC EC E9: enter command mode, validate firmware id. */
static BOOLEAN
Dll0508Filter_EnterCommandMode(
    _In_ PDLL0508_FILTER_CONTEXT Ctx,
    _Out_ UCHAR FirmwareId[3]
    )
{
    static const UCHAR seq[] = { 0xEC, 0xEC, 0xEC, 0xE9 };

    if (!Dll0508Filter_SendWithReplies(Ctx, seq, ARRAYSIZE(seq),
                                       3, FirmwareId, 3)) {
        return FALSE;
    }
    return alps_v3_is_valid_firmware_id(FirmwareId) ? TRUE : FALSE;
}

static BOOLEAN
Dll0508Filter_SendEnumCmd(
    _In_ PDLL0508_FILTER_CONTEXT Ctx,
    _In_ UCHAR Command
    )
{
    return Dll0508Filter_SendNoReply(Ctx, &Command, 1) ? TRUE : FALSE;
}

static BOOLEAN
Dll0508Filter_IsSuperseded(_In_ PDLL0508_FILTER_CONTEXT Ctx)
{
    return g_CurrentCtx != (PVOID)Ctx;
}

#if DLL0508_ENABLE_TRANSFORM
/* Clear all per-contact transform state. Called with the transform
 * inactive, immediately before it is armed. */
static VOID
Dll0508Filter_ResetTransformState(_In_ PDLL0508_FILTER_CONTEXT ctx)
{
    ctx->PacketLen = 0;
    ctx->PrevX = 0;
    ctx->PrevY = 0;
    ctx->PrevButtons = 0;
    ctx->PositionValid = FALSE;
    ctx->MoveAccumX = 0;
    ctx->MoveAccumY = 0;
    ctx->TouchActive = FALSE;
    ctx->Core.contact_latched = 0; /* the next touch needs full pressure again */
    ctx->TouchMaxFingers = 0;
    ctx->TouchStartX = 0;
    ctx->TouchStartY = 0;
    ctx->TouchStartTicks = 0;
    ctx->TouchMoved = FALSE;
    ctx->TouchExpired = FALSE;
    ctx->TouchButtonSeen = FALSE;
    ctx->TouchTapBlocked = FALSE;
    ctx->TapLockoutTicks = 0;
    ctx->MultiPending = FALSE;
    ctx->FingerCount = 0;
    ctx->ScrollActive = FALSE;
    ctx->ScrollAccumX = 0;
    ctx->ScrollAccumY = 0;
    InterlockedExchange(&ctx->ValidPackets, 0);
    InterlockedExchange(&ctx->SyncErrors, 0);
    InterlockedExchange(&ctx->WheelEvents, 0);
}
#endif

static VOID Dll0508Filter_BringupMain(_In_ PDLL0508_FILTER_CONTEXT Ctx);

VOID
Dll0508Filter_EvtProbeWorkItem(
    _In_ WDFWORKITEM WorkItem
    )
{
    PDLL0508_FILTER_CONTEXT ctx = ProbeGetData(WorkItem)->Ctx;
    LONG seq = InterlockedIncrement(&g_BringupSeq);

    (void)Dll0508Filter_WriteULongValue(ctx, L"Dll0508BringupSeq",
                                        (ULONG)seq);
    /* Serialize bring-up driver-wide: a spurious D0 bounce at boot
     * re-enqueues the work item (see D0Entry), and PnP may recreate
     * the device object (fresh context) within one boot. A duplicate
     * must return silently - touching the shared command state or
     * rewriting the brake/stage values would corrupt the run in
     * progress (observed live 2026-12-16: duplicate overwrote
     * stage/state with "braked"). */
    if (InterlockedCompareExchange(&g_BringupActive, 1, 0) != 0) {
        Dll0508Filter_ProbeStage(ctx, L"wi-duplicate-silent",
                                 STATUS_SUCCESS);
        return;
    }
    Dll0508Filter_ProbeStage(ctx, L"wi-enter", STATUS_SUCCESS);
    Dll0508Filter_BringupMain(ctx);
    InterlockedExchange(&g_BringupActive, 0);
}

static VOID
Dll0508Filter_BringupMain(
    _In_ PDLL0508_FILTER_CONTEXT ctx
    )
{
    static const UCHAR e6Probe[] = { 0xE6, 0xE6, 0xE9 };
    static const UCHAR e7Probe[] = { 0xE7, 0xE7, 0xE7, 0xE9 };
    static const UCHAR ecProbe[] = { 0xEC, 0xEC, 0xEC, 0xE9 };
    BOOLEAN arm = FALSE;
    BOOLEAN anyOk = FALSE;
    BOOLEAN inCmdMode = FALSE;
    BOOLEAN needIdent;
    alps_proto_t proto;
#if DLL0508_ENABLE_TRANSFORM
    BOOLEAN enableTransform = FALSE;
    BOOLEAN statusArmed = FALSE;
    LONG wasActive = 0;
    alps_proto_t prevProto = ctx->Proto;
    ULONG transformStatus = DLL0508_STATUS_IDLE;
#endif

    DLL0508_DBG(("Dll0508Filter: bring-up start\n"));
    Dll0508Filter_ProbeStage(ctx, L"workitem-enter", STATUS_SUCCESS);
    /* Let i8042prt finish its own reset/enable sequencing first. */
    Dll0508Filter_DelayMs(100);
#if DLL0508_ENABLE_TRANSFORM
    if (ctx->StopInit) {
        return;
    }
#endif
    /* Manual on-demand trigger only (control-device IOCTL, see
     * EvtControlDeviceIoControl): the user fires this well after boot, when
     * the device incarnation is long stable. Boot-time incarnation
     * churn (PnP recreates the device object + reloads the driver
     * seconds after boot - observed live 2026-12-16) is therefore
     * irrelevant; a short settle + superseded check remain as cheap
     * insurance against a surprise device restart mid-run. */
    Dll0508Filter_DelayMs(250);
    if (Dll0508Filter_IsSuperseded(ctx)) {
        Dll0508Filter_ProbeStage(ctx, L"wi-superseded", STATUS_SUCCESS);
        return;
    }

#if DLL0508_ENABLE_PROBE
    /* One-shot arm: read + clear + flush BEFORE any command below. */
    arm = Dll0508Filter_ReadAndClearProbeArm(
        Dll0508Filter_GetDriverHandle(ctx));
#endif

#if DLL0508_ENABLE_TRANSFORM
    {
        ULONG enableValue = 0;
        (void)Dll0508Filter_ReadULongValue(ctx,
                                           DLL0508_ENABLE_TRANSFORM_VALUE,
                                           0, &enableValue);
        enableTransform = (enableValue != 0) ? TRUE : FALSE;
    }
    (void)Dll0508Filter_ReadULongValue(ctx, DLL0508_TRANSFORM_STATUS_VALUE,
                                       DLL0508_STATUS_IDLE,
                                       &transformStatus);
    Dll0508Filter_ApplyTuning(ctx);

    /* Manual trigger only: without the one-shot arm this run is a
     * no-op. The arm was read+cleared+flushed above, before commands. */
    if (!arm) {
        Dll0508Filter_ProbeStage(ctx, L"idle-no-arm", STATUS_SUCCESS);
        return;
    }
    if (enableTransform &&
        transformStatus != DLL0508_STATUS_IDLE &&
        g_AttemptThisBoot == 0) {
        /* A previous FULL attempt reached register writes and never
         * cleaned up (bugcheck class): refuse register writes until a
         * human resets TransformStatus to 0. Ident-only runs
         * (EnableTransform=0) remain allowed for diagnosis. The brake
         * is armed only after identification succeeds (below), so
         * early death leaves status=0 and cannot trip this. */
        Dll0508Filter_ProbeStage(ctx, L"braked-transform-status",
                                 STATUS_UNSUCCESSFUL);
        (void)Dll0508Filter_ProbeWriteValue(ctx,
                                            L"Dll0508TransformState",
                                            L"braked");
        return;
    }
    /* NOTE: TransformStatus=Attempt is written LATER, after successful
     * v3 identification and immediately before register writes. */
#else
    if (!arm) {
        Dll0508Filter_ProbeStage(ctx, L"idle-no-arm", STATUS_SUCCESS);
        return;
    }
#endif

    if (Dll0508Filter_IsSuperseded(ctx)) {
        Dll0508Filter_ProbeStage(ctx, L"wi-superseded-mid", STATUS_SUCCESS);
        return;
    }
#if DLL0508_ENABLE_TRANSFORM
    /* A retrigger while the transform is live must hand command/ACK
     * traffic back to i8042prt's normal path for the duration of the
     * run; the transform is re-armed only after a successful init. */
    wasActive = InterlockedExchange(&ctx->TransformActive, 0);
    ctx->PacketLen = 0;
    ctx->MultiPending = FALSE;
#endif
    /* Disable data reporting while we talk to the pad. */
    {
        BOOLEAN f5Ok;

        Dll0508Filter_ProbeStage(ctx, L"before-f5", STATUS_SUCCESS);
        f5Ok = Dll0508Filter_SendEnumCmd(ctx, 0xF5);

        Dll0508Filter_ProbeStage(ctx, L"after-f5",
                                 f5Ok ? STATUS_SUCCESS
                                      : STATUS_UNSUCCESSFUL);
        if (!f5Ok) {
#if DLL0508_ENABLE_TRANSFORM
            /* Nothing was changed on the pad: if it was transforming,
             * re-arm the decoder BEFORE F4 so no packet slips through
             * to the stock parser (hardware and decoder stay matched). */
            if (wasActive && !ctx->StopInit) {
                InterlockedExchange(&ctx->TransformActive, 1);
            }
#endif
            (void)Dll0508Filter_SendEnumCmd(ctx, 0xF4);
#if DLL0508_ENABLE_TRANSFORM
            (void)Dll0508Filter_ProbeWriteValue(ctx,
                                                L"Dll0508TransformState",
                                                L"f5-failed");
#endif
            return;
        }
    }

    needIdent = (arm || ctx->Proto == ALPS_PROTO_UNKNOWN) ? TRUE : FALSE;
    if (needIdent) {
        WCHAR classText[16];
        WCHAR hexText[8];

        ctx->ProbeE6Ok = Dll0508Filter_SendWithReplies(
            ctx, e6Probe, ARRAYSIZE(e6Probe), 3, ctx->ProbeE6, 3);
        Dll0508Filter_ProbeStage(ctx, L"after-e6",
                                 ctx->ProbeE6Ok ? STATUS_SUCCESS
                                                : STATUS_UNSUCCESSFUL);
        ctx->ProbeE7Ok = Dll0508Filter_SendWithReplies(
            ctx, e7Probe, ARRAYSIZE(e7Probe), 3, ctx->ProbeE7, 3);
        Dll0508Filter_ProbeStage(ctx, L"after-e7",
                                 ctx->ProbeE7Ok ? STATUS_SUCCESS
                                                : STATUS_UNSUCCESSFUL);
        ctx->ProbeECOk = Dll0508Filter_SendWithReplies(
            ctx, ecProbe, ARRAYSIZE(ecProbe), 3, ctx->ProbeEC, 3);
        inCmdMode = ctx->ProbeECOk;
        Dll0508Filter_ProbeStage(ctx, L"after-ec",
                                 ctx->ProbeECOk ? STATUS_SUCCESS
                                                : STATUS_UNSUCCESSFUL);
        anyOk = (ctx->ProbeE6Ok || ctx->ProbeE7Ok || ctx->ProbeECOk)
            ? TRUE : FALSE;
        proto = alps_classify(ctx->ProbeE7Ok ? ctx->ProbeE7 : NULL,
                              ctx->ProbeECOk ? ctx->ProbeEC : NULL);
#if DLL0508_ENABLE_TRANSFORM
        prevProto = ctx->Proto;
#endif
        ctx->Proto = proto;

        DLL0508_DBG(("Dll0508Filter: probe E6ok=%d %02x %02x %02x | "
                     "E7ok=%d %02x %02x %02x | ECok=%d %02x %02x %02x | "
                     "proto=%d\n",
                     ctx->ProbeE6Ok,
                     ctx->ProbeE6[0], ctx->ProbeE6[1], ctx->ProbeE6[2],
                     ctx->ProbeE7Ok,
                     ctx->ProbeE7[0], ctx->ProbeE7[1], ctx->ProbeE7[2],
                     ctx->ProbeECOk,
                     ctx->ProbeEC[0], ctx->ProbeEC[1], ctx->ProbeEC[2],
                     (int)proto));

        switch (proto) {
        case ALPS_PROTO_V1: Dll0508Filter_CopyWide(classText, ARRAYSIZE(classText), L"v1"); break;
        case ALPS_PROTO_V2: Dll0508Filter_CopyWide(classText, ARRAYSIZE(classText), L"v2"); break;
        case ALPS_PROTO_V2_INTERLEAVED: Dll0508Filter_CopyWide(classText, ARRAYSIZE(classText), L"v2-interleaved"); break;
        case ALPS_PROTO_V3: Dll0508Filter_CopyWide(classText, ARRAYSIZE(classText), L"v3"); break;
        case ALPS_PROTO_V4: Dll0508Filter_CopyWide(classText, ARRAYSIZE(classText), L"v4"); break;
        case ALPS_PROTO_V5: Dll0508Filter_CopyWide(classText, ARRAYSIZE(classText), L"v5"); break;
        case ALPS_PROTO_V7: Dll0508Filter_CopyWide(classText, ARRAYSIZE(classText), L"v7"); break;
        case ALPS_PROTO_V8: Dll0508Filter_CopyWide(classText, ARRAYSIZE(classText), L"v8"); break;
        default: Dll0508Filter_CopyWide(classText, ARRAYSIZE(classText), L"unknown"); break;
        }

        Dll0508Filter_Hex3(ctx->ProbeE6, hexText, ARRAYSIZE(hexText));
        (void)Dll0508Filter_ProbeWriteValue(ctx, L"Dll0508ProbeE6", hexText);
        Dll0508Filter_Hex3(ctx->ProbeE7, hexText, ARRAYSIZE(hexText));
        (void)Dll0508Filter_ProbeWriteValue(ctx, L"Dll0508ProbeE7", hexText);
        Dll0508Filter_Hex3(ctx->ProbeEC, hexText, ARRAYSIZE(hexText));
        (void)Dll0508Filter_ProbeWriteValue(ctx, L"Dll0508ProbeEC", hexText);
        (void)Dll0508Filter_ProbeWriteValue(ctx, L"Dll0508ProbeClass",
                                            classText);
        (void)Dll0508Filter_ProbeWriteValue(ctx, L"Dll0508ProbeResult",
                                            anyOk ? L"ok" : L"no-reply");
        (void)Dll0508Filter_ProbeWriteValue(
            ctx, L"Dll0508ProbeE6Valid",
            (ctx->ProbeE6Ok && alps_is_alps_e6(ctx->ProbeE6)) ? L"1" : L"0");
    } else {
        /* Resume re-init with a known protocol: just re-enter command
         * mode and validate the firmware id. */
        inCmdMode = Dll0508Filter_EnterCommandMode(ctx, ctx->ProbeEC);
        ctx->ProbeECOk = inCmdMode;
        proto = ctx->Proto;
    }

#if DLL0508_ENABLE_TRANSFORM
    if (Dll0508Filter_IsSuperseded(ctx)) {
        Dll0508Filter_ProbeStage(ctx, L"wi-superseded-mid", STATUS_SUCCESS);
        return;
    }
    if (enableTransform &&
        ctx->Proto == ALPS_PROTO_V3 &&
        ctx->ProbeECOk &&
        alps_v3_is_valid_firmware_id(ctx->ProbeEC)) {
        BOOLEAN initOk = TRUE;
        UCHAR regVal = 0;

        if (!inCmdMode) {
            inCmdMode = Dll0508Filter_EnterCommandMode(ctx, ctx->ProbeEC);
            ctx->ProbeECOk = inCmdMode;
        }
        if (!inCmdMode || ctx->StopInit) {
            initOk = FALSE;
        } else {
            /* Arm the brake now - after ident, before any register
             * write. A bugcheck from here leaves status=1 for the next
             * boot. Incarnation death before this point never arms.
             * Mark the attempt BEFORE the write for same-load resumes. */
            InterlockedExchange(&g_AttemptThisBoot, 1);
            if (NT_SUCCESS(Dll0508Filter_WriteULongValue(
                    ctx, DLL0508_TRANSFORM_STATUS_VALUE,
                    DLL0508_STATUS_ATTEMPT))) {
                statusArmed = TRUE;
                Dll0508Filter_ProbeStage(ctx, L"attempt-armed",
                                         STATUS_SUCCESS);
            } else {
                Dll0508Filter_ProbeStage(ctx, L"status-write-failed",
                                         STATUS_UNSUCCESSFUL);
            }
            /* Linux alps_hw_init_v3 / alps_absolute_mode_v3 sequence.
             * Each read verifies the pad answered at the right
             * register address before we write it. */
            initOk = statusArmed &&
                     Dll0508Filter_RegRead(ctx, 0x0004, &regVal) &&
                     Dll0508Filter_RegWrite(ctx, 0x0004,
                                            (UCHAR)(regVal | 0x06)) &&
                     Dll0508Filter_RegRead(ctx, 0x0006, &regVal) &&
                     Dll0508Filter_RegWrite(ctx, 0x0006,
                                            (UCHAR)(regVal | 0x01)) &&
                     Dll0508Filter_RegRead(ctx, 0x0007, &regVal) &&
                     Dll0508Filter_RegWrite(ctx, 0x0007,
                                            (UCHAR)(regVal | 0x01)) &&
                     Dll0508Filter_RegRead(ctx, 0x0144, &regVal) &&
                     Dll0508Filter_RegWrite(ctx, 0x0144, 0x04) &&
                     Dll0508Filter_RegRead(ctx, 0x0159, &regVal) &&
                     Dll0508Filter_RegWrite(ctx, 0x0159, 0x03) &&
                     Dll0508Filter_RegRead(ctx, 0x0163, &regVal) &&
                     Dll0508Filter_RegWrite(ctx, 0x0163, 0x03) &&
                     Dll0508Filter_RegRead(ctx, 0x0162, &regVal) &&
                     Dll0508Filter_RegWrite(ctx, 0x0162, 0x04);
            Dll0508Filter_ProbeStage(ctx, L"after-v3-regs",
                                     initOk ? STATUS_SUCCESS
                                            : STATUS_UNSUCCESSFUL);
            if (initOk) {
                static const UCHAR rateCmd[] = { 0xF3 };
                static const UCHAR rateVal[] = { 0x64 };

                initOk = Dll0508Filter_SendEnumCmd(ctx, 0xEA) &&
                         Dll0508Filter_SendNoReply(ctx, rateCmd,
                                                   ARRAYSIZE(rateCmd)) &&
                         Dll0508Filter_SendNoReply(ctx, rateVal,
                                                   ARRAYSIZE(rateVal));
                if (initOk) {
                    /* Arm the transform BEFORE F4 so the first absolute
                     * packet after the pad starts streaming is already
                     * consumed (otherwise i8042prt would parse a v3
                     * packet as PS/2 and stick buttons down). */
                    Dll0508Filter_ResetTransformState(ctx);
                    InterlockedExchange(&ctx->TransformActive, 1);
                    initOk = Dll0508Filter_SendEnumCmd(ctx, 0xF4);
                    if (!initOk) {
                        InterlockedExchange(&ctx->TransformActive, 0);
                    } else {
                        inCmdMode = FALSE;
                    }
                }
            }
        }

        /* D0Exit may have raced the register chain. Publish ACTIVE, then
         * re-check StopInit: D0Exit sets StopInit before clearing
         * TransformActive, so either we see StopInit here or D0Exit's
         * clear lands after our set - never a stale active transform. */
        if (initOk && ctx->StopInit) {
            InterlockedExchange(&ctx->TransformActive, 0);
            /* Power-down, not a crash: the resume reset restores stock
             * mode, so do not leave the boot-loop brake armed. */
            (void)Dll0508Filter_WriteULongValue(
                ctx, DLL0508_TRANSFORM_STATUS_VALUE, DLL0508_STATUS_IDLE);
            Dll0508Filter_ProbeStage(ctx, L"wi-stopped-mid-init",
                                     STATUS_UNSUCCESSFUL);
            return;
        }

        if (initOk) {
            (void)Dll0508Filter_WriteULongValue(
                ctx, DLL0508_TRANSFORM_STATUS_VALUE, DLL0508_STATUS_ACTIVE);
            if (ctx->StopInit) {
                /* D0Exit landed between the check above and the ACTIVE
                 * write: it saw ATTEMPT and left it. Reconcile now so a
                 * clean power-down does not leave a stale ACTIVE brake. */
                InterlockedExchange(&ctx->TransformActive, 0);
                (void)Dll0508Filter_WriteULongValue(
                    ctx, DLL0508_TRANSFORM_STATUS_VALUE,
                    DLL0508_STATUS_IDLE);
                Dll0508Filter_ProbeStage(ctx, L"wi-stopped-mid-init",
                                         STATUS_UNSUCCESSFUL);
                return;
            }
            Dll0508Filter_ProbeStage(ctx, L"transform-active",
                                     STATUS_SUCCESS);
            (void)Dll0508Filter_ProbeWriteValue(ctx,
                                                L"Dll0508TransformState",
                                                L"active");
            return;
        }

        /* Failure: get out of command mode and back to stock stream
         * mode. TransformStatus stays 1 (brake) once armed - the pad
         * may be in absolute mode already. Skip cleanup sends when
         * superseded: sending on a dying incarnation can wedge. */
        Dll0508Filter_ProbeStage(ctx, L"v3-init-failed",
                                 STATUS_UNSUCCESSFUL);
        if (!Dll0508Filter_IsSuperseded(ctx)) {
            if (inCmdMode) {
                (void)Dll0508Filter_SendEnumCmd(ctx, 0xEA);
            }
            if (statusArmed || wasActive) {
                /* Register writes may already have put the pad in
                 * absolute mode: a full reset (FF -> FA AA 00) is the
                 * only way back to stock PS/2 streaming. */
                static const UCHAR resetCmd[] = { 0xFF };
                UCHAR resetReply[2];

                if (!Dll0508Filter_SendWithReplies(
                        ctx, resetCmd, ARRAYSIZE(resetCmd), 2,
                        resetReply, sizeof(resetReply))) {
                    (void)Dll0508Filter_SendWithReplies(
                        ctx, resetCmd, ARRAYSIZE(resetCmd), 2,
                        resetReply, sizeof(resetReply));
                }
            }
            (void)Dll0508Filter_SendEnumCmd(ctx, 0xF4);
        }
        (void)Dll0508Filter_ProbeWriteValue(ctx, L"Dll0508TransformState",
                                            L"failed");
        return;
    }
#endif /* DLL0508_ENABLE_TRANSFORM */

    /* Not initializing: exit command mode if probing entered it, and
     * always re-enable the device (stock PS/2 stream mode). Skip the
     * sends entirely when superseded (dying incarnation). */
    Dll0508Filter_ProbeStage(ctx, L"before-f4", STATUS_SUCCESS);
    if (!Dll0508Filter_IsSuperseded(ctx)) {
        if (inCmdMode) {
            (void)Dll0508Filter_SendEnumCmd(ctx, 0xEA);
        }
#if DLL0508_ENABLE_TRANSFORM
        if (wasActive) {
            /* The transform was live (pad in absolute mode) and this
             * retrigger did not re-arm it: reset the pad to stock mode so
             * hardware and packet parser stay matched. */
            static const UCHAR resetCmd[] = { 0xFF };
            UCHAR resetReply[2];

            BOOLEAN resetOk = Dll0508Filter_SendWithReplies(
                ctx, resetCmd, ARRAYSIZE(resetCmd), 2,
                resetReply, sizeof(resetReply));

            if (!resetOk) {
                resetOk = Dll0508Filter_SendWithReplies(
                    ctx, resetCmd, ARRAYSIZE(resetCmd), 2,
                    resetReply, sizeof(resetReply));
            }
            if (!resetOk && !ctx->StopInit) {
                /* Pad mode unknown, most likely still absolute: keep the
                 * decoder so packets are not fed to the stock parser. */
                /* Decoder needs the v3 protocol it had, not the (possibly
                 * failed) re-probe classification. Restore before arming,
                 * and arm before F4. */
                ctx->Proto = prevProto;
                InterlockedExchange(&ctx->TransformActive, 1);
            }
        }
#endif
        (void)Dll0508Filter_SendEnumCmd(ctx, 0xF4);
    }

#if DLL0508_ENABLE_TRANSFORM
    (void)Dll0508Filter_ProbeWriteValue(
        ctx, L"Dll0508TransformState",
        enableTransform ? L"skipped-not-v3" : L"probe-only");
#endif
    InterlockedExchange(&ctx->ProbeState, anyOk ? 2 : 3);
    Dll0508Filter_ProbeStage(ctx, L"done", STATUS_SUCCESS);
}
#endif /* DLL0508_ENABLE_PROBE || DLL0508_ENABLE_TRANSFORM */
