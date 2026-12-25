/*
 * alps_core.c - portable pointer, tap and scroll decisions for ALPS v3 pads.
 * See alps_core.h and docs/PARITY-PLAN.md (M2).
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
}

void alps_core_config_vendor_defaults(alps_core_config_t *cfg)
{
    if (!cfg) return;
    alps_core_config_init(cfg);
    cfg->pointer_speed = 100;         /* APF\AGP CursorSpeedScale_GP */
    cfg->min_contact_z = 30;          /* ZAdjust_ZThresh (vendor pressure scale) */
    cfg->scroll_decide_threshold = 35;/* ScrollDecideThreshold_X/Y */
    cfg->scroll_cancel_angle_deg = 30;/* ScrollCancelAngle_X/Y */
    cfg->scroll_cell_v = 75;          /* Scroll_V_CellSize */
    cfg->scroll_cell_h = 100;         /* Scroll_H_CellSize */
    cfg->scroll_lock_ms = 100;        /* ScrollLock_Period */

    /* M6: gestures enabled in Dell's settings on this machine. */
    cfg->max_tap_fingers = 2; /* Dell uses explicit 3Press, not 3-finger tap */
    cfg->tap_move_max = 120;  /* Allowed_fingerMovement_forTap (0x78) */
    cfg->enable_three_press = 1;
    cfg->enable_three_flick = 1;
    cfg->enable_pinch = 1;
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
    st->tap_lockout_ticks = 0;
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

/* Vendor cell-quantized scroll (FUN_00050884) in coordinate direction:
 * sign = (current > anchor) ? +1 : -1;
 * notches = (sign * cell/2 + (current - anchor)) / cell.
 * For vertical Y-down coordinates, wheel-up (+notches) is -notches here. */
