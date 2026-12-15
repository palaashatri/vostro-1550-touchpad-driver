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
 * Probe builds (DLL0508_ENABLE_PROBE) additionally send the Phase 2a
 * identification sequence, but ONLY when the one-shot ProbeOnConnect
 * registry arm was present: the arm is cleared and flushed in
 * EvtDeviceAdd before any command is sent, so a probe bugcheck cannot
 * boot-loop the machine. The probe never enables packet transform.
 */
#include "Dll0508Filter.h"

#if DLL0508_ENABLE_PROBE
static VOID Dll0508Filter_ProbeDpcRoutine(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2);

static BOOLEAN Dll0508Filter_ReadAndClearProbeArm(_In_ WDFDRIVER Driver);

static VOID Dll0508Filter_CopyWide(
    _Out_ PWCHAR Destination,
    _In_ ULONG DestinationChars,
    _In_ PCWSTR Source);
#endif

#ifdef ALLOC_PRAGMA
#pragma alloc_text(INIT, DriverEntry)
#pragma alloc_text(PAGE, Dll0508Filter_EvtDeviceAdd)
#pragma alloc_text(PAGE, Dll0508Filter_EvtIoInternalDeviceControl)
#endif

NTSTATUS
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath
    )
{
    WDF_DRIVER_CONFIG config;
    NTSTATUS status;

    WDF_DRIVER_CONFIG_INIT(&config, Dll0508Filter_EvtDeviceAdd);

    status = WdfDriverCreate(DriverObject,
                             RegistryPath,
                             WDF_NO_OBJECT_ATTRIBUTES,
                             &config,
                             WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) {
        DLL0508_DBG(("Dll0508Filter: WdfDriverCreate failed 0x%x\n", status));
    }
    return status;
}

#if DLL0508_ENABLE_PROBE
#define DLL0508_PROBE_ARM_VALUE_NAME L"ProbeOnConnect"

/*
 * Reads the one-shot probe arm flag from the driver's service Parameters
 * key. When the value is DWORD 1 it is cleared and flushed to disk BEFORE
 * returning TRUE, so a bugcheck during probing cannot repeat on the next
 * boot. Any failure returns FALSE (fail closed): a probe that cannot be
 * made one-shot is not worth a boot-loop risk.
 *
 * Arm it from user mode with tools/probe-run.ps1 (elevated), which then
 * restarts the device to run EvtDeviceAdd again.
 *
 * Called from EvtDeviceAdd at PASSIVE_LEVEL, before WdfDeviceCreate, so
 * it cannot touch DeviceInit or any post-create state.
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
#endif /* DLL0508_ENABLE_PROBE */

NTSTATUS
Dll0508Filter_EvtDeviceAdd(
    _In_ WDFDRIVER Driver,
    _Inout_ PWDFDEVICE_INIT DeviceInit
    )
{
    WDF_OBJECT_ATTRIBUTES deviceAttributes;
    WDF_IO_QUEUE_CONFIG queueConfig;
    NTSTATUS status;
    WDFDEVICE device;
#if DLL0508_ENABLE_PROBE
    BOOLEAN probeArmed;
#endif

    UNREFERENCED_PARAMETER(Driver);
    PAGED_CODE();

#if DLL0508_ENABLE_PROBE
    /* One-shot arm: read + clear + flush BEFORE any device object exists,
     * so a bugcheck inside the probe work item cannot repeat on the next
     * boot. Any failure here disarms the probe (fail closed). */
    probeArmed = Dll0508Filter_ReadAndClearProbeArm(Driver);
#endif

    /* Every DeviceInit API is called before WdfDeviceCreate. The
     * framework consumes (NULLs) DeviceInit on success; touching it
     * afterwards violates the KMDF DeviceInitAPI rule and bugchecks
     * 0x10D (WDF_Violation). See docs/DISCOVERY-WDF-VIOLATION.md. */
    WdfFdoInitSetFilter(DeviceInit);
    WdfDeviceInitSetDeviceType(DeviceInit, FILE_DEVICE_MOUSE);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&deviceAttributes,
                                            DLL0508_FILTER_CONTEXT);

    status = WdfDeviceCreate(&DeviceInit, &deviceAttributes, &device);
    if (!NT_SUCCESS(status)) {
        DLL0508_DBG(("Dll0508Filter: WdfDeviceCreate failed 0x%x\n", status));
        return status;
    }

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

