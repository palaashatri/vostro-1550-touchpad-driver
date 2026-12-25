/*
 * alps_core.c - portable pointer, tap and scroll decisions for ALPS v3 pads.
 * See alps_core.h and docs/PARITY-PLAN.md (M2).
 *
 * Runs at DIRQL in the driver: no memset, no libc, no floating point, no
 * registry or other PASSIVE_LEVEL calls.
 */
#include "alps_core.h"

#define TICKS_PER_MS 10000ULL
#define MAX_WHEEL_NOTCHES 273 /* 16-bit signed ButtonData / 120 */

static uint32_t abs_i32(int32_t v)
{
    return (v < 0) ? (uint32_t)(-(int64_t)v) : (uint32_t)v;
}

void alps_core_config_init(alps_core_config_t *cfg)
{
    if (!cfg) return;
    cfg->pointer_speed = 25;
    cfg->pointer_accel = 40;
    cfg->pointer_accel_range = 24;
    cfg->scroll_step = 80;
    cfg->scroll_flags = 0;
    cfg->tap_enabled = 1;
    cfg->tap_move_max = 30;
    cfg->tap_time_ms = 250;
    cfg->tap_lockout_ms = 60;
    cfg->max_tap_fingers = 3;

    /* Vendor parity knobs default off; set them to the live DLL0508 values
     * when enabling vendor-aligned behaviour. */
    cfg->min_contact_z = 0;
    cfg->scroll_decide_threshold = 0;
    cfg->scroll_cancel_angle_deg = 0;
    cfg->scroll_cell_v = 0;
    cfg->scroll_cell_h = 0;
    cfg->scroll_lock_ms = 0;
    cfg->jump_init_threshold = 0;

    /* M6 gestures are off; every field is set so no caller sees garbage. */
    cfg->enable_three_press = 0;
    cfg->enable_three_flick = 0;
    cfg->enable_pinch = 0;
    cfg->three_press_ms = 300;
    cfg->three_press_max_ms = 1500;
    cfg->flick_min_move = 50;
    cfg->flick_max_ms = 250;
    cfg->pinch_threshold = 4;
    cfg->three_finger_no_scroll = 0;
}

void alps_core_config_vendor_defaults(alps_core_config_t *cfg)
{
    if (!cfg) return;
    alps_core_config_init(cfg);
    /* pointer_speed stays at the config_init value (25). Review B9: raw 100%
     * was reported by the owner as far too fast, and Dell's
     * CursorSpeedScale_GP=100 is not known to mean raw counts. */
    cfg->min_contact_z = 30;          /* ZAdjust_ZThresh (vendor pressure scale) */
    cfg->scroll_decide_threshold = 35;/* ScrollDecideThreshold_X/Y */
    cfg->scroll_cancel_angle_deg = 30;/* ScrollCancelAngle_X/Y */
    cfg->scroll_cell_v = 75;          /* Scroll_V_CellSize */
    cfg->scroll_cell_h = 100;         /* Scroll_H_CellSize */
    cfg->scroll_lock_ms = 100;        /* ScrollLock_Period */

    /* 3-finger tap is a middle click (max 3 fingers). A contact that ever
     * reaches 4 fingers never taps (palm rule). */
    cfg->max_tap_fingers = 3;
    cfg->tap_move_max = 120;          /* Allowed_fingerMovement_forTap (0x78) */
    /* Once a contact reaches 3 fingers it never moves the pointer or scrolls
     * until lift, and 3-finger contacts are always owned by the gesture code. */
    cfg->three_finger_no_scroll = 1;

    /* M6 gestures stay off until the owner picks them (docs/PARITY-STATUS.md). */
    cfg->enable_three_press = 0;
    cfg->enable_three_flick = 0;
    cfg->enable_pinch = 0;
    cfg->three_press_ms = 300;        /* MT_3Press_thresh_pcount=30 @ ~100 Hz */
    cfg->three_press_max_ms = 1500;   /* reject long palm holds */
    cfg->flick_min_move = 50;         /* raw counts */
    cfg->flick_max_ms = 250;          /* MT_3Flick_* timing window */
    cfg->pinch_threshold = 4;         /* bitmap grid units per zoom step */
}