static int32_t cell_notches(int32_t anchor, int32_t current, uint32_t cell)
{
    int32_t sign = (current > anchor) ? 1 : -1;
    int32_t biased = (sign * (int32_t)cell) / 2 + (current - anchor);
    return biased / (int32_t)cell;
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

/* M6 gesture recognition: 3-finger press, 3-finger flick, semi-MT pinch.
 * Returns 1 when the packet was consumed by a gesture (suppress normal
 * pointer/tap/scroll decisions), 0 otherwise.
 * Palm rejection: a wide electrode-map span (>= 9 grid units) during the
 * current contact marks palm_active and suppresses all M6 gestures until lift. */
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

    /* Pinch: compact multi-finger contact (no palm). Firmware finger-count
     * bits often saturate at 4 on this pad, so rely on the electrode span
     * rather than requiring fingers == 2. */
    if (cfg->enable_pinch && !st->palm_active && contact &&
        fingers >= 2u && (x_map || y_map)) {
        span = map_span(x_map);
        if ((uint32_t)map_span(y_map) > span) span = (uint32_t)map_span(y_map);
        if (st->pinch_last_dist == 0) {
            st->pinch_last_dist = (int32_t)span;
            st->pinch_accum = 0;
            st->gesture_active = 1u;
        } else {
            int32_t delta = (int32_t)span - st->pinch_last_dist;
            int32_t thr = (int32_t)(cfg->pinch_threshold ? cfg->pinch_threshold : 4u);
            st->pinch_last_dist = (int32_t)span;
            st->pinch_accum += delta;
            if (st->pinch_accum >= thr || st->pinch_accum <= -thr) {
                int32_t steps = st->pinch_accum / thr;
                if (steps == 0) steps = (st->pinch_accum > 0) ? 1 : -1;
                emit_zoom(emit, user, steps);
                st->pinch_accum -= steps * thr;
            }
        }
        st->touch_moved = 1u;
        return 1u;
    }
    if (st->pinch_last_dist != 0 && (!contact || fingers != 2u)) {
        st->pinch_last_dist = 0;
        st->pinch_accum = 0;
        if (st->gesture_active) st->gesture_active = 0u;
    }

    press_ms = (cfg->three_press_ms ? cfg->three_press_ms : 300u) * TICKS_PER_MS;
    press_max_ms = (cfg->three_press_max_ms ? cfg->three_press_max_ms : 1500u) * TICKS_PER_MS;
    flick_ms = (cfg->flick_max_ms ? cfg->flick_max_ms : 250u) * TICKS_PER_MS;
    move_max = cfg->tap_move_max ? cfg->tap_move_max : 30u;

    if (contact && st->gesture_active && st->gesture_fingers >= 3u && fingers != 3u) {
        if (st->three_press_down) {
            alps_core_event_t ev;
            ev.kind = ALPS_CORE_EVT_BUTTON;
            ev.button_flags = ALPS_EVT_MIDDLE_UP;
            ev.dx = ev.dy = ev.data = 0;
            emit(user, &ev);
            st->three_press_down = 0u;
            st->three_press_lockout_ticks = now_ticks + 400u * TICKS_PER_MS;
        }
        st->gesture_active = 0u;
        st->gesture_fingers = 0;
        st->three_press_fired = 1u;
    }

    if (contact && fingers == 3u &&
        (cfg->enable_three_press || cfg->enable_three_flick) &&
        !st->palm_active) {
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
            return 1u;
        }
        /* Suppress 3-finger scroll while a press or flick is forming; let a
         * short stationary 3-finger contact reach the normal tap path. */
        return (sx > move_max || sy > move_max || st->three_press_down) ? 1u : 0u;
    }

    if (st->gesture_active && st->gesture_fingers >= 3u && !contact) {
        uint32_t suppress_tap = 0u;
        if (st->three_press_down) {
            alps_core_event_t ev;
            ev.kind = ALPS_CORE_EVT_BUTTON;
            ev.button_flags = ALPS_EVT_MIDDLE_UP;
            ev.dx = ev.dy = ev.data = 0;
            emit(user, &ev);
            st->three_press_down = 0u;
            st->three_press_lockout_ticks = now_ticks + 400u * TICKS_PER_MS;
            suppress_tap = 1u;
        } else if (!st->palm_active && cfg->enable_three_flick &&
                   now_ticks - st->gesture_start_ticks <= flick_ms) {
            int32_t dx = x - st->gesture_start_x;
            int32_t dy = y - st->gesture_start_y;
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
        st->three_press_fired = 0u;
        if (suppress_tap) st->touch_moved = 1u;
    }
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
    uint32_t palm_before_lift;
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

    /* Light contact: vendor pressure scale is (p5 & 0x3f) * 2, so a
     * min_contact_z threshold suppresses palm/light contact before it can
     * start a tap or move the pointer. z == 0 is a finger lift. */
    contact = (z != 0 &&
               (cfg->min_contact_z == 0u || (uint32_t)z >= cfg->min_contact_z))
              ? 1u : 0u;
    palm_before_lift = st->palm_active;
    if (core_gestures(st, cfg, x, y, z, contact, fingers, x_map, y_map,
                      now_ticks, emit, user)) {
        goto done;
    }

    effective_fingers = (fingers >= 2u) ? fingers : 1u;
    tap_time_ticks = (uint64_t)(cfg->tap_time_ms ? cfg->tap_time_ms : 250u) * TICKS_PER_MS;
    tap_lockout_ticks = (uint64_t)(cfg->tap_lockout_ms ? cfg->tap_lockout_ms : 60u) * TICKS_PER_MS;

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

    if (fingers >= 2u && contact) {
        int32_t dx, dy_up, step;
        int32_t wheel_y = 0, wheel_x = 0;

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
            dx = x - st->scroll_last_x;
            dy_up = st->scroll_last_y - y;
            step = (cfg->scroll_step != 0u) ? (int32_t)cfg->scroll_step : 80;
            if (cfg->scroll_flags & 1u) dy_up = -dy_up;
            if (cfg->scroll_flags & 2u) dx = -dx;

            if (cfg->scroll_decide_threshold || cfg->scroll_cancel_angle_deg) {
                int32_t ax = x - st->scroll_anchor_x;
                int32_t ay = y - st->scroll_anchor_y;
                uint32_t dec = cfg->scroll_decide_threshold ? cfg->scroll_decide_threshold : 35u;
                uint32_t ang = cfg->scroll_cancel_angle_deg ? cfg->scroll_cancel_angle_deg : 30u;
                if (st->scroll_axis == 0) {
                    if (abs_i32(ax) >= dec || abs_i32(ay) >= dec) {
                        uint32_t maj = abs_i32(ax) > abs_i32(ay) ? abs_i32(ax) : abs_i32(ay);
                        uint32_t min = abs_i32(ax) > abs_i32(ay) ? abs_i32(ay) : abs_i32(ax);
                        /* tan(30 deg) ~= 0.577 -> reject when minor * 100 > major * 58 */
                        uint32_t tan100 = (ang >= 45u) ? 100u :
                                          (ang >= 30u) ? 58u :
                                          (ang >= 20u) ? 36u : 18u;
                        if (maj > 0u && min * 100u <= maj * tan100) {
                            st->scroll_axis = (abs_i32(ax) > abs_i32(ay)) ? 2 : 1;
                        } else {
                            /* Diagonal drift: keep waiting for a clear axis. */
                            st->scroll_last_x = x;
                            st->scroll_last_y = y;
                            emit_button(emit, user, button_flags);
                            button_flags = 0;
                            goto done;
                        }
                    } else {
                        st->scroll_last_x = x;
                        st->scroll_last_y = y;
                        emit_button(emit, user, button_flags);
                        button_flags = 0;
                        goto done;
                    }
                }
                if (st->scroll_axis == 1) dx = 0;
                else if (st->scroll_axis == 2) dy_up = 0;
            }

            st->scroll_last_x = x;
            st->scroll_last_y = y;
            if (cfg->scroll_cell_v || cfg->scroll_cell_h) {
                uint32_t cv = cfg->scroll_cell_v ? cfg->scroll_cell_v : 75u;
                uint32_t ch = cfg->scroll_cell_h ? cfg->scroll_cell_h : 100u;
                wheel_y = -cell_notches(st->scroll_anchor_y, y, cv);
                wheel_x = cell_notches(st->scroll_anchor_x, x, ch);
                if (st->scroll_axis == 1) wheel_x = 0;
                else if (st->scroll_axis == 2) wheel_y = 0;
            } else {
                st->scroll_accum_y += dy_up;
                st->scroll_accum_x += dx;
                while (st->scroll_accum_y >= step) { wheel_y++; st->scroll_accum_y -= step; }
                while (st->scroll_accum_y <= -step) { wheel_y--; st->scroll_accum_y += step; }
                while (st->scroll_accum_x >= step) { wheel_x++; st->scroll_accum_x -= step; }
                while (st->scroll_accum_x <= -step) { wheel_x--; st->scroll_accum_x += step; }
            }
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