#if DLL0508_ENABLE_PROBE
    {
        PDLL0508_FILTER_CONTEXT ctx = FilterGetData(device);

        ctx->DeviceHandle = device;
        ctx->ProbeArmed = probeArmed;
        KeInitializeEvent(&ctx->ProbeEvent, SynchronizationEvent, FALSE);
        KeInitializeDpc(&ctx->ProbeDpc,
                        Dll0508Filter_ProbeDpcRoutine,
                        ctx);
        if (probeArmed) {
            WDF_WORKITEM_CONFIG workConfig;
            WDF_OBJECT_ATTRIBUTES workAttributes;

            WDF_WORKITEM_CONFIG_INIT(&workConfig,
                                     Dll0508Filter_EvtProbeWorkItem);
            /* The probe blocks for seconds (sends + reply waits); do not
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
            } else {
                /* Probe is optional diagnostics; never fail AddDevice. */
                DLL0508_DBG(("Dll0508Filter: probe workitem failed 0x%x\n",
                             status));
                status = STATUS_SUCCESS;
                ctx->ProbeWorkItem = NULL;
                ctx->ProbeArmed = FALSE;
            }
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
#if DLL0508_ENABLE_PROBE
        /* Stack is connected (i8042prt sends this after CONNECT):
         * run the one-time identification probe from a work item. Only
         * when the one-shot registry arm was present and cleared in
         * EvtDeviceAdd; otherwise this build behaves like observe-only. */
        if (ctx->ProbeArmed &&
            ctx->ProbeWorkItem != NULL &&
            InterlockedCompareExchange(&ctx->ProbeStarted, 1, 0) == 0) {
            ctx->ProbeArmed = FALSE;
            WdfWorkItemEnqueue(ctx->ProbeWorkItem);
        }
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
    UNREFERENCED_PARAMETER(MouseState);
    UNREFERENCED_PARAMETER(ResetSubState);

    /* Observe: stash the byte. Runs at the mouse ISR's IRQL, so only
     * interlocked scalar ops and preallocated memory are used here. */
    if (DataByte != NULL) {
        LONG index = InterlockedIncrement(&ctx->RingWrite) - 1;
        ctx->Ring[index & (LONG)DLL0508_RING_MASK] = *DataByte;
        InterlockedIncrement(&ctx->ObservedBytes);
    }

#if DLL0508_ENABLE_PROBE
    /* Probe reply collection (Phase 2a): while the probe thread expects
     * replies, capture data bytes and swallow them so i8042prt does not
     * assemble them into mouse packets. 0xFA (command ACK) and 0xFE
     * (RESEND) are command-protocol bytes, never valid E6/E7/EC report
     * bytes, so they are swallowed without counting toward the reply. */
    if (ctx->ProbeState == 1 && DataByte != NULL) {
        UCHAR probeByte = *DataByte;
        if (probeByte == 0xFA || probeByte == 0xFE) {
            *ContinueProcessing = FALSE;
            return TRUE;
        }
        {
            LONG probeIndex = InterlockedIncrement(&ctx->ProbeReceived) - 1;
            if (probeIndex < 3) {
                ctx->ProbeReply[probeIndex] = probeByte;
            }
            if (probeIndex + 1 == ctx->ProbeExpected) {
                /* KeSetEvent is DISPATCH_LEVEL-max; the ISR hook runs at
                 * DIRQL. Queue the DPC (legal at DIRQL) to signal. Exact
                 * match only: extra bytes must not queue a stale signal
                 * for the next probe entry. */
                (void)KeInsertQueueDpc(&ctx->ProbeDpc, NULL, NULL);
            }
            *ContinueProcessing = FALSE;
            return TRUE;
        }
    }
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
     * Transform path (gated OFF until Phase 2b mode-init exists).
     *
     * TransformActive is never set by the probe: the probe only leaves
     * the device in stock PS/2 mode, so its 3-byte packets must keep
     * flowing to i8042prt untouched. Only future code that has actually
     * put the device into an ALPS mode with a decoder may set this flag.
     *
     * Reporting contract: fill *CurrentInput, call QueueMousePacket
     * with the saved CallContext, then set *ContinueProcessing=FALSE
     * so i8042prt does not also parse the byte as a PS/2 packet.
     * Probing (Phase 2) must complete with transform disabled: command
     * responses also arrive as data bytes, and consuming them here
     * would corrupt the probe.
     */
    if (ctx->TransformActive &&
        alps_proto_has_decoder(ctx->Proto) &&
        DataByte != NULL &&
        CurrentInput != NULL && ctx->QueueMousePacket != NULL) {
        alps_packet_t pkt;
        USHORT flags = 0;

        ctx->Packet[ctx->PacketLen++] = *DataByte;
        if (ctx->PacketLen == sizeof(ctx->Packet)) {
            if (alps_decode(ctx->Proto, ctx->Packet,
                            sizeof(ctx->Packet), &pkt) &&
                pkt.kind == ALPS_PACKET_POSITION) {
#if DLL0508_EMIT_ABSOLUTE
                uint32_t xMax = alps_proto_range[ctx->Proto].x_max;
                uint32_t yMax = alps_proto_range[ctx->Proto].y_max;
                if (xMax != 0 && yMax != 0) {
                    /* Microsoft absolute scaling: value * 0xFFFF / max.
                     * Y is inverted: ALPS y grows downward from the pad
                     * top; absolute mouse coords grow upward from the
                     * bottom-left. Validate on hardware before using. */
                    CurrentInput->LastX =
                        (LONG)((pkt.x * 0xFFFFu) / xMax);
                    CurrentInput->LastY =
                        (LONG)(((yMax -
                                 (pkt.y <= yMax ? pkt.y : yMax)) *
                                0xFFFFu) / yMax);
                    flags = MOUSE_MOVE_ABSOLUTE;
                } else {
                    CurrentInput->LastX = 0;
                    CurrentInput->LastY = 0;
                    flags = MOUSE_MOVE_RELATIVE;
                }
#else
                /* Relative deltas. Y inverted for the same reason as
                 * above (ALPS y down vs. mouse motion y up). */
                if (ctx->PositionValid) {
                    CurrentInput->LastX = (LONG)pkt.x - ctx->PrevX;
                    CurrentInput->LastY = ctx->PrevY - (LONG)pkt.y;
                } else {
                    CurrentInput->LastX = 0;
                    CurrentInput->LastY = 0;
                }
                flags = MOUSE_MOVE_RELATIVE;
#endif
                {
                    UCHAR buttons = (UCHAR)(
                        (pkt.button_left ? 0x01 : 0) |
                        (pkt.button_right ? 0x02 : 0) |
                        (pkt.button_middle ? 0x04 : 0));
                    UCHAR changed = (UCHAR)(buttons ^ ctx->PrevButtons);
                    USHORT buttonFlags = 0;

                    if (changed & 0x01) {
                        buttonFlags |= (buttons & 0x01)
                            ? MOUSE_LEFT_BUTTON_DOWN : MOUSE_LEFT_BUTTON_UP;
                    }
                    if (changed & 0x02) {
                        buttonFlags |= (buttons & 0x02)
                            ? MOUSE_RIGHT_BUTTON_DOWN : MOUSE_RIGHT_BUTTON_UP;
                    }
                    if (changed & 0x04) {
                        buttonFlags |= (buttons & 0x04)
                            ? MOUSE_MIDDLE_BUTTON_DOWN : MOUSE_MIDDLE_BUTTON_UP;
                    }
                    CurrentInput->Flags = flags;
                    CurrentInput->ButtonFlags = buttonFlags;
                    CurrentInput->ButtonData = 0;
                    CurrentInput->RawButtons = 0;
                    CurrentInput->ExtraInformation = 0;
                    ctx->PrevButtons = buttons;
                    ctx->PrevX = (LONG)pkt.x;
                    ctx->PrevY = (LONG)pkt.y;
                    ctx->PositionValid = TRUE;
                }
                ctx->QueueMousePacket(ctx->CallContext);
                ctx->PacketLen = 0;
                *ContinueProcessing = FALSE;
                return TRUE;
            }
            /* Resync: drop the oldest byte and retry on the next bytes.
             * The dropped byte is not passed to i8042prt; in transform
             * mode the device emits only ALPS packets, so no stock
             * packet state is disturbed. */
            ctx->Packet[0] = ctx->Packet[1];
            ctx->Packet[1] = ctx->Packet[2];
            ctx->Packet[2] = ctx->Packet[3];
            ctx->Packet[3] = ctx->Packet[4];
            ctx->Packet[4] = ctx->Packet[5];
            ctx->PacketLen = 5;
            *ContinueProcessing = FALSE;
            return TRUE;
        }
        /* Partial packet: swallow the byte while assembling. */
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

#if DLL0508_ENABLE_PROBE
/*
 * Phase 2a identification probe (docs/PHASE2.md).
 *
 * Sequence (vendor queue entries, DAT_00082af0 table):
 *   F5 (disable), E6 E6 E9 -> 3 reply bytes (E6 report),
 *   E7 E7 E7 E9 -> 3 (E7 signature), EC EC EC E9 -> 3 (EC report),
 *   EA (exit command mode / stream), F4 (enable, always).
 * Replies are collected by the ISR hook (ProbeState == 1). The device
 * is disabled during probing so no motion packets interleave. Any
 * failure still re-enables the device with F4 below.
 */

static VOID
Dll0508Filter_ProbeDpcRoutine(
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
        (void)KeSetEvent(&ctx->ProbeEvent, IO_NO_INCREMENT, FALSE);
    }
}

static NTSTATUS
Dll0508Filter_SendByteSync(
    _In_ PDLL0508_FILTER_CONTEXT Ctx,
    _In_ UCHAR Command
    )
{
    UCHAR buffer[1] = { Command };
    WDF_MEMORY_DESCRIPTOR descriptor;
    WDFIOTARGET target = WdfDeviceGetIoTarget(Ctx->DeviceHandle);

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&descriptor, buffer, sizeof(buffer));
    /* NOT the "Others" variant: that maps to Other.Argument1, a
     * different IRP union offset than DeviceIoControl.Type3InputBuffer
     * which i8042prt reads. The standard internal-ioctl synchronous
     * send sets Type3InputBuffer + InputBufferLength correctly. */
    return WdfIoTargetSendInternalIoctlSynchronously(
        target,
        NULL,
        IOCTL_INTERNAL_I8042_MOUSE_WRITE_BUFFER,
        &descriptor,
        NULL,
        NULL,
        NULL);
}

