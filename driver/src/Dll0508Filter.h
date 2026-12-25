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
 * commands when the one-shot `ProbeOnConnect` arm value is present and is
 * cleared BEFORE any command is sent (see docs/PHASE2.md and
 * tools/probe-run.ps1). A gesture build (DLL0508_ENABLE_TRANSFORM) uses the
 * public Linux ALPS v3 "Pinnacle" enable sequence to put the pad into
 * 6-byte absolute mode, then decodes position/bitmap packets in the ISR and
 * synthesizes relative motion plus two-finger wheel events.
 */
#ifndef DLL0508_FILTER_H
#define DLL0508_FILTER_H

#include <ntddk.h>
#include <kbdmou.h>
#include <ntddmou.h>
#include <ntdd8042.h>
#include <wdf.h>

#include "../shared/alps_decoder.h"
#include "../shared/alps_core.h"
#include "../shared/capture_ring.h"

/* Set to 1 only with a probed protocol; see docs/ARCHITECTURE.md. */
#ifndef DLL0508_ENABLE_TRANSFORM
#define DLL0508_ENABLE_TRANSFORM 0
#endif

/* The transform path reuses the probe workset (command capture, registry
 * diagnostics, write path), so it is not a standalone build. */
#if DLL0508_ENABLE_TRANSFORM && !DLL0508_ENABLE_PROBE
#error "DLL0508_ENABLE_TRANSFORM requires DLL0508_ENABLE_PROBE"
#endif

/* Emit MOUSE_MOVE_ABSOLUTE instead of relative deltas (transform only).
 * Axis orientation must be validated on real hardware before use. */
#ifndef DLL0508_EMIT_ABSOLUTE
#define DLL0508_EMIT_ABSOLUTE 0
#endif

/* Phase 2a probe: when the one-shot `ProbeOnConnect` DWORD is present
 * under the driver's service Parameters key, run E6/E7/EC identification
 * (F5 disable -> probes, then EA -> F4 enable unless the v3 gesture
 * init continues in command mode), capture reply bytes in the ISR hook,
 * classify, and write results to the same Parameters key
 * (Dll0508Probe* values) + DbgPrint. The arm is read, cleared, and
 * flushed in the bring-up work item BEFORE any command is sent (not in
 * EvtDeviceAdd: the install-time re-enumeration consumed it there), so
 * a probe bugcheck cannot boot-loop. Default OFF; the shipped observe
 * build has no probe code. See docs/PHASE2.md. */
#ifndef DLL0508_ENABLE_PROBE
#define DLL0508_ENABLE_PROBE 0
#endif

/* Capture-only build (M1 of docs/PARITY-PLAN.md): timestamped raw byte
 * log + read-only control-device IOCTL, with NO command-sending code.
 * Intended to be loaded below ApfiltrService to record what the pad sends
 * while the vendor driver runs. Mutually exclusive with probe/transform. */
#ifndef DLL0508_ENABLE_CAPTURE
#define DLL0508_ENABLE_CAPTURE 0
#endif
#if DLL0508_ENABLE_CAPTURE && (DLL0508_ENABLE_PROBE || DLL0508_ENABLE_TRANSFORM)
#error "DLL0508_ENABLE_CAPTURE must not include command-sending code"
#endif

#define DLL0508_READ_CAPTURE_IOCTL \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_READ_DATA)

#define DLL0508_RING_SIZE 4096u /* power of two */
#define DLL0508_RING_MASK (DLL0508_RING_SIZE - 1u)

/* Manual bring-up trigger (user-mode DeviceIoControl on the control
 * device \\.\Dll0508Bringup created in DriverEntry). Firing this -
 * never boot callbacks - enqueues the one-shot bring-up work item. The
 * script (tools/manual-bringup.ps1) sets ProbeOnConnect=1 first;
 * without the arm the work item is a no-op. */
#define DLL0508_TRIGGER_BRINGUP_IOCTL \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* Registry values (driver service Parameters key). */
#define DLL0508_ENABLE_TRANSFORM_VALUE L"EnableTransform"
#define DLL0508_TRANSFORM_STATUS_VALUE L"TransformStatus"
#define DLL0508_SCROLL_STEP_VALUE L"ScrollStep"
#define DLL0508_SCROLL_FLAGS_VALUE L"ScrollFlags"
#define DLL0508_POINTER_SPEED_VALUE L"PointerSpeed"
#define DLL0508_POINTER_ACCEL_VALUE L"PointerAccel"
#define DLL0508_TAP_ENABLED_VALUE L"TapEnabled"
#define DLL0508_TAP_MOVE_MAX_VALUE L"TapMoveMax"
#define DLL0508_TAP_TIME_MS_VALUE L"TapTimeMs"

/* Live tuning reload (control device \\.\Dll0508Bringup). Re-reads the
 * tunables above from the service Parameters key and applies them to the
 * live ISR state without re-running register init or moving the pad out
 * of its current mode. Used by the Touchpad Settings application. */
