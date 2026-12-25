/*
 * alps_core.h - portable pointer, tap and scroll decisions for ALPS v3 pads.
 *
 * Clean-room C99 logic shared by the Windows KMDF filter and user-mode tests.
 * No WDK, kernel, or OS headers; time is supplied by the caller in 100 ns
 * ticks (the same unit as KeQueryInterruptTime) and output is an event stream.
 *
 * M2 of docs/PARITY-PLAN.md: extract decisions out of the ISR/service path
 * so they can be tested with recorded packet streams. Vendor-aligned knobs
 * (docs/REA-VENDOR-RE.md 6.0/6.5/6.6) are optional and default to the
 * current driver's behaviour unless explicitly enabled.
 */
#ifndef ALPS_CORE_H
#define ALPS_CORE_H

#include "alps_decoder.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Values match the Win32 MOUSE_* button-flag bits so the Windows front-end
 * can pass them straight into MOUSE_INPUT_DATA.ButtonFlags. Linux front-ends
 * map them to input_report_key / input_report_rel. */
#define ALPS_EVT_LEFT_DOWN      0x0001u
#define ALPS_EVT_LEFT_UP        0x0002u
#define ALPS_EVT_RIGHT_DOWN     0x0004u
#define ALPS_EVT_RIGHT_UP       0x0008u
#define ALPS_EVT_MIDDLE_DOWN    0x0010u
#define ALPS_EVT_MIDDLE_UP      0x0020u
#define ALPS_EVT_WHEEL          0x0400u
#define ALPS_EVT_HWHEEL         0x0800u

typedef enum {
    ALPS_CORE_EVT_BUTTON = 0,   /* button_flags: down/up bits */
    ALPS_CORE_EVT_MOVE,         /* dx, dy (relative pointer counts) */
    ALPS_CORE_EVT_WHEEL,        /* data: signed wheel notches (+ = up) */
    ALPS_CORE_EVT_HWHEEL,       /* data: signed horizontal notches */
    ALPS_CORE_EVT_ZOOM          /* data: signed pinch zoom steps (+ = spread) */
} alps_core_event_kind_t;

typedef struct {
    alps_core_event_kind_t kind;
    uint16_t button_flags;
    int32_t dx;
    int32_t dy;
    int32_t data;               /* wheel notches (1 notch = 120 WHEEL_DELTA) */
} alps_core_event_t;

typedef void (*alps_core_emit_fn)(void *user, const alps_core_event_t *ev);

typedef struct {
    /* Existing driver tunables (service Parameters key). */
    uint32_t pointer_speed;         /* % of raw counts, default 25 */
    uint32_t pointer_accel;         /* % ramp toward 100%, default 40 */
    uint32_t pointer_accel_range;   /* raw counts per packet, default 24 */
    uint32_t scroll_step;           /* raw counts per wheel notch, default 80 */
    uint32_t scroll_flags;          /* bit0 invert V, bit1 invert H */
    uint32_t tap_enabled;
    uint32_t tap_move_max;          /* raw counts, default 30 */
    uint32_t tap_time_ms;           /* default 250 */
    uint32_t tap_lockout_ms;        /* default 60 */
    uint32_t max_tap_fingers;       /* 3 legacy; 2 in vendor mode (3Press owns middle) */

    /* Optional vendor-aligned parity knobs (0 = legacy behaviour).
     * Defaults below are the live DLL0508 registry values from oem4.inf. */
    uint32_t min_contact_z;         /* vendor pressure units ((p5&0x3f)*2) */
    uint32_t scroll_decide_threshold; /* ScrollDecideThreshold_X/Y = 35 */
    uint32_t scroll_cancel_angle_deg; /* ScrollCancelAngle_X/Y = 30 */
    uint32_t scroll_cell_v;         /* Scroll_V_CellSize = 75 */
    uint32_t scroll_cell_h;         /* Scroll_H_CellSize = 100 */
    uint32_t scroll_lock_ms;        /* ScrollLock_Period = 100 */
    uint32_t jump_init_threshold;   /* JF_InitThreshold (raw-count units) */

    /* M6 gestures enabled in Dell's settings on this machine
     * (3-finger flick, 3-finger press, pinch). Off by default. */
    uint32_t enable_three_press;    /* 3-finger stationary press -> middle click */
    uint32_t enable_three_flick;    /* 3-finger fast swipe -> wheel burst */
    uint32_t enable_pinch;          /* 2-finger spread/pinch -> zoom steps */
    uint32_t three_press_ms;        /* vendor MT_3Press_thresh_pcount ~= 300 ms */
    uint32_t three_press_max_ms;    /* upper bound; longer = palm, not 3Press */
    uint32_t flick_min_move;        /* raw counts to arm a 3-finger flick */
    uint32_t flick_max_ms;          /* max contact duration for a flick */
    uint32_t pinch_threshold;       /* bitmap units per zoom step */

    /* Vendor mode (set by alps_core_config_vendor_defaults): a contact that
     * reached 3 fingers never moves the pointer or scrolls until lift, and
     * 3-finger contacts are always consumed by the gesture code. Legacy
     * (config_init) keeps its previous 3-finger scroll behaviour. */
    uint32_t three_finger_no_scroll;
} alps_core_config_t;