void alps_core_state_init(alps_core_state_t *st)
{
    if (!st) return;
    /* Zero-initialize every field without relying on memset (kernel-safe). */
    st->prev_x = 0;
    st->prev_y = 0;
    st->prev_buttons = 0;
    st->position_valid = 0;
    st->move_accum_x = 0;
    st->move_accum_y = 0;
    st->touch_active = 0;
    st->touch_max_fingers = 0;
    st->touch_start_x = 0;
    st->touch_start_y = 0;
    st->touch_start_ticks = 0;
    st->touch_moved = 0;
    st->touch_expired = 0;
    st->touch_button_seen = 0;
    st->touch_tap_blocked = 0;
    st->touch_x_map = 0;
    st->touch_y_map = 0;
    st->touch_x_shift = 0;
    st->touch_y_shift = 0;
    st->tap_lockout_ticks = 0;
    st->contact_latched = 0;
    st->finger_count = 0;
    st->scroll_active = 0;
    st->scroll_last_x = 0;
    st->scroll_last_y = 0;
    st->scroll_accum_x = 0;
    st->scroll_accum_y = 0;
    st->scroll_axis = 0;
    st->scroll_anchor_x = 0;
    st->scroll_anchor_y = 0;
    st->scroll_lock_until = 0;
    st->wheel_events = 0;
    st->three_press_down = 0;
    st->three_press_fired = 0;
    st->palm_active = 0;
    st->wide_start_ticks = 0;
    st->three_press_lockout_ticks = 0;
    st->gesture_active = 0;
    st->gesture_fingers = 0;
    st->gesture_start_x = 0;
    st->gesture_start_y = 0;
    st->gesture_start_ticks = 0;
    st->pinch_last_dist = 0;
    st->pinch_accum = 0;
}

void alps_core_reset_transient(alps_core_state_t *st)
{
    if (!st) return;
    st->position_valid = 0;
    st->move_accum_x = 0;
    st->move_accum_y = 0;
    st->touch_active = 0;
    st->touch_tap_blocked = 0;
    st->tap_lockout_ticks = 0;
    st->contact_latched = 0;
    st->scroll_active = 0;
    st->scroll_accum_x = 0;
    st->scroll_accum_y = 0;
    st->scroll_axis = 0;
    st->scroll_lock_until = 0;
    st->three_press_down = 0;
    st->three_press_fired = 0;
    st->palm_active = 0;
    st->wide_start_ticks = 0;
    st->three_press_lockout_ticks = 0;
    st->gesture_active = 0;
    st->pinch_last_dist = 0;
    st->pinch_accum = 0;
}

static void emit_button(alps_core_emit_fn emit, void *user, uint16_t flags)
{
    alps_core_event_t ev;
    if (!flags) return;
    ev.kind = ALPS_CORE_EVT_BUTTON;
    ev.button_flags = flags;
    ev.dx = ev.dy = ev.data = 0;
    emit(user, &ev);
}

static void emit_move(alps_core_emit_fn emit, void *user,
                      uint16_t button_flags, int32_t dx, int32_t dy)
{
    alps_core_event_t ev;
    ev.kind = ALPS_CORE_EVT_MOVE;
    ev.button_flags = button_flags;
    ev.dx = dx;
    ev.dy = dy;
    ev.data = 0;
    emit(user, &ev);
}

static void emit_wheel(alps_core_emit_fn emit, void *user, int horizontal,
                       int32_t notches, uint16_t button_flags)
{
    alps_core_event_t ev;
    if (notches > MAX_WHEEL_NOTCHES) notches = MAX_WHEEL_NOTCHES;
    if (notches < -MAX_WHEEL_NOTCHES) notches = -MAX_WHEEL_NOTCHES;
    if (!notches && !button_flags) return;
    ev.kind = horizontal ? ALPS_CORE_EVT_HWHEEL : ALPS_CORE_EVT_WHEEL;
    ev.button_flags = (uint16_t)(button_flags |
                                 (horizontal ? ALPS_EVT_HWHEEL : ALPS_EVT_WHEEL));
    ev.dx = ev.dy = 0;
    ev.data = notches;
    emit(user, &ev);
}

static uint32_t effective_speed(const alps_core_config_t *cfg,
                                int32_t dx, int32_t dy)
{
    uint32_t base = cfg->pointer_speed ? cfg->pointer_speed : 25u;
    uint32_t accel = cfg->pointer_accel;
    uint32_t range = cfg->pointer_accel_range ? cfg->pointer_accel_range : 24u;
    uint32_t mag, add_max, add;

    if (base >= 100u || accel == 0u) return base;
    mag = abs_i32(dx);
    if (abs_i32(dy) > mag) mag = abs_i32(dy);
    if (mag == 0u) return base;
    if (mag > range) mag = range;
    add_max = ((100u - base) * accel) / 100u;
    add = (add_max * mag) / range;
    return base + add;
}