#define DLL0508_RELOAD_SETTINGS_IOCTL \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* TransformStatus is a boot-loop brake:
 *   0 = clean / init allowed
 *   1 = attempt in progress (or failed while the pad may be in absolute
 *       mode); next boot refuses to touch the pad
 *   2 = active; cleared by a clean D0Exit so the next boot re-initializes
 * A bugcheck skips D0Exit, leaving 1/2 behind and disabling the experiment
 * until the value is manually reset. */
#define DLL0508_STATUS_IDLE 0u
#define DLL0508_STATUS_ATTEMPT 1u
#define DLL0508_STATUS_ACTIVE 2u

#define DLL0508_DEFAULT_SCROLL_STEP 80L
#define DLL0508_DEFAULT_POINTER_SPEED 25L  /* % of raw counts (25 = /4) */
#define DLL0508_DEFAULT_POINTER_ACCEL 40L  /* % ramp toward 100% on fast moves */
#define DLL0508_DEFAULT_TAP_ENABLED 1L
#define DLL0508_DEFAULT_TAP_MOVE_MAX 30L   /* raw counts (~1.1 mm) */
#define DLL0508_DEFAULT_TAP_TIME_MS 250L
#define DLL0508_WHEEL_DELTA 120

/* Tunable clamps applied whenever settings are read (bring-up or live). */
#define DLL0508_MIN_SCROLL_STEP 5L
#define DLL0508_MAX_SCROLL_STEP 500L
#define DLL0508_MIN_POINTER_SPEED 5L
#define DLL0508_MAX_POINTER_SPEED 100L
#define DLL0508_MIN_POINTER_ACCEL 0L
#define DLL0508_MAX_POINTER_ACCEL 100L
/* Raw counts in one packet at which acceleration reaches its ceiling. */
#define DLL0508_POINTER_ACCEL_RANGE 24L
#define DLL0508_MIN_TAP_MOVE_MAX 5L
#define DLL0508_MAX_TAP_MOVE_MAX 200L
#define DLL0508_MIN_TAP_TIME_MS 100L
#define DLL0508_MAX_TAP_TIME_MS 600L
/* After a multi-finger contact ends (or a tap is emitted), ignore any
 * residual contact for this long so a staggered finger lift cannot
 * produce a second, lower-finger-count click. */
#define DLL0508_TAP_LOCKOUT_TICKS (60ULL * 10000ULL) /* 60 ms */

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
#if DLL0508_ENABLE_CAPTURE
    ULONGLONG RingTime[DLL0508_RING_SIZE]; /* 100 ns KeQueryInterruptTime */
    volatile LONG CaptureRead;             /* consumer cursor */
    volatile LONG RingLost;                /* bytes overwritten before read */
#endif

    /* Protocol selected by probing (Phase 2a) or future code.
     * ALPS_PROTO_UNKNOWN until then; transform also requires the runtime
     * TransformActive flag, so an unknown protocol can never be consumed. */
    alps_proto_t Proto;

#if DLL0508_ENABLE_PROBE || DLL0508_ENABLE_TRANSFORM
    /* Work item and command-capture state shared by the probe and the
     * v3 mode-init path. */
    WDFDEVICE DeviceHandle;
    WDFWORKITEM ProbeWorkItem;
    KEVENT CmdEvent;
    KDPC CmdDpc;
    volatile LONG CmdState;    /* 1 while a command transaction is active */
    volatile LONG CmdReceived; /* non-ACK bytes seen in this transaction */
    LONG CmdExpected;          /* number of data bytes expected (0 = none) */
    UCHAR CmdReply[8];
    BOOLEAN HookSeen;          /* IOCTL_INTERNAL_I8042_HOOK_MOUSE arrived */
    volatile LONG TotalAcks;   /* every 0xFA byte seen in the ISR hook */
    /* Bring-up serialization/attempt state is driver-wide (file-scope
     * globals in the .c), NOT per-device: PnP can recreate the device
     * object within one boot, and per-context flags reset with it
     * (observed live 2026-12-16: second incarnation braked against the
     * first incarnation's TransformStatus=1). */
#endif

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
    /* TRUE when the work item that should attempt bring-up exists. For a
     * probe-only build this also means the one-shot arm was consumed. For
     * a transform build it stays TRUE across D0 transitions so the attempt
     * can be repeated after resume. */
    BOOLEAN ProbeArmed;
#endif

/* Vendor-aligned tap/scroll/pointer parity knobs (docs/REA-VENDOR-RE.md
 * 6.0/6.5). The code is compiled in by DLL0508_ENABLE_VENDOR_PARITY, but
 * it is switched on at run time only by the registry value VendorParity=1.
 * Every switch below defaults to 0 (off) when its value is absent, because
 * the vendor tuning has not yet been compared with Dell's real output.
 * Vendor decoding of this pad's 6-byte packets is separate: it follows the
 * probed E7/EC signature. */