typedef struct {
    int32_t prev_x;
    int32_t prev_y;
    uint8_t prev_buttons;       /* bit0=left, bit1=right, bit2=middle */
    uint32_t position_valid;

    int32_t move_accum_x;
    int32_t move_accum_y;

    uint32_t touch_active;
    uint32_t touch_max_fingers;
    int32_t touch_start_x;
    int32_t touch_start_y;
    uint64_t touch_start_ticks;
    uint32_t touch_moved;
    uint32_t touch_expired;
    uint32_t touch_button_seen;
    uint32_t touch_tap_blocked;
    uint32_t touch_x_map;       /* last finger map of this contact, 0 = none yet */
    uint32_t touch_y_map;
    int32_t touch_x_shift;      /* cells the whole map moved during this contact */
    int32_t touch_y_shift;
    uint64_t tap_lockout_ticks;
    uint32_t contact_latched;   /* pressure hysteresis: contact continues while z >= min/2 */

    uint32_t finger_count;
    uint32_t scroll_active;
    int32_t scroll_last_x;
    int32_t scroll_last_y;
    int32_t scroll_accum_x;
    int32_t scroll_accum_y;

    /* Vendor scroll state (used when parity knobs are enabled). */
    int32_t scroll_axis;        /* 0 undecided, 1 vertical, 2 horizontal */
    int32_t scroll_anchor_x;
    int32_t scroll_anchor_y;
    uint64_t scroll_lock_until;
    int32_t wheel_events;       /* LONG-compatible for InterlockedIncrement */

    /* M6 gesture state. */
    uint32_t three_press_down;
    uint32_t three_press_fired; /* at most one 3Press per continuous contact */
    uint32_t palm_active;       /* sustained wide contact suppresses M6/taps */
    uint64_t wide_start_ticks;  /* when current wide contact began */
    uint64_t three_press_lockout_ticks;
    uint32_t gesture_active;
    uint32_t gesture_fingers;
    int32_t gesture_start_x;
    int32_t gesture_start_y;
    uint64_t gesture_start_ticks;
    int32_t pinch_last_dist;
    int32_t pinch_accum;
} alps_core_state_t;

void alps_core_config_init(alps_core_config_t *cfg);
void alps_core_config_vendor_defaults(alps_core_config_t *cfg);
void alps_core_state_init(alps_core_state_t *st);

/* Process one decoded position/bitmap packet pair.
 * pkt: position packet (must be ALPS_PACKET_POSITION; caller handles bitmap
 *      and passes its finger count in `fingers`, 0 when none).
 * now_ticks: monotonically increasing 100 ns tick count.
 * emit/user: event sink (must not be NULL). */
void alps_core_process_packet(alps_core_state_t *st,
                              const alps_core_config_t *cfg,
                              const alps_packet_t *pkt,
                              uint32_t fingers,
                              uint64_t now_ticks,
                              alps_core_emit_fn emit,
                              void *user);

/* Full packet pair: position + optional bitmap (x_map/y_map, 0 if none).
 * Enables semi-MT pinch recognition in addition to everything in
 * alps_core_process_packet. */
void alps_core_process_pair(alps_core_state_t *st,
                            const alps_core_config_t *cfg,
                            const alps_packet_t *pos,
                            uint32_t fingers,
                            const alps_packet_t *bitmap,
                            uint64_t now_ticks,
                            alps_core_emit_fn emit,
                            void *user);

/* Reset transient touch/scroll state on lift or power transition. */
void alps_core_reset_transient(alps_core_state_t *st);

#ifdef __cplusplus
}
#endif

#endif /* ALPS_CORE_H */