static int32_t scale_delta(uint32_t speed_percent, int32_t delta,
                           int32_t *accum)
{
    int32_t total, out;
    if (speed_percent >= 100u) {
        *accum = 0;
        return delta;
    }
    /* Preserve the sub-count remainder faithfully for both signs. */
    total = *accum + delta * (int32_t)speed_percent;
    out = total / 100;
    *accum = total - out * 100;
    return out;
}

static uint16_t tap_click_flags(uint32_t fingers)
{
    if (fingers >= 3u) return (uint16_t)(ALPS_EVT_MIDDLE_DOWN | ALPS_EVT_MIDDLE_UP);
    if (fingers == 2u) return (uint16_t)(ALPS_EVT_RIGHT_DOWN | ALPS_EVT_RIGHT_UP);
    return (uint16_t)(ALPS_EVT_LEFT_DOWN | ALPS_EVT_LEFT_UP);
}

static int32_t map_span(uint32_t map)
{
    int lo = -1, hi = -1, i;
    for (i = 0; i < 16; i++) {
        if (map & (1u << i)) {
            if (lo < 0) lo = i;
            hi = i;
        }
    }
    return (lo < 0) ? 0 : (hi - lo);
}

/* Cells the whole finger map moved between two packets: both edges must move
 * the same way. A finger that lands late or lifts early moves only one edge,
 * so it counts as 0. */
static int32_t map_shift(uint32_t from, uint32_t to)
{
    int32_t lo_from = -1, hi_from = -1, lo_to = -1, hi_to = -1, lo, hi, i;
    for (i = 0; i < 16; i++) {
        if (from & (1u << i)) {
            if (lo_from < 0) lo_from = i;
            hi_from = i;
        }
        if (to & (1u << i)) {
            if (lo_to < 0) lo_to = i;
            hi_to = i;
        }
    }
    if (lo_from < 0 || lo_to < 0) return 0;
    lo = lo_to - lo_from;
    hi = hi_to - hi_from;
    if (lo > 0 && hi > 0) return (lo < hi) ? lo : hi;
    if (lo < 0 && hi < 0) return (lo > hi) ? lo : hi;
    return 0;
}

/* A contact whose finger map moved two cells is a swipe, not a tap. During a
 * fast swipe the pad can report z = 0 and repeat the last x and y, so the map
 * is then the only sign of movement. */
static void track_tap_map(alps_core_state_t *st, uint32_t x_map, uint32_t y_map)
{
    st->touch_x_shift += map_shift(st->touch_x_map, x_map);
    st->touch_y_shift += map_shift(st->touch_y_map, y_map);
    if (x_map) st->touch_x_map = x_map;
    if (y_map) st->touch_y_map = y_map;
    if (abs_i32(st->touch_x_shift) >= 2u || abs_i32(st->touch_y_shift) >= 2u)
        st->touch_moved = 1u;
}

static void emit_zoom(alps_core_emit_fn emit, void *user, int32_t steps)
{
    while (steps > 0) {
        alps_core_event_t ev;
        ev.kind = ALPS_CORE_EVT_ZOOM;
        ev.button_flags = 0;
        ev.dx = ev.dy = 0;
        ev.data = 1;
        emit(user, &ev);
        steps--;
    }
    while (steps < 0) {
        alps_core_event_t ev;
        ev.kind = ALPS_CORE_EVT_ZOOM;
        ev.button_flags = 0;
        ev.dx = ev.dy = 0;
        ev.data = -1;
        emit(user, &ev);
        steps++;
    }
}

/* Ends a 3-finger press or flick in progress: releases a held middle button
 * and clears the gesture. Returns 1 when a press was released. */
static uint32_t end_three_gesture(alps_core_state_t *st,
                                  alps_core_emit_fn emit, void *user,
                                  uint64_t now_ticks)
{
    uint32_t released = 0u;
    if (st->three_press_down) {
        alps_core_event_t ev;
        ev.kind = ALPS_CORE_EVT_BUTTON;
        ev.button_flags = ALPS_EVT_MIDDLE_UP;
        ev.dx = ev.dy = ev.data = 0;
        emit(user, &ev);
        st->three_press_down = 0u;
        st->three_press_lockout_ticks = now_ticks + 400u * TICKS_PER_MS;
        released = 1u;
    }
    st->gesture_active = 0u;
    st->gesture_fingers = 0;
    return released;
}

