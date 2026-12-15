/*
 * Dll0508Filter.h - open-source KMDF upper filter for the Dell Touchpad
 * (ACPI\DLL0508, Alps Electric, PS/2) on Dell Vostro 1550 systems.
 *
 * Position in stack (same as the vendor Apfiltr filter it replaces):
 *
 *     mouclass -> Dll0508Filter -> i8042prt -> ACPI(DLL0508)
 *
 * The filter hooks the two documented i8042prt extension points:
 *   IOCTL_INTERNAL_MOUSE_CONNECT       (kbdmou.h CONNECT_DATA)
 *   IOCTL_INTERNAL_I8042_HOOK_MOUSE    (ntdd8042.h INTERNAL_I8042_HOOK_MOUSE)
 *
 * Default build is OBSERVE-ONLY: every byte and packet is passed through
 * untouched; raw PS/2 bytes are copied to a ring buffer for offline
 * protocol work. A probe build (DLL0508_ENABLE_PROBE) sends identification
 * commands only when the one-shot `ProbeOnConnect` arm value is present
 * and is cleared BEFORE any command is sent (see docs/PHASE2.md and
 * tools/probe-run.ps1). Packet transformation is behind
 * DLL0508_ENABLE_TRANSFORM and stays inert until Phase 2b mode-init
 * exists; the probe alone never enables it.
 */
#ifndef DLL0508_FILTER_H
#define DLL0508_FILTER_H

#include <ntddk.h>
#include <kbdmou.h>
#include <ntddmou.h>
#include <ntdd8042.h>
#include <wdf.h>

#include "../shared/alps_decoder.h"

/* Set to 1 only with a probed protocol; see docs/ARCHITECTURE.md. */
#ifndef DLL0508_ENABLE_TRANSFORM
#define DLL0508_ENABLE_TRANSFORM 0
#endif

/* Emit MOUSE_MOVE_ABSOLUTE instead of relative deltas (transform only).
 * Axis orientation must be validated on real hardware before use. */
#ifndef DLL0508_EMIT_ABSOLUTE
#define DLL0508_EMIT_ABSOLUTE 0
#endif

/* Phase 2a probe: when the one-shot `ProbeOnConnect` DWORD is present
 * under the driver's service Parameters key, run E6/E7/EC identification
 * (F5 disable -> probes -> EA -> F4 enable), capture reply bytes in the
 * ISR hook, classify, and write results to the same Parameters key
 * (Dll0508Probe* values) + DbgPrint. The arm is cleared and flushed
 * before any command is sent, so a probe bugcheck cannot boot-loop.
 * Default OFF; the shipped build is observe-only. See docs/PHASE2.md. */
#ifndef DLL0508_ENABLE_PROBE
#define DLL0508_ENABLE_PROBE 0
#endif

#define DLL0508_RING_SIZE 4096u /* power of two */
#define DLL0508_RING_MASK (DLL0508_RING_SIZE - 1u)

#if DBG
#define DLL0508_DBG(_x_) DbgPrint _x_
#else
#define DLL0508_DBG(_x_)
#endif

typedef struct _DLL0508_FILTER_CONTEXT {
    /* Saved upper-hook state (from IOCTL_INTERNAL_I8042_HOOK_MOUSE). */
    PVOID UpperHookContext;
    PI8042_MOUSE_ISR UpperIsrHook;
    PI8042_ISR_WRITE_PORT IsrWritePort;
    PVOID CallContext;
    PI8042_QUEUE_PACKET QueueMousePacket;

    /* Saved mouclass connection (from IOCTL_INTERNAL_MOUSE_CONNECT). */
    CONNECT_DATA UpperConnectData;

    /* ISR-side observe ring (raw data bytes, newest overwrites oldest). */
    volatile LONG RingWrite;
    volatile LONG ObservedBytes;
    UCHAR Ring[DLL0508_RING_SIZE];

    /* Protocol selected by probing (Phase 2a) or future code.
     * ALPS_PROTO_UNKNOWN until then; transform also requires the runtime
     * TransformActive flag, so an unknown protocol can never be consumed. */
    alps_proto_t Proto;

#if DLL0508_ENABLE_PROBE
    /* Probe state (Phase 2a). ProbeState: 0 idle, 1 collecting replies
     * in the ISR hook, 2 done, 3 failed. Touched from ISR hook (collect)
     * and the probe work item (PASSIVE); counters are interlocked. */
    volatile LONG ProbeState;
    volatile LONG ProbeReceived;
    volatile LONG ProbeStarted;
    LONG ProbeExpected;
    KEVENT ProbeEvent;
    KDPC ProbeDpc;
    UCHAR ProbeReply[3];
    UCHAR ProbeE6[3];
    UCHAR ProbeE7[3];
    UCHAR ProbeEC[3];
    BOOLEAN ProbeE6Ok;
    BOOLEAN ProbeE7Ok;
    BOOLEAN ProbeECOk;
    /* TRUE only when the one-shot ProbeOnConnect registry arm was
     * present, cleared, and flushed during this EvtDeviceAdd. The work
     * item is created and enqueued only when this is TRUE, so a probe
     * bugcheck can never repeat on the next boot. */
    BOOLEAN ProbeArmed;
    WDFDEVICE DeviceHandle;
    WDFWORKITEM ProbeWorkItem;
#endif

#if DLL0508_ENABLE_TRANSFORM
    /* ISR assembly/transform state. Touched only from the ISR hook,
     * which i8042prt serializes per mouse device. */
    UCHAR Packet[6];
    ULONG PacketLen;
    LONG PrevX;
    LONG PrevY;
    UCHAR PrevButtons; /* bit0=left bit1=right bit2=middle */
    BOOLEAN PositionValid;
    /* Set only after Phase 2b mode-init has put the device into an
     * ALPS mode whose packets alps_decode() can parse. The probe alone
     * must never set this: it leaves the device in stock PS/2 mode. */
    BOOLEAN TransformActive;
#endif
} DLL0508_FILTER_CONTEXT, *PDLL0508_FILTER_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DLL0508_FILTER_CONTEXT, FilterGetData)

typedef struct _DLL0508_PROBE_WORK_CONTEXT {
    PDLL0508_FILTER_CONTEXT Ctx;
} DLL0508_PROBE_WORK_CONTEXT, *PDLL0508_PROBE_WORK_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DLL0508_PROBE_WORK_CONTEXT, ProbeGetData)

DRIVER_INITIALIZE DriverEntry;

EVT_WDF_DRIVER_DEVICE_ADD Dll0508Filter_EvtDeviceAdd;
EVT_WDF_IO_QUEUE_IO_INTERNAL_DEVICE_CONTROL
    Dll0508Filter_EvtIoInternalDeviceControl;

BOOLEAN Dll0508Filter_IsrHook(
    PVOID Context,
    PMOUSE_INPUT_DATA CurrentInput,
    POUTPUT_PACKET CurrentOutput,
    UCHAR StatusByte,
    PUCHAR DataByte,
    PBOOLEAN ContinueProcessing,
    PMOUSE_STATE MouseState,
    PMOUSE_RESET_SUBSTATE ResetSubState);

EVT_WDF_WORKITEM Dll0508Filter_EvtProbeWorkItem;

VOID Dll0508Filter_ServiceCallback(
    PDEVICE_OBJECT DeviceObject,
    PMOUSE_INPUT_DATA InputDataStart,
    PMOUSE_INPUT_DATA InputDataEnd,
    PULONG InputDataConsumed);

#endif /* DLL0508_FILTER_H */
