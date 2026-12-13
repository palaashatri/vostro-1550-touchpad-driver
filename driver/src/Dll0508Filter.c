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
 */
#include "Dll0508Filter.h"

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

    UNREFERENCED_PARAMETER(Driver);
    PAGED_CODE();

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
    }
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
     * Transform path (inert by default): consume complete ALPS packets
     * only when probing has selected a protocol (ctx->Proto). Until the
     * probing/mode-init phase lands, Proto stays UNKNOWN and control
     * always falls through to normal i8042prt processing below.
     *
     * Reporting contract: fill *CurrentInput, call QueueMousePacket
     * with the saved CallContext, then set *ContinueProcessing=FALSE
     * so i8042prt does not also parse the byte as a PS/2 packet.
     * Probing (Phase 2) must complete with transform disabled: command
     * responses also arrive as data bytes, and consuming them here
     * would corrupt the probe.
     */
    if (ctx->Proto != ALPS_PROTO_UNKNOWN &&
        ctx->Proto <= ALPS_PROTO_V8 && DataByte != NULL &&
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