static BOOLEAN
Dll0508Filter_ProbeEntry(
    _In_ PDLL0508_FILTER_CONTEXT Ctx,
    _In_reads_(CommandCount) const UCHAR *Commands,
    _In_ ULONG CommandCount,
    _In_ LONG ExpectedReplies,
    _Out_ UCHAR Replies[3]
    )
{
    LARGE_INTEGER timeout;
    NTSTATUS status;
    ULONG i;

    KeClearEvent(&Ctx->ProbeEvent);
    InterlockedExchange(&Ctx->ProbeReceived, 0);
    Ctx->ProbeExpected = ExpectedReplies;
    InterlockedExchange(&Ctx->ProbeState, 1);

    for (i = 0; i < CommandCount; i++) {
        status = Dll0508Filter_SendByteSync(Ctx, Commands[i]);
        if (!NT_SUCCESS(status)) {
            InterlockedExchange(&Ctx->ProbeState, 0);
            DLL0508_DBG(("Dll0508Filter: probe send %02x failed 0x%x\n",
                         Commands[i], status));
            return FALSE;
        }
    }
    if (ExpectedReplies <= 0) {
        InterlockedExchange(&Ctx->ProbeState, 0);
        return TRUE;
    }
    timeout.QuadPart = -500LL * 10000; /* 500 ms */
    status = KeWaitForSingleObject(&Ctx->ProbeEvent,
                                   Executive,
                                   KernelMode,
                                   FALSE,
                                   &timeout);
    InterlockedExchange(&Ctx->ProbeState, 0);
    if (!NT_SUCCESS(status) || Ctx->ProbeReceived < ExpectedReplies) {
        return FALSE;
    }
    RtlCopyMemory(Replies, Ctx->ProbeReply, 3);
    return TRUE;
}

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
     * This deliberately avoids the device instance-ID/PDO path the
     * pre-fix probe used: no DeviceInit access after create, no
     * IoGetDevicePropertyData, no hand-built Enum path. Best-effort:
     * failures only affect diagnostics, never probe control flow.
     */
    WDFKEY key = NULL;
    UNICODE_STRING name;
    NTSTATUS status;
    ULONG lengthChars = 0;

    status = WdfDriverOpenParametersRegistryKey(
        WdfDeviceGetDriver(Ctx->DeviceHandle),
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

static VOID
Dll0508Filter_ProbeStage(
    _In_ PDLL0508_FILTER_CONTEXT Ctx,
    _In_ PCWSTR Stage,
    _In_ NTSTATUS Status
    )
{
    WCHAR statusText[16];

    Dll0508Filter_CopyWide(statusText, ARRAYSIZE(statusText), L"00000000");
    {
        static const WCHAR hexDigits[] = L"0123456789abcdef";
        ULONG value = (ULONG)Status;
        int i;
        for (i = 7; i >= 0; i--) {
            statusText[7 - i] = hexDigits[(value >> (i * 4)) & 0xF];
            /* note: fills from most-significant nibble */
        }
        statusText[8] = L'\0';
    }
    (void)Dll0508Filter_ProbeWriteValue(Ctx, L"Dll0508ProbeStage", Stage);
    (void)Dll0508Filter_ProbeWriteValue(Ctx, L"Dll0508ProbeStatus", statusText);
}

VOID
Dll0508Filter_EvtProbeWorkItem(
    _In_ WDFWORKITEM WorkItem
    )
{
    static const UCHAR e6Probe[] = { 0xE6, 0xE6, 0xE9 };
    static const UCHAR e7Probe[] = { 0xE7, 0xE7, 0xE7, 0xE9 };
    static const UCHAR ecProbe[] = { 0xEC, 0xEC, 0xEC, 0xE9 };
    PDLL0508_FILTER_CONTEXT ctx = ProbeGetData(WorkItem)->Ctx;
    WCHAR classText[16];
    WCHAR hexText[8];
    BOOLEAN anyOk = FALSE;
    alps_proto_t proto;

    DLL0508_DBG(("Dll0508Filter: probe start\n"));
    Dll0508Filter_ProbeStage(ctx, L"workitem-enter", STATUS_SUCCESS);
    /* Let i8042prt finish its own reset/enable sequencing first. */
    {
        LARGE_INTEGER settleDelay;
        settleDelay.QuadPart = -100LL * 10000; /* 100 ms */
        (void)KeDelayExecutionThread(KernelMode, FALSE, &settleDelay);
    }
    {
        NTSTATUS f5Status = Dll0508Filter_SendByteSync(ctx, 0xF5);
        Dll0508Filter_ProbeStage(ctx, L"after-f5", f5Status);
        if (NT_SUCCESS(f5Status)) {
            ctx->ProbeE6Ok = Dll0508Filter_ProbeEntry(ctx,
                                                      e6Probe,
                                                      ARRAYSIZE(e6Probe),
                                                      3,
                                                      ctx->ProbeE6);
            Dll0508Filter_ProbeStage(ctx, L"after-e6",
                                     ctx->ProbeE6Ok ? STATUS_SUCCESS
                                                    : STATUS_UNSUCCESSFUL);
            ctx->ProbeE7Ok = Dll0508Filter_ProbeEntry(ctx,
                                                      e7Probe,
                                                      ARRAYSIZE(e7Probe),
                                                      3,
                                                      ctx->ProbeE7);
            Dll0508Filter_ProbeStage(ctx, L"after-e7",
                                     ctx->ProbeE7Ok ? STATUS_SUCCESS
                                                    : STATUS_UNSUCCESSFUL);
            ctx->ProbeECOk = Dll0508Filter_ProbeEntry(ctx,
                                                      ecProbe,
                                                      ARRAYSIZE(ecProbe),
                                                      3,
                                                      ctx->ProbeEC);
            Dll0508Filter_ProbeStage(ctx, L"after-ec",
                                     ctx->ProbeECOk ? STATUS_SUCCESS
                                                    : STATUS_UNSUCCESSFUL);
            (void)Dll0508Filter_SendByteSync(ctx, 0xEA);
            anyOk = ctx->ProbeE6Ok || ctx->ProbeE7Ok || ctx->ProbeECOk;
        }
    }
    Dll0508Filter_ProbeStage(ctx, L"before-f4", STATUS_SUCCESS);
    /* Always re-enable the device, even if probing failed midway. */
    (void)Dll0508Filter_SendByteSync(ctx, 0xF4);

    proto = alps_classify(ctx->ProbeE7Ok ? ctx->ProbeE7 : NULL,
                          ctx->ProbeECOk ? ctx->ProbeEC : NULL);
    ctx->Proto = proto;
    InterlockedExchange(&ctx->ProbeState, anyOk ? 2 : 3);
    Dll0508Filter_ProbeStage(ctx, L"done", STATUS_SUCCESS);

    DLL0508_DBG(("Dll0508Filter: probe E6ok=%d %02x %02x %02x | "
                 "E7ok=%d %02x %02x %02x | ECok=%d %02x %02x %02x | proto=%d\n",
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

    /* Best-effort registry record (readable without a debugger). */
    Dll0508Filter_Hex3(ctx->ProbeE6, hexText, ARRAYSIZE(hexText));
    (void)Dll0508Filter_ProbeWriteValue(ctx, L"Dll0508ProbeE6", hexText);
    Dll0508Filter_Hex3(ctx->ProbeE7, hexText, ARRAYSIZE(hexText));
    (void)Dll0508Filter_ProbeWriteValue(ctx, L"Dll0508ProbeE7", hexText);
    Dll0508Filter_Hex3(ctx->ProbeEC, hexText, ARRAYSIZE(hexText));
    (void)Dll0508Filter_ProbeWriteValue(ctx, L"Dll0508ProbeEC", hexText);
    (void)Dll0508Filter_ProbeWriteValue(ctx, L"Dll0508ProbeClass", classText);
    (void)Dll0508Filter_ProbeWriteValue(ctx,
                                        L"Dll0508ProbeResult",
                                        anyOk ? L"ok" : L"no-reply");
    (void)Dll0508Filter_ProbeWriteValue(ctx,
                                        L"Dll0508ProbeE6Valid",
                                        (ctx->ProbeE6Ok &&
                                         alps_is_alps_e6(ctx->ProbeE6)) ? L"1" : L"0");
}
#endif /* DLL0508_ENABLE_PROBE */