/* M6 gesture recognition: 3-finger press, 3-finger flick, semi-MT pinch.
 * Returns 1 when the packet is consumed by gesture/palm handling (the caller
 * must then not move the pointer, scroll or wheel for it), 0 otherwise.
 *
 * Palm rejection: a wide electrode-map span (>= 9 grid units) with 3+ fingers
 * that lasts 1.2 s latches palm_active until a full lift. A latched palm
 * consumes every contact packet, so it never moves, scrolls or clicks. */
static uint32_t core_gestures(alps_core_state_t *st,
                              const alps_core_config_t *cfg,
                              int32_t x, int32_t y, int32_t z, uint32_t contact,
                              uint32_t fingers, uint32_t x_map, uint32_t y_map,
                              uint64_t now_ticks,
                              alps_core_emit_fn emit, void *user)
{
    uint32_t press_ms, press_max_ms, flick_ms, move_max;
    uint32_t sx, sy, span;

    if (z == 0) {
        st->palm_active = 0u;
        st->wide_start_ticks = 0ULL;
    }
    if (x_map || y_map) {
        span = map_span(x_map);
        if ((uint32_t)map_span(y_map) > span) span = (uint32_t)map_span(y_map);
        /* A wide contact becomes a palm only if sustained > 1.2 s; short
         * wide contacts can be legitimate 3-finger gestures or a pinch. */
        if (span >= 9u && fingers >= 3u) {
            if (st->wide_start_ticks == 0ULL) st->wide_start_ticks = now_ticks;
            else if (now_ticks - st->wide_start_ticks >= 1200u * TICKS_PER_MS)
                st->palm_active = 1u;
        } else if (span < 9u) {
            st->wide_start_ticks = 0ULL;
        }
    }

    /* Pinch: two fingers only, zoom steps only. It never sets the 3-finger
     * gesture state and never returns early, so the rest of the packet is
     * still processed. */
    if (cfg->enable_pinch && !st->palm_active && contact &&
        fingers == 2u && (x_map || y_map)) {
        int32_t thr = (int32_t)(cfg->pinch_threshold ? cfg->pinch_threshold : 4u);
        span = map_span(x_map);
        if ((uint32_t)map_span(y_map) > span) span = (uint32_t)map_span(y_map);
        if (st->pinch_last_dist == 0) {
            st->pinch_last_dist = (int32_t)span;
            st->pinch_accum = 0;
        } else {
            int32_t delta = (int32_t)span - st->pinch_last_dist;
            int32_t steps = 0;
            st->pinch_last_dist = (int32_t)span;
            st->pinch_accum += delta;
            if (st->pinch_accum >= thr || st->pinch_accum <= -thr) {
                steps = st->pinch_accum / thr;
                if (steps == 0) steps = (st->pinch_accum > 0) ? 1 : -1;
                emit_zoom(emit, user, steps);
                st->pinch_accum -= steps * thr;
                st->touch_moved = 1u;
            }
        }
    }
    if (st->pinch_last_dist != 0 && (!contact || fingers != 2u)) {
        st->pinch_last_dist = 0;
        st->pinch_accum = 0;
    }

    press_ms = (cfg->three_press_ms ? cfg->three_press_ms : 300u) * TICKS_PER_MS;
    press_max_ms = (cfg->three_press_max_ms ? cfg->three_press_max_ms : 1500u) * TICKS_PER_MS;
    flick_ms = (cfg->flick_max_ms ? cfg->flick_max_ms : 250u) * TICKS_PER_MS;
    move_max = cfg->tap_move_max ? cfg->tap_move_max : 30u;

    /* A 3-finger contact that changes finger count ends its press. */
    if (contact && st->gesture_active && st->gesture_fingers >= 3u && fingers != 3u) {
        (void)end_three_gesture(st, emit, user, now_ticks);
        st->three_press_fired = 1u;
    }

    /* Palm latched: release any press, then consume the packet. */
    if (contact && st->palm_active) {
        if (st->gesture_active) {
            (void)end_three_gesture(st, emit, user, now_ticks);
            st->three_press_fired = 1u;
        }
        return 1u;
    }

    /* 4+ fingers: palm or multi-finger rest, never scroll or move. */
    if (contact && fingers >= 4u) return 1u;

    if (contact && fingers == 3u) {
        if (!cfg->enable_three_press && !cfg->enable_three_flick) {
            /* Vendor mode owns every 3-finger contact; legacy keeps its old
             * 3-finger scroll when no gesture is enabled. */
            return cfg->three_finger_no_scroll ? 1u : 0u;
        }
        if (!st->gesture_active) {
            if (st->three_press_fired) return 1u; /* after press: never scroll */
            st->gesture_active = 1u;
            st->gesture_fingers = fingers;
            st->gesture_start_x = x;
            st->gesture_start_y = y;
            st->gesture_start_ticks = now_ticks;
            st->three_press_down = 0u;
        }
        sx = abs_i32(x - st->gesture_start_x);
        sy = abs_i32(y - st->gesture_start_y);
        if (cfg->enable_three_press && !st->three_press_down &&
            !st->three_press_fired &&
            now_ticks - st->gesture_start_ticks >= press_ms &&
            now_ticks - st->gesture_start_ticks <= press_max_ms &&
            now_ticks >= st->three_press_lockout_ticks &&
            sx <= move_max * 2u && sy <= move_max * 2u) {
            alps_core_event_t ev;
            ev.kind = ALPS_CORE_EVT_BUTTON;
            ev.button_flags = ALPS_EVT_MIDDLE_DOWN;
            ev.dx = ev.dy = ev.data = 0;
            emit(user, &ev);
            st->three_press_down = 1u;
            st->three_press_fired = 1u;
            st->touch_moved = 1u; /* a fired press never also taps */
        }
        return 1u;
    }

    if (st->gesture_active && st->gesture_fingers >= 3u && !contact) {
        uint32_t suppress_tap = 0u;
        if (st->three_press_down) {
            (void)end_three_gesture(st, emit, user, now_ticks);
            suppress_tap = 1u;
        } else if (cfg->enable_three_flick &&
                   now_ticks - st->gesture_start_ticks <= flick_ms) {
            /* The lift packet itself reports x = y = 0, so measure the swipe
             * to the last contact position (prev_x/prev_y, not yet updated
             * for this packet). */
            int32_t dx = st->prev_x - st->gesture_start_x;
            int32_t dy = st->prev_y - st->gesture_start_y;
            uint32_t ax = abs_i32(dx), ay = abs_i32(dy);
            uint32_t min = (ax > ay) ? ay : ax;
            uint32_t maj = (ax > ay) ? ax : ay;
            int32_t notches;
            if (maj >= (cfg->flick_min_move ? cfg->flick_min_move : 50u) &&
                maj > 0u && min * 100u <= maj * 58u) {
                notches = (int32_t)(maj / 20u);
                if (notches < 1) notches = 1;
                if (notches > 6) notches = 6;
                if (ay >= ax) {
                    emit_wheel(emit, user, 0, (dy < 0) ? notches : -notches, 0);
                } else {
                    emit_wheel(emit, user, 1, (dx > 0) ? notches : -notches, 0);
                }
                st->wheel_events++;
                suppress_tap = 1u;
            }
        }
        st->gesture_active = 0u;
        st->gesture_fingers = 0;
        if (suppress_tap) st->touch_moved = 1u;
    }
    /* Every lift re-arms the press, also when the fingers left one by one and
     * the gesture had already ended before the lift. */
    if (!contact) st->three_press_fired = 0u;
    return 0u;
}