#ifndef DLL0508_ENABLE_VENDOR_PARITY
#define DLL0508_ENABLE_VENDOR_PARITY 1
#endif
#define DLL0508_VENDOR_PARITY_VALUE L"VendorParity"
#define DLL0508_ENABLE_THREE_PRESS_VALUE L"EnableThreePress"
#define DLL0508_ENABLE_THREE_FLICK_VALUE L"EnableThreeFlick"
#define DLL0508_ENABLE_PINCH_VALUE L"EnablePinch"

#define DLL0508_DEFAULT_VENDOR_PARITY 0L
#define DLL0508_DEFAULT_ENABLE_THREE_PRESS 0L
#define DLL0508_DEFAULT_ENABLE_THREE_FLICK 0L
#define DLL0508_DEFAULT_ENABLE_PINCH 0L

/* Vendor cell sizes and tap travel, scaled by the user's ScrollStep and
 * TapMoveMax sliders: cell = VENDOR * slider / DEFAULT (80 and 30 above). */
#define DLL0508_VENDOR_CELL_V 75u
#define DLL0508_VENDOR_CELL_H 100u
#define DLL0508_VENDOR_TAP_MOVE_MAX 120u

#if DLL0508_ENABLE_TRANSFORM
    /* Portable decision state (driver/shared/alps_core.c). */
    alps_core_state_t Core;

    /* ISR assembly/transform state. Touched only from the ISR hook,
     * which i8042prt serializes per mouse device, plus the work item
     * before TransformActive is set. */
    volatile LONG TransformActive;
    volatile LONG InitStarted; /* work item enqueued once per D0 */
    volatile LONG StopInit;    /* D0Exit asked the work item to stop */
    BOOLEAN TransformArmed;    /* this boot may attempt init */

    /* Live-tunable values (InterlockedExchange from the control-device
     * reload IOCTL; read as plain 32-bit aligned values by the ISR). */
    volatile LONG ScrollStep;   /* raw counts per wheel notch */
    volatile LONG ScrollFlags;  /* bit0 invert vertical, bit1 invert horizontal */
    volatile LONG PointerSpeed; /* % of raw counts for single-finger motion */
    volatile LONG PointerAccel; /* % acceleration ramp toward raw speed */
    volatile LONG TapMoveMax;   /* max raw counts of travel still counted as tap */
    volatile LONG TapTimeMs;    /* max contact duration still counted as tap */
    volatile LONG TapEnabled;   /* 1-finger tap left, 2-finger right, 3-finger middle */

    /* Vendor-parity switches (ApplyTuning reads them at PASSIVE_LEVEL; the
     * ISR path only reads these fields). 0 = off, the default. */
    volatile LONG VendorParity;
    volatile LONG EnableThreePress;
    volatile LONG EnableThreeFlick;
    volatile LONG EnablePinch;

    UCHAR Packet[6];
    ULONG PacketLen;
    LONG PrevX;
    LONG PrevY;
    UCHAR PrevButtons; /* bit0=left bit1=right bit2=middle */
    BOOLEAN PositionValid;

    /* Sub-count motion remainder so PointerSpeed doesn't lose slow motion. */
    LONG MoveAccumX;
    LONG MoveAccumY;

    /* Tap gesture tracking (single-, two-, three-finger tap). */
    BOOLEAN TouchActive;
    ULONG TouchMaxFingers;
    LONG TouchStartX;
    LONG TouchStartY;
    ULONGLONG TouchStartTicks;
    BOOLEAN TouchMoved;
    BOOLEAN TouchExpired;
    BOOLEAN TouchButtonSeen;
    BOOLEAN TouchTapBlocked;  /* contact began inside the post-gesture lockout */
    ULONGLONG TapLockoutTicks; /* KeQueryInterruptTime() deadline */

    /* A v3 position packet with byte4 bit6 set is followed by a bitmap
     * packet; buffer it so the bitmap's finger count applies to it. */
    BOOLEAN MultiPending;
    UCHAR MultiData[6];

    LONG FingerCount;
    BOOLEAN ScrollActive;
    LONG ScrollLastX;
    LONG ScrollLastY;
    LONG ScrollAccumX;
    LONG ScrollAccumY;

    volatile LONG ValidPackets;
    volatile LONG SyncErrors;
    volatile LONG WheelEvents;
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

EVT_WDF_DEVICE_D0_ENTRY Dll0508Filter_EvtDeviceD0Entry;
EVT_WDF_DEVICE_D0_EXIT Dll0508Filter_EvtDeviceD0Exit;
EVT_WDF_DEVICE_PREPARE_HARDWARE Dll0508Filter_EvtDevicePrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE Dll0508Filter_EvtDeviceReleaseHardware;
EVT_WDF_DEVICE_SURPRISE_REMOVAL Dll0508Filter_EvtDeviceSurpriseRemoval;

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