static void process_packet_impl(alps_core_state_t *st,
                                const alps_core_config_t *cfg,
                                const alps_packet_t *pkt,
                                uint32_t fingers,
                                uint32_t x_map, uint32_t y_map,
                                uint64_t now_ticks,
                                alps_core_emit_fn emit,
                                void *user)
{
    uint8_t buttons, changed;
    uint16_t button_flags = 0;
    uint32_t effective_fingers, contact, tap_pending = 0, tap_fingers = 0;
    uint32_t palm_before_lift, gesture_consumed, hold_pointer;
    uint64_t tap_time_ticks, tap_lockout_ticks;
    int32_t x, y, z;

    if (!st || !cfg || !pkt || !emit || pkt->kind != ALPS_PACKET_POSITION)
        return;

    x = (int32_t)pkt->x;
    y = (int32_t)pkt->y;
    z = (int32_t)pkt->z;
    buttons = (uint8_t)((pkt->button_left ? 1u : 0u) |
                        (pkt->button_right ? 2u : 0u) |
                        (pkt->button_middle ? 4u : 0u));
    changed = (uint8_t)(buttons ^ st->prev_buttons);
    if (changed & 1u) button_flags |= (buttons & 1u) ? ALPS_EVT_LEFT_DOWN : ALPS_EVT_LEFT_UP;
    if (changed & 2u) button_flags |= (buttons & 2u) ? ALPS_EVT_RIGHT_DOWN : ALPS_EVT_RIGHT_UP;
    if (changed & 4u) button_flags |= (buttons & 4u) ? ALPS_EVT_MIDDLE_DOWN : ALPS_EVT_MIDDLE_UP;
    emit_button(emit, user, button_flags);
    button_flags = 0;

    /* Review B1: z == 0 with x and y set is a glitch, not a lift (real lifts
     * report x = y = z = 0). It can last for many packets while the finger map
     * shows the fingers still on the pad. Physical buttons were handled above
     * and still cancel the contact's tap, as does a moving finger map; nothing
     * else changes, and prev_x/prev_y keep their last real position. */
    if (z == 0 && x != 0 && y != 0) {
        if (st->touch_active && buttons != 0u) st->touch_button_seen = 1u;
        if (st->touch_active) track_tap_map(st, x_map, y_map);
        /* A held 3-finger press ends when the finger count changes, as it does
         * with pressure. Only the button is released; the contact goes on. */
        if (st->three_press_down && fingers != 3u)
            (void)end_three_gesture(st, emit, user, now_ticks);
        st->prev_buttons = buttons;
        return;
    }

    /* Contact with pressure hysteresis (review B4): a contact starts at
     * z >= min_contact_z, continues while z >= min_contact_z/2, and ends at
     * z == 0. The vendor pressure scale is (p5 & 0x3f) * 2. */
    if (z == 0) {
        contact = 0u;
    } else if (cfg->min_contact_z == 0u) {
        contact = 1u;
    } else if (st->contact_latched) {
        contact = ((uint32_t)z >= cfg->min_contact_z / 2u) ? 1u : 0u;
    } else {
        contact = ((uint32_t)z >= cfg->min_contact_z) ? 1u : 0u;
    }
    st->contact_latched = contact;

    palm_before_lift = st->palm_active;
    gesture_consumed = core_gestures(st, cfg, x, y, z, contact, fingers,
                                     x_map, y_map, now_ticks, emit, user);

    effective_fingers = (fingers >= 2u) ? fingers : 1u;
    tap_time_ticks = (uint64_t)(cfg->tap_time_ms ? cfg->tap_time_ms : 250u) * TICKS_PER_MS;
    tap_lockout_ticks = (uint64_t)(cfg->tap_lockout_ms ? cfg->tap_lockout_ms : 60u) * TICKS_PER_MS;

    /* Touch tracking runs for every packet, including gesture-consumed ones
     * (review B6): the 4-finger and palm rules depend on the whole contact. */
    if (contact) {
        if (!st->touch_active) {
            st->touch_active = 1u;
            st->touch_max_fingers = effective_fingers;
            st->touch_tap_blocked = (now_ticks < st->tap_lockout_ticks) ? 1u : 0u;
            st->touch_start_x = x;
            st->touch_start_y = y;
            st->touch_start_ticks = now_ticks;
            st->touch_moved = 0u;
            st->touch_expired = 0u;
            st->touch_button_seen = (buttons != 0u) ? 1u : 0u;
            st->touch_x_map = 0u;
            st->touch_y_map = 0u;
            st->touch_x_shift = 0;
            st->touch_y_shift = 0;
        } else {
            uint32_t move_max = cfg->tap_move_max ? cfg->tap_move_max : 30u;
            if (effective_fingers > st->touch_max_fingers)
                st->touch_max_fingers = effective_fingers;
            if (buttons != 0u) st->touch_button_seen = 1u;
            if (abs_i32(x - st->touch_start_x) > move_max ||
                abs_i32(y - st->touch_start_y) > move_max)
                st->touch_moved = 1u;
            if (now_ticks - st->touch_start_ticks > tap_time_ticks)
                st->touch_expired = 1u;
        }
        track_tap_map(st, x_map, y_map);
        /* A palm anywhere in this contact cancels its tap. */
        if (st->palm_active) st->touch_moved = 1u;
    } else if (st->touch_active) {
        if (now_ticks - st->touch_start_ticks > tap_time_ticks)
            st->touch_expired = 1u;
        if (cfg->tap_enabled && !st->touch_tap_blocked &&
            !st->palm_active && !palm_before_lift &&
            st->touch_max_fingers <= (cfg->max_tap_fingers ? cfg->max_tap_fingers : 3u) &&
            !st->touch_moved && !st->touch_expired &&
            !st->touch_button_seen && buttons == 0u) {
            tap_pending = 1u;
            tap_fingers = st->touch_max_fingers;
        }
        if (st->touch_max_fingers >= 2u)
            st->tap_lockout_ticks = now_ticks + tap_lockout_ticks;
        st->touch_active = 0u;
    }

    /* Vendor mode: a contact that reached 3 fingers never moves the pointer
     * or scrolls until lift, even after dropping to 2 or 1 fingers. Palm and
     * gesture-consumed packets are held the same way. */
    hold_pointer = gesture_consumed ||
                   (contact && st->palm_active) ||
                   (contact && cfg->three_finger_no_scroll &&
                    st->touch_max_fingers >= 3u);

    if (contact && hold_pointer) {
        /* Nothing moves; forget the position so resuming cannot jump. */
        st->position_valid = 0u;
        st->move_accum_x = 0;
        st->move_accum_y = 0;
        st->scroll_active = 0u;
        st->scroll_accum_x = 0;
        st->scroll_accum_y = 0;
        emit_button(emit, user, button_flags);
        button_flags = 0;
    } else if (fingers >= 2u && contact) {
        int32_t dx, dy_up, ax, ay_up;
        int32_t wheel_y = 0, wheel_x = 0;
        uint32_t cell_v, cell_h;

        /* No cursor resync jump when dropping back to one finger. */
        st->position_valid = 0u;
        st->move_accum_x = 0;
        st->move_accum_y = 0;

        if (!st->scroll_active ||
            (cfg->scroll_lock_ms && st->scroll_lock_until != 0ULL &&
             now_ticks > st->scroll_lock_until)) {
            if (!st->scroll_active) {
                st->wheel_events = 0;
            }
            st->scroll_active = 1u;
            st->scroll_last_x = x;
            st->scroll_last_y = y;
            st->scroll_accum_x = 0;
            st->scroll_accum_y = 0;
            if (cfg->scroll_lock_ms && st->scroll_lock_until != 0ULL &&
                now_ticks <= st->scroll_lock_until) {
                /* Scroll-lock window: preserve the locked axis across a
                 * brief lift so residual contact cannot switch axis. */
                st->scroll_anchor_x = x;
                st->scroll_anchor_y = y;
                st->scroll_lock_until = 0ULL;
            } else {
                st->scroll_axis = (cfg->scroll_decide_threshold == 0u &&
                                   cfg->scroll_cancel_angle_deg == 0u)
                                  ? 3 : 0; /* 3 = legacy: both axes */
                st->scroll_anchor_x = x;
                st->scroll_anchor_y = y;
                st->scroll_lock_until = 0ULL;
            }
            emit_button(emit, user, button_flags);
            button_flags = 0;
        } else {
            /* Deltas since the last packet, and distance from the anchor. Up
             * is positive for the vertical axis; natural scrolling flips the
             * sign of both. */
            dx = x - st->scroll_last_x;
            dy_up = st->scroll_last_y - y;
            ax = x - st->scroll_anchor_x;
            ay_up = st->scroll_anchor_y - y;
            if (cfg->scroll_flags & 1u) { dy_up = -dy_up; ay_up = -ay_up; }
            if (cfg->scroll_flags & 2u) { dx = -dx; ax = -ax; }

            st->scroll_last_x = x;
            st->scroll_last_y = y;

            if (cfg->scroll_decide_threshold || cfg->scroll_cancel_angle_deg) {
                uint32_t dec = cfg->scroll_decide_threshold ? cfg->scroll_decide_threshold : 35u;
                uint32_t ang = cfg->scroll_cancel_angle_deg ? cfg->scroll_cancel_angle_deg : 30u;
                if (st->scroll_axis == 0) {
                    uint32_t aax = abs_i32(ax);
                    uint32_t aay = abs_i32(ay_up);
                    if (aax >= dec || aay >= dec) {
                        uint32_t maj = (aax > aay) ? aax : aay;
                        uint32_t min = (aax > aay) ? aay : aax;
                        /* tan(30 deg) ~= 0.577 -> reject when minor * 100 > major * 58 */
                        uint32_t tan100 = (ang >= 45u) ? 100u :
                                          (ang >= 30u) ? 58u :
                                          (ang >= 20u) ? 36u : 18u;
                        if (maj > 0u && min * 100u <= maj * tan100) {
                            st->scroll_axis = (aax > aay) ? 2 : 1;
                            /* Review B2: the decision packet counts the whole
                             * distance from the anchor, so the first counts
                             * of a scroll are not lost. */
                            dx = ax;
                            dy_up = ay_up;
                        } else {
                            /* Diagonal drift: keep waiting for a clear axis. */
                            emit_button(emit, user, button_flags);
                            button_flags = 0;
                            goto done;
                        }
                    } else {
                        emit_button(emit, user, button_flags);
                        button_flags = 0;
                        goto done;
                    }
                }
                if (st->scroll_axis == 1) dx = 0;
                else if (st->scroll_axis == 2) dy_up = 0;
            }

            /* Review B2: accumulate deltas and emit whole cells, truncated
             * toward zero, keeping the remainder. A resting finger adds
             * nothing, so scrolling cannot run on after the finger stops. */
            if (cfg->scroll_cell_v || cfg->scroll_cell_h) {
                cell_v = cfg->scroll_cell_v ? cfg->scroll_cell_v : 75u;
                cell_h = cfg->scroll_cell_h ? cfg->scroll_cell_h : 100u;
            } else {
                cell_v = cell_h = (cfg->scroll_step != 0u) ? cfg->scroll_step : 80u;
            }
            st->scroll_accum_y += dy_up;
            st->scroll_accum_x += dx;
            wheel_y = st->scroll_accum_y / (int32_t)cell_v;
            st->scroll_accum_y -= wheel_y * (int32_t)cell_v;
            wheel_x = st->scroll_accum_x / (int32_t)cell_h;
            st->scroll_accum_x -= wheel_x * (int32_t)cell_h;
            if (st->scroll_axis == 1) wheel_x = 0;
            else if (st->scroll_axis == 2) wheel_y = 0;

            if (wheel_y != 0) {
                emit_wheel(emit, user, 0, wheel_y, button_flags);
                st->wheel_events++;
                st->touch_moved = 1u;
                button_flags = 0;
            }
            if (wheel_x != 0) {
                emit_wheel(emit, user, 1, wheel_x, button_flags);
                st->wheel_events++;
                st->touch_moved = 1u;
                button_flags = 0;
            }
            emit_button(emit, user, button_flags);
            button_flags = 0;
            st->scroll_lock_until = now_ticks +
                (uint64_t)(cfg->scroll_lock_ms ? cfg->scroll_lock_ms : 100u) * TICKS_PER_MS;
        }
    } else {
        int32_t dx = 0, dy = 0;

        st->scroll_active = 0u;
        st->scroll_accum_x = 0;
        st->scroll_accum_y = 0;
        if (!contact) {
            /* Lift or light contact: resync so the next touch does not jump
             * and light/palm contact never moves the pointer. */
            st->position_valid = 0u;
            st->move_accum_x = 0;
            st->move_accum_y = 0;
            emit_button(emit, user, button_flags);
            button_flags = 0;
        } else {
            if (st->position_valid) {
                dx = x - st->prev_x;
                dy = y - st->prev_y;
            } else {
                st->move_accum_x = 0;
                st->move_accum_y = 0;
            }
            if (cfg->jump_init_threshold &&
                (abs_i32(dx) > cfg->jump_init_threshold ||
                 abs_i32(dy) > cfg->jump_init_threshold)) {
                /* Suspect jump: resync on the next packet. */
                st->position_valid = 0u;
                st->move_accum_x = 0;
                st->move_accum_y = 0;
                emit_button(emit, user, button_flags);
                button_flags = 0;
                goto done;
            }
            if (dx != 0 || dy != 0) {
                uint32_t speed = effective_speed(cfg, dx, dy);
                int32_t mx = scale_delta(speed, dx, &st->move_accum_x);
                int32_t my = scale_delta(speed, dy, &st->move_accum_y);
                if (mx != 0 || my != 0 || button_flags != 0) {
                    emit_move(emit, user, button_flags, mx, my);
                    button_flags = 0;
                }
            } else if (button_flags != 0) {
                emit_move(emit, user, button_flags, 0, 0);
                button_flags = 0;
            }
            st->position_valid = 1u;
        }
    }

done:
    if (tap_pending) {
        emit_button(emit, user, tap_click_flags(tap_fingers));
    }
    st->prev_x = x;
    st->prev_y = y;
    st->prev_buttons = buttons;
    st->finger_count = fingers;
}

void alps_core_process_packet(alps_core_state_t *st,
                              const alps_core_config_t *cfg,
                              const alps_packet_t *pkt,
                              uint32_t fingers,
                              uint64_t now_ticks,
                              alps_core_emit_fn emit,
                              void *user)
{
    process_packet_impl(st, cfg, pkt, fingers, 0u, 0u, now_ticks, emit, user);
}

void alps_core_process_pair(alps_core_state_t *st,
                            const alps_core_config_t *cfg,
                            const alps_packet_t *pos,
                            uint32_t fingers,
                            const alps_packet_t *bitmap,
                            uint64_t now_ticks,
                            alps_core_emit_fn emit,
                            void *user)
{
    process_packet_impl(st, cfg, pos, fingers,
                        bitmap ? bitmap->x_map : 0u,
                        bitmap ? bitmap->y_map : 0u,
                        now_ticks, emit, user);
}
