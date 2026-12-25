/*
 * core_tests.c - user-mode tests for the portable ALPS core
 * (driver/shared/alps_core.c + vendor v3 decode in alps_decoder.h).
 *
 * All vectors are hand-encoded from bit layouts documented in
 * docs/REA-VENDOR-RE.md 6.0 and the existing Linux ALPS v3 layout.
 */
#include <stdio.h>
#include <string.h>
#include "../driver/shared/alps_core.h"
#include "../driver/shared/capture_ring.h"

static int failures = 0;
static int checks = 0;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); } \
} while (0)

#define SINK_MAX 512
typedef struct {
    alps_core_event_t ev[SINK_MAX];
    int count;
} sink_t;

static void collect(void *user, const alps_core_event_t *ev)
{
    sink_t *s = (sink_t *)user;
    if (s->count < SINK_MAX) s->ev[s->count++] = *ev;
}

static alps_packet_t make_pos(uint32_t x, uint32_t y, uint32_t z,
                              int left, int right, int middle)
{
    alps_packet_t p;
    p.kind = ALPS_PACKET_POSITION;
    p.x = x; p.y = y; p.z = z;
    p.button_left = (uint32_t)left;
    p.button_right = (uint32_t)right;
    p.button_middle = (uint32_t)middle;
    p.finger_down = p.gesture = p.multi_touch = p.p0_bit6 = 0;
    p.fingers = p.x_map = p.y_map = 0;
    return p;
}

/* 1 ms in 100 ns ticks (same unit as KeQueryInterruptTime). */
#define MS(n) ((uint64_t)(n) * 10000ULL)

/* Events of `kind` whose button_flags contain every bit of `flags`
 * (0 = any). A click is one BUTTON event carrying both the down and up bit. */
static int count_events(const sink_t *s, alps_core_event_kind_t kind,
                        uint16_t flags)
{
    int i, n = 0;
    for (i = 0; i < s->count; i++) {
        if (s->ev[i].kind == kind &&
            (s->ev[i].button_flags & flags) == flags)
            n++;
    }
    return n;
}

static int32_t sum_data(const sink_t *s, alps_core_event_kind_t kind)
{
    int i;
    int32_t sum = 0;
    for (i = 0; i < s->count; i++) {
        if (s->ev[i].kind == kind) sum += s->ev[i].data;
    }
    return sum;
}

static int32_t sum_move_dx(const sink_t *s)
{
    int i;
    int32_t sum = 0;
    for (i = 0; i < s->count; i++) {
        if (s->ev[i].kind == ALPS_CORE_EVT_MOVE) sum += s->ev[i].dx;
    }
    return sum;
}

static alps_packet_t make_bitmap(uint32_t x_map, uint32_t y_map)
{
    alps_packet_t b;
    b.kind = ALPS_PACKET_BITMAP;
    b.x = b.y = b.z = 0;
    b.button_left = b.button_right = b.button_middle = 0;
    b.finger_down = b.gesture = b.multi_touch = b.p0_bit6 = 0;
    b.fingers = 0;
    b.x_map = x_map;
    b.y_map = y_map;
    return b;
}

static void feed(alps_core_state_t *st, const alps_core_config_t *cfg,
                 sink_t *out, uint32_t x, uint32_t y, uint32_t z,
                 uint32_t fingers, int left, uint64_t t)
{
    alps_packet_t p = make_pos(x, y, z, left, 0, 0);
    alps_core_process_packet(st, cfg, &p, fingers, t, collect, out);
}

static void feed_pair(alps_core_state_t *st, const alps_core_config_t *cfg,
                      sink_t *out, uint32_t x, uint32_t y, uint32_t z,
                      uint32_t fingers, uint32_t x_map, uint32_t y_map,
                      uint64_t t)
{
    alps_packet_t p = make_pos(x, y, z, 0, 0, 0);
    alps_packet_t bm = make_bitmap(x_map, y_map);
    alps_core_process_pair(st, cfg, &p, fingers, &bm, t, collect, out);
}

static int has_event(const sink_t *s, alps_core_event_kind_t kind,
                     uint16_t flags, int32_t data)
{
    int i;
    for (i = 0; i < s->count; i++) {
        if (s->ev[i].kind == kind &&
            (!flags || s->ev[i].button_flags == flags) &&
            (!data || s->ev[i].data == data))
            return 1;
    }
    return 0;
}

int main(void)
{
    const uint64_t t0 = 10000000ULL; /* 1 s in 100 ns ticks */
    alps_core_config_t cfg;
    alps_core_state_t st;
    sink_t out;
    alps_packet_t pkt;

    /* ---- 1. Vendor decode (E7 73 02 64 / EC 88 07 9d, section 6.0) ---- */
    {
        /* Position packet with p0 bit 6 set, p5=0x19 -> vendor z=(0x19&0x3f)*2=50,
         * Linux z=0x19=25. p4=0x1A: x=((0x55<<4)|((0x1A&0x30)>>2)|((0x9F&0x30)>>4))=0x555,
         * y=((0x2A<<4)|(0x1A&0xf))=0x2AA. */
        const uint8_t p[6] = {0xDF, 0x55, 0x2A, 0x0B, 0x1A, 0x19};
        CHECK(alps_decode_ex(ALPS_PROTO_V3, ALPS_DECODE_VENDOR_V3, p, 6, &pkt) == 1,
              "vendor v3 position with p0 bit6 decodes");
        CHECK(pkt.kind == ALPS_PACKET_POSITION, "p0 bit6 is position, not bitmap");
        CHECK(pkt.p0_bit6 == 1, "p0_bit6 flag preserved");
        CHECK(pkt.x == 0x555 && pkt.y == 0x2AA, "vendor v3 x/y match Linux");
        CHECK(pkt.z == 50, "vendor v3 pressure (p5&0x3f)*2");
        CHECK(pkt.button_left == 1 && pkt.button_right == 1, "vendor v3 pad buttons");
        CHECK(alps_decode_v3(p, &pkt) == 1 && pkt.kind == ALPS_PACKET_BITMAP,
              "Linux v3 decoder misclassifies p0 bit6 as bitmap");
    }
    {
        /* Bitmap packet per vendor test: p3&0xf==0xf, p5&0xfc==0x40;
         * p0=0x8f so p0 bit6 clear. fingers=(p5&3)+1=2. */
        const uint8_t p[6] = {0x8F, 0x55, 0x2A, 0x0F, 0x5A, 0x41};
        uint32_t expected_x = ((0x5A & 0x7e) << 8) | ((0x55 & 0x7f) << 2) |
                              ((0x8F & 0x30) >> 4);
        uint32_t expected_y = ((0x0F & 0x70) << 4) | ((0x2A & 0x7f) << 1) |
                              (0x5A & 1);
        CHECK(alps_decode_ex(ALPS_PROTO_V3, ALPS_DECODE_VENDOR_V3, p, 6, &pkt) == 1,
              "vendor v3 bitmap decodes");
        CHECK(pkt.kind == ALPS_PACKET_BITMAP && pkt.fingers == 2,
              "vendor v3 bitmap kind/fingers");
        CHECK(pkt.x_map == expected_x && pkt.y_map == expected_y,
              "vendor v3 bitmap x/y maps");
        CHECK(alps_decode_v3(p, &pkt) == 1 && pkt.kind == ALPS_PACKET_POSITION,
              "Linux v3 decoder treats same bytes as position");
    }
    {
        const uint8_t stick[6] = {0xDF, 0x55, 0x2A, 0x0F, 0x5A, 0x3F};
        CHECK(alps_decode_v3_vendor(stick, &pkt) == 1 &&
              pkt.kind == ALPS_PACKET_TRACKSTICK, "vendor stick before bitmap");
        CHECK(alps_decode_ex(ALPS_PROTO_V3, 0, NULL, 6, &pkt) == 0,
              "decode_ex rejects NULL");
    }

    /* ---- 2. Legacy behaviour (must match current ReportPosition) ---- */
    alps_core_config_init(&cfg);
    alps_core_state_init(&st);
    out.count = 0;
    /* First contact establishes position; no move on first packet. */
    pkt = make_pos(100, 100, 20, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 1, t0, collect, &out);
    CHECK(out.count == 0, "first contact emits nothing");
    /* Move +20 x, -10 y at speed 25%, accel 40%: speed = 25 + ((75*40/100)*20/24)=50%,
     * moveX = +10, moveY = -5. */
    pkt = make_pos(120, 90, 20, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 1, t0 + 10000ULL, collect, &out);
    CHECK(out.count == 1 && out.ev[0].kind == ALPS_CORE_EVT_MOVE &&
          out.ev[0].dx == 10 && out.ev[0].dy == -5, "scaled pointer move");
    /* Physical left button down/up. */
    out.count = 0;
    pkt = make_pos(120, 90, 20, 1, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 1, t0 + 20000ULL, collect, &out);
    CHECK(has_event(&out, ALPS_CORE_EVT_BUTTON, ALPS_EVT_LEFT_DOWN, 0),
          "physical button down");
    out.count = 0;
    pkt = make_pos(120, 90, 20, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 1, t0 + 30000ULL, collect, &out);
    CHECK(has_event(&out, ALPS_CORE_EVT_BUTTON, ALPS_EVT_LEFT_UP, 0),
          "physical button up");

    /* Single-finger tap: contact then lift with z=0 and no movement. */
    alps_core_state_init(&st);
    out.count = 0;
    pkt = make_pos(200, 200, 20, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 1, t0, collect, &out);
    pkt = make_pos(0, 0, 0, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 1, t0 + 20000ULL, collect, &out);
    CHECK(has_event(&out, ALPS_CORE_EVT_BUTTON,
                    ALPS_EVT_LEFT_DOWN | ALPS_EVT_LEFT_UP, 0),
          "1-finger tap -> left click");
    /* Tap lockout after a multi-finger gesture prevents an immediate
     * residual-contact click. */
    alps_core_state_init(&st);
    out.count = 0;
    pkt = make_pos(200, 200, 20, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 2, t0, collect, &out);
    pkt = make_pos(0, 0, 0, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 1, t0 + 20000ULL, collect, &out);
    out.count = 0;
    pkt = make_pos(200, 200, 20, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 1, t0 + 30000ULL, collect, &out);
    pkt = make_pos(0, 0, 0, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 1, t0 + 40000ULL, collect, &out);
    CHECK(!has_event(&out, ALPS_CORE_EVT_BUTTON,
                     ALPS_EVT_LEFT_DOWN | ALPS_EVT_LEFT_UP, 0),
          "no double tap inside post-gesture lockout");

    /* 2-finger tap -> right click; 3-finger tap -> middle click. */
    alps_core_state_init(&st);
    out.count = 0;
    pkt = make_pos(300, 300, 20, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 2, t0, collect, &out);
    pkt = make_pos(0, 0, 0, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 1, t0 + 20000ULL, collect, &out);
    CHECK(has_event(&out, ALPS_CORE_EVT_BUTTON,
                    ALPS_EVT_RIGHT_DOWN | ALPS_EVT_RIGHT_UP, 0),
          "2-finger tap -> right click");
    alps_core_state_init(&st);
    out.count = 0;
    pkt = make_pos(300, 300, 20, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 3, t0, collect, &out);
    pkt = make_pos(0, 0, 0, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 1, t0 + 20000ULL, collect, &out);
    CHECK(has_event(&out, ALPS_CORE_EVT_BUTTON,
                    ALPS_EVT_MIDDLE_DOWN | ALPS_EVT_MIDDLE_UP, 0),
          "3-finger tap -> middle click");

    /* Legacy 2-finger vertical scroll: 160 counts up at step 80 -> +2 wheel. */
    alps_core_state_init(&st);
    out.count = 0;
    pkt = make_pos(500, 500, 20, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 2, t0, collect, &out);
    pkt = make_pos(500, 340, 20, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 2, t0 + 10000ULL, collect, &out);
    CHECK(has_event(&out, ALPS_CORE_EVT_WHEEL, ALPS_EVT_WHEEL, 2),
          "legacy 2-finger scroll up 2 notches");
    CHECK(!has_event(&out, ALPS_CORE_EVT_MOVE, 0, 0),
          "2-finger scroll suppresses pointer move");

    /* ---- 3. Vendor-aligned parity knobs ---- */
    alps_core_config_vendor_defaults(&cfg);
    alps_core_state_init(&st);
    out.count = 0;
    /* Light contact z=20 < min_contact_z=30: no tap, no move. */
    pkt = make_pos(400, 400, 20, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 1, t0, collect, &out);
    pkt = make_pos(420, 420, 20, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 1, t0 + 10000ULL, collect, &out);
    pkt = make_pos(0, 0, 0, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 1, t0 + 20000ULL, collect, &out);
    CHECK(out.count == 0, "light contact ignored for tap and pointer");

    /* Scroll decide/angle: 45-degree diagonal drift produces no wheel. */
    alps_core_state_init(&st);
    out.count = 0;
    pkt = make_pos(500, 500, 40, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 2, t0, collect, &out);
    pkt = make_pos(540, 460, 40, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 2, t0 + 10000ULL, collect, &out);
    CHECK(!has_event(&out, ALPS_CORE_EVT_WHEEL, 0, 0) &&
          !has_event(&out, ALPS_CORE_EVT_HWHEEL, 0, 0),
          "diagonal drift rejected before scroll start");
    /* Now a clear vertical move locks the vertical axis. */
    pkt = make_pos(500, 380, 40, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 2, t0 + 20000ULL, collect, &out);
    CHECK(st.scroll_axis == 1, "vertical axis locked");
    /* Review B2: whole cells, truncated toward zero. The 120 counts travelled
     * from the anchor give 120/75 = 1 notch (the old fixed-anchor rounding
     * gave 2). */
    CHECK(has_event(&out, ALPS_CORE_EVT_WHEEL, ALPS_EVT_WHEEL, 1),
          "cell-quantized vertical wheel emitted (120 counts / 75 cell = 1)");
    CHECK(!has_event(&out, ALPS_CORE_EVT_HWHEEL, 0, 0),
          "no horizontal wheel while vertical axis locked");

    /* Scroll-lock hold: quick lift and re-touch keeps the axis. */
    pkt = make_pos(0, 0, 0, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 0, t0 + 30000ULL, collect, &out);
    pkt = make_pos(500, 380, 40, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 2, t0 + 40000ULL, collect, &out);
    CHECK(st.scroll_axis == 1, "scroll lock preserves axis across quick lift");

    /* ---- 4. M6 gestures (opt-in; vendor defaults leave them off) ---- */
    alps_core_config_vendor_defaults(&cfg);
    cfg.enable_three_press = 1;   /* Review B5: explicit opt-in for these checks */
    cfg.enable_three_flick = 1;
    cfg.enable_pinch = 1;
    /* 3-finger press: stationary contact > 300 ms emits MIDDLE_DOWN,
     * lift emits MIDDLE_UP and suppresses the 3-finger tap. */
    alps_core_state_init(&st);
    out.count = 0;
    pkt = make_pos(600, 600, 40, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 3, t0, collect, &out);
    alps_core_process_packet(&st, &cfg, &pkt, 3, t0 + 3500000ULL, collect, &out);
    CHECK(has_event(&out, ALPS_CORE_EVT_BUTTON, ALPS_EVT_MIDDLE_DOWN, 0),
          "3-finger press emits middle down");
    out.count = 0;
    pkt = make_pos(0, 0, 0, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 0, t0 + 3600000ULL, collect, &out);
    CHECK(has_event(&out, ALPS_CORE_EVT_BUTTON, ALPS_EVT_MIDDLE_UP, 0),
          "3-finger press release emits middle up");
    CHECK(!has_event(&out, ALPS_CORE_EVT_BUTTON,
                     ALPS_EVT_MIDDLE_DOWN | ALPS_EVT_MIDDLE_UP, 0),
          "3-finger press does not also emit a tap");

    /* 3-finger flick: rapid upward swipe emits a wheel burst on lift. */
    alps_core_state_init(&st);
    out.count = 0;
    pkt = make_pos(600, 600, 40, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 3, t0, collect, &out);
    pkt = make_pos(600, 500, 40, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 3, t0 + 50000ULL, collect, &out);
    pkt = make_pos(0, 0, 0, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 0, t0 + 60000ULL, collect, &out);
    CHECK(has_event(&out, ALPS_CORE_EVT_WHEEL, ALPS_EVT_WHEEL, 5),
          "3-finger upward flick emits 5 upward wheel notches");

    /* Pinch: 2-finger bitmap span growth emits zoom steps. */
    alps_core_state_init(&st);
    out.count = 0;
    pkt = make_pos(600, 600, 40, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 2, t0, collect, &out);
    {
        alps_packet_t bm;
        memset(&bm, 0, sizeof(bm));
        bm.kind = ALPS_PACKET_BITMAP;
        bm.x_map = 0x0003; /* span 1 */
        bm.y_map = 0x0001;
        alps_core_process_pair(&st, &cfg, &pkt, 2, &bm, t0 + 10000ULL,
                               collect, &out);
        bm.x_map = 0x0303; /* span 9 -> +1 zoom step at threshold 8 */
        alps_core_process_pair(&st, &cfg, &pkt, 2, &bm, t0 + 20000ULL,
                               collect, &out);
    }
    CHECK(has_event(&out, ALPS_CORE_EVT_ZOOM, 0, 1),
          "pinch spread emits a positive zoom step");

    /* Recording-driven palm rejection (tests/fixtures/gestures.bin):
     * 3-finger/4-finger wide palm contact and lift must not emit middle click. */
    alps_core_state_init(&st);
    out.count = 0;
    pkt = make_pos(600, 600, 40, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 3, t0, collect, &out);
    {
        alps_packet_t bm;
        memset(&bm, 0, sizeof(bm));
        bm.kind = ALPS_PACKET_BITMAP;
        bm.x_map = 0x3FFF; /* wide 14-grid contact (palm) */
        alps_core_process_pair(&st, &cfg, &pkt, 4, &bm, t0 + 10000ULL,
                               collect, &out);
    }
    pkt = make_pos(0, 0, 0, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 0, t0 + 20000ULL, collect, &out);
    CHECK(!has_event(&out, ALPS_CORE_EVT_BUTTON,
                     ALPS_EVT_MIDDLE_DOWN | ALPS_EVT_MIDDLE_UP, 0),
          "palm contact does not emit phantom middle click");
    CHECK(!has_event(&out, ALPS_CORE_EVT_BUTTON, ALPS_EVT_MIDDLE_DOWN, 0),
          "palm contact does not emit 3Press down");

    /* ---- 5. Review regression checks (brief items B1-B9) ----
     * Each block is written to fail on the pre-fix core. */
    {
        int mode;
        int i;
        uint32_t before;
        alps_core_config_t vcfg;

        /* Gesture switches and M6 tunables must be defined by config_init
         * (driver stack configs were left with garbage enable_* values). */
        alps_core_config_init(&cfg);
        CHECK(cfg.enable_pinch == 0 && cfg.enable_three_press == 0 &&
              cfg.enable_three_flick == 0,
              "config_init zeroes the M6 gesture switches");
        CHECK(cfg.three_finger_no_scroll == 0,
              "legacy config keeps 3-finger scroll (gestures off)");
        alps_core_config_vendor_defaults(&vcfg);
        /* B5: vendor defaults leave pinch/3Press/3Flick off. */
        CHECK(vcfg.enable_three_press == 0 && vcfg.enable_three_flick == 0 &&
              vcfg.enable_pinch == 0,
              "B5 vendor defaults: enable_three_press/flick and pinch are 0");
        /* B6: 3-finger tap is a middle click in vendor mode. */
        CHECK(vcfg.max_tap_fingers == 3, "B6 vendor max_tap_fingers is 3");
        /* B9: raw 100% speed is no longer the vendor default. */
        CHECK(vcfg.pointer_speed == 25,
              "B9 vendor pointer_speed keeps config_init value 25");
        /* B9 behaviour: a 20-count move at 25% + accel ramp moves 10. */
        alps_core_state_init(&st);
        out.count = 0;
        feed(&st, &vcfg, &out, 400, 400, 40, 1, 0, t0);
        feed(&st, &vcfg, &out, 420, 400, 40, 1, 0, t0 + MS(10));
        CHECK(sum_move_dx(&out) == 10,
              "B9 vendor 20-count move gives 10 pointer counts at 25% speed");

        /* ---- B1: z==0 with x,y set is not a lift (legacy and vendor). ---- */
        for (mode = 0; mode < 2; mode++) {
            if (mode == 0) alps_core_config_init(&cfg);
            else alps_core_config_vendor_defaults(&cfg);

            alps_core_state_init(&st);
            out.count = 0;
            feed(&st, &cfg, &out, 300, 300, 40, 2, 0, t0);
            feed(&st, &cfg, &out, 300, 310, 0, 2, 0, t0 + MS(10)); /* glitch */
            CHECK(st.touch_active == 1,
                  "B1 z=0 with x,y set keeps the contact alive");
            CHECK(st.prev_y == 300,
                  "B1 glitch does not update prev_x/prev_y");
            feed(&st, &cfg, &out, 300, 300, 40, 2, 0, t0 + MS(20));
            feed(&st, &cfg, &out, 0, 0, 0, 0, 0, t0 + MS(30));
            CHECK(count_events(&out, ALPS_CORE_EVT_BUTTON,
                               ALPS_EVT_RIGHT_DOWN | ALPS_EVT_RIGHT_UP) == 1,
                  "B1 one 2-finger right click across the glitch");
            CHECK(count_events(&out, ALPS_CORE_EVT_BUTTON,
                               ALPS_EVT_LEFT_DOWN | ALPS_EVT_LEFT_UP) == 0,
                  "B1 glitch does not split off a false left click");

            /* Physical button edges still pass through a glitch packet. */
            alps_core_state_init(&st);
            out.count = 0;
            feed(&st, &cfg, &out, 300, 300, 40, 1, 0, t0);
            feed(&st, &cfg, &out, 300, 300, 0, 1, 1, t0 + MS(10));
            CHECK(count_events(&out, ALPS_CORE_EVT_BUTTON,
                               ALPS_EVT_LEFT_DOWN) == 1 &&
                  st.prev_buttons == 1,
                  "B1 physical button change passes through a z=0 glitch");

            /* A physical click made entirely of glitch packets is still a
             * button use: the lift must not add a tap click (left, right and
             * middle button). */
            for (i = 0; i < 3; i++) {
                alps_packet_t down = make_pos(300, 300, 0, i == 0, i == 1, i == 2);
                alps_core_state_init(&st);
                out.count = 0;
                feed(&st, &cfg, &out, 300, 300, 40, 1, 0, t0);
                alps_core_process_packet(&st, &cfg, &down, 1, t0 + MS(10),
                                         collect, &out);
                feed(&st, &cfg, &out, 300, 300, 0, 1, 0, t0 + MS(20));
                feed(&st, &cfg, &out, 0, 0, 0, 0, 0, t0 + MS(30));
                CHECK(count_events(&out, ALPS_CORE_EVT_BUTTON, 0) == 2,
                      "B1 physical click during a glitch adds no tap click");
            }
        }

        /* ---- The finger map decides about taps while z=0 hides movement. ---- */
        for (mode = 0; mode < 2; mode++) {
            if (mode == 0) alps_core_config_init(&cfg);
            else alps_core_config_vendor_defaults(&cfg);

            /* Recorded at 44.3 s: a fast 2-finger swipe, x and y stand still. */
            alps_core_state_init(&st);
            out.count = 0;
            feed_pair(&st, &cfg, &out, 1143, 560, 106, 2, 0x0980, 0x00e0, t0);
            feed_pair(&st, &cfg, &out, 1143, 560, 0, 2, 0x0980, 0x0070, t0 + MS(10));
            feed_pair(&st, &cfg, &out, 1143, 560, 0, 2, 0x0900, 0x0038, t0 + MS(35));
            feed_pair(&st, &cfg, &out, 1143, 560, 0, 1, 0x0000, 0x001e, t0 + MS(61));
            feed(&st, &cfg, &out, 0, 0, 0, 0, 0, t0 + MS(112));
            CHECK(count_events(&out, ALPS_CORE_EVT_BUTTON, 0) == 0,
                  "a swipe seen only in the finger map does not click");

            /* The next contact starts with a fresh map. */
            out.count = 0;
            feed_pair(&st, &cfg, &out, 900, 300, 80, 2, 0x0048, 0x0700, t0 + MS(400));
            feed(&st, &cfg, &out, 0, 0, 0, 0, 0, t0 + MS(450));
            CHECK(count_events(&out, ALPS_CORE_EVT_BUTTON,
                               ALPS_EVT_RIGHT_DOWN | ALPS_EVT_RIGHT_UP) == 1,
                  "a 2-finger tap elsewhere after a swipe still clicks");

            /* Staggered 3-finger tap: one map edge moves at a time. */
            alps_core_state_init(&st);
            out.count = 0;
            feed_pair(&st, &cfg, &out, 800, 500, 80, 2, 0x0240, 0x00e0, t0);
            feed_pair(&st, &cfg, &out, 800, 500, 80, 3, 0x2240, 0x00e0, t0 + MS(20));
            feed_pair(&st, &cfg, &out, 800, 500, 0, 2, 0x2200, 0x00e0, t0 + MS(40));
            feed(&st, &cfg, &out, 0, 0, 0, 0, 0, t0 + MS(60));
            CHECK(count_events(&out, ALPS_CORE_EVT_BUTTON,
                               ALPS_EVT_MIDDLE_DOWN | ALPS_EVT_MIDDLE_UP) == 1,
                  "a staggered 3-finger tap still clicks");

            /* Recorded palm: 200 ms of z=0 with an unchanged map is contact. */
            alps_core_state_init(&st);
            out.count = 0;
            feed_pair(&st, &cfg, &out, 224, 436, 124, 4, 0x2226, 0x03e6, t0);
            for (i = 1; i <= 10; i++)
                feed_pair(&st, &cfg, &out, 224, 436, 0, 4, 0x2226, 0x03e6, t0 + MS(20 * i));
            CHECK(st.touch_active == 1 && out.count == 0,
                  "a long z=0 run with fingers in the map is not a lift");
        }

        /* A held 3-finger press is released when the finger count changes
         * during z=0, not only when pressure returns or the fingers lift. */
        alps_core_config_vendor_defaults(&cfg);
        cfg.enable_three_press = 1;
        alps_core_state_init(&st);
        out.count = 0;
        for (i = 0; i <= 35; i++)
            feed_pair(&st, &cfg, &out, 800, 500, 80, 3, 0x2240, 0x00e0, t0 + MS(10 * i));
        CHECK(count_events(&out, ALPS_CORE_EVT_BUTTON, ALPS_EVT_MIDDLE_DOWN) == 1 &&
              count_events(&out, ALPS_CORE_EVT_BUTTON, 0) == 1,
              "3-finger press is held");
        feed_pair(&st, &cfg, &out, 800, 500, 0, 3, 0x2240, 0x00e0, t0 + MS(360));
        CHECK(count_events(&out, ALPS_CORE_EVT_BUTTON, 0) == 1,
              "z=0 with three fingers keeps the press held");
        feed_pair(&st, &cfg, &out, 800, 500, 0, 2, 0x2200, 0x00e0, t0 + MS(370));
        CHECK(count_events(&out, ALPS_CORE_EVT_BUTTON, ALPS_EVT_MIDDLE_UP) == 1 &&
              st.touch_active == 1 && st.prev_x == 800,
              "z=0 with two fingers releases the press and keeps the contact");
        feed_pair(&st, &cfg, &out, 800, 500, 80, 3, 0x2240, 0x00e0, t0 + MS(380));
        feed_pair(&st, &cfg, &out, 800, 500, 80, 3, 0x2240, 0x00e0, t0 + MS(1200));
        feed(&st, &cfg, &out, 0, 0, 0, 0, 0, t0 + MS(1210));
        CHECK(count_events(&out, ALPS_CORE_EVT_BUTTON, 0) == 2,
              "one contact gives one press and no tap after the release");

        /* ---- B2: cell mode counts deltas, whole cells, remainder kept. ---- */
        alps_core_config_vendor_defaults(&cfg);
        alps_core_state_init(&st);
        out.count = 0;
        feed(&st, &cfg, &out, 500, 500, 40, 2, 0, t0);
        for (i = 1; i <= 15; i++) {  /* 300 counts of travel, up */
            feed(&st, &cfg, &out, 500, (uint32_t)(500 - 20 * i), 40, 2, 0,
                 t0 + MS(10 * i));
        }
        CHECK(sum_data(&out, ALPS_CORE_EVT_WHEEL) == 4,
              "B2 300 counts of cell travel gives 4 notches (was 62)");
        before = (uint32_t)out.count;
        for (i = 0; i < 20; i++) {   /* resting finger keeps the same spot */
            feed(&st, &cfg, &out, 500, 200, 40, 2, 0, t0 + MS(160 + 10 * i));
        }
        CHECK(out.count == (int)before,
              "B2 resting finger after scrolling emits nothing");

        /* First 35 counts are not lost: the decision packet counts the whole
         * distance from the anchor. */
        alps_core_state_init(&st);
        out.count = 0;
        feed(&st, &cfg, &out, 500, 500, 40, 2, 0, t0);
        feed(&st, &cfg, &out, 500, 465, 40, 2, 0, t0 + MS(10));
        CHECK(sum_data(&out, ALPS_CORE_EVT_WHEEL) == 0,
              "B2 35-count decision packet emits no notch yet");
        feed(&st, &cfg, &out, 500, 390, 40, 2, 0, t0 + MS(20));
        CHECK(sum_data(&out, ALPS_CORE_EVT_WHEEL) == 1,
              "B2 decision distance (35) + 75 gives the first notch");
        feed(&st, &cfg, &out, 500, 315, 40, 2, 0, t0 + MS(30));
        CHECK(sum_data(&out, ALPS_CORE_EVT_WHEEL) == 2,
              "B2 remainder carries: 185 counts give 2 notches");

        /* +-6 count jitter after the axis is decided must not chatter. */
        alps_core_state_init(&st);
        out.count = 0;
        feed(&st, &cfg, &out, 500, 500, 40, 2, 0, t0);
        feed(&st, &cfg, &out, 500, 460, 40, 2, 0, t0 + MS(10));
        before = (uint32_t)out.count;
        for (i = 0; i < 50; i++) {
            feed(&st, &cfg, &out, 500, (i & 1) ? 466u : 460u, 40, 2, 0,
                 t0 + MS(20 + 10 * i));
        }
        CHECK(out.count == (int)before,
              "B2 +-6 count jitter does not chatter");

        /* Slanted vertical scroll (5 across per 40 down) gives no horizontal. */
        alps_core_state_init(&st);
        out.count = 0;
        feed(&st, &cfg, &out, 500, 500, 40, 2, 0, t0);
        feed(&st, &cfg, &out, 505, 460, 40, 2, 0, t0 + MS(10));
        feed(&st, &cfg, &out, 510, 420, 40, 2, 0, t0 + MS(20));
        feed(&st, &cfg, &out, 515, 380, 40, 2, 0, t0 + MS(30));
        feed(&st, &cfg, &out, 520, 340, 40, 2, 0, t0 + MS(40));
        CHECK(st.scroll_axis == 1, "slanted scroll locks the vertical axis");
        CHECK(count_events(&out, ALPS_CORE_EVT_HWHEEL, 0) == 0,
              "slanted vertical scroll gives no horizontal events");
        CHECK(sum_data(&out, ALPS_CORE_EVT_WHEEL) == 2,
              "slanted vertical scroll: 160 counts up give 2 notches");

        /* ---- B3: natural scrolling (invert V) works in cell mode. ---- */
        vcfg = cfg;
        vcfg.scroll_flags = 1u;
        alps_core_state_init(&st);
        out.count = 0;
        feed(&st, &vcfg, &out, 500, 500, 40, 2, 0, t0);
        for (i = 1; i <= 15; i++) {
            feed(&st, &vcfg, &out, 500, (uint32_t)(500 - 20 * i), 40, 2, 0,
                 t0 + MS(10 * i));
        }
        CHECK(sum_data(&out, ALPS_CORE_EVT_WHEEL) == -4,
              "B3 natural scrolling inverts cell-mode wheel direction");

        /* ---- B4: pressure hysteresis when min_contact_z is set. ---- */
        alps_core_config_vendor_defaults(&cfg);
        alps_core_state_init(&st);
        out.count = 0;
        feed(&st, &cfg, &out, 400, 400, 40, 1, 0, t0);
        feed(&st, &cfg, &out, 400, 400, 24, 1, 0, t0 + MS(10));
        CHECK(st.touch_active == 1,
              "B4 z dip from 40 to 24 stays inside one contact");
        feed(&st, &cfg, &out, 400, 400, 40, 1, 0, t0 + MS(20));
        feed(&st, &cfg, &out, 0, 0, 0, 0, 0, t0 + MS(30));
        CHECK(count_events(&out, ALPS_CORE_EVT_BUTTON,
                           ALPS_EVT_LEFT_DOWN | ALPS_EVT_LEFT_UP) == 1,
              "B4 dip and recover is one left tap, not two");
        alps_core_state_init(&st);
        out.count = 0;
        feed(&st, &cfg, &out, 400, 400, 24, 1, 0, t0);
        feed(&st, &cfg, &out, 0, 0, 0, 0, 0, t0 + MS(10));
        CHECK(out.count == 0,
              "B4 z below min_contact_z never starts a contact");
        feed(&st, &cfg, &out, 400, 400, 40, 1, 0, t0 + MS(20));
        feed(&st, &cfg, &out, 400, 400, 24, 1, 0, t0 + MS(30));
        CHECK(st.contact_latched == 1, "B4 latch set while in contact");
        alps_core_reset_transient(&st);
        CHECK(st.contact_latched == 0,
              "B4 reset_transient clears the pressure latch");

        /* ---- B5: pinch is two-finger only and touches no gesture state. ---- */
        alps_core_config_vendor_defaults(&cfg);
        cfg.enable_pinch = 1;
        cfg.enable_three_press = 1;
        alps_core_state_init(&st);
        out.count = 0;
        feed(&st, &cfg, &out, 600, 600, 40, 2, 0, t0);
        feed_pair(&st, &cfg, &out, 600, 600, 40, 2, 0x0003, 0x0001, t0 + MS(10));
        feed_pair(&st, &cfg, &out, 600, 600, 40, 2, 0x0303, 0x0001, t0 + MS(20));
        CHECK(sum_data(&out, ALPS_CORE_EVT_ZOOM) == 2,
              "B5 pinch spread emits two zoom steps at threshold 4");
        CHECK(st.gesture_active == 0 && st.gesture_fingers == 0,
              "B5 pinch does not set 3-finger gesture state");
        feed(&st, &cfg, &out, 0, 0, 0, 0, 0, t0 + MS(30));

        alps_core_state_init(&st);
        out.count = 0;
        feed(&st, &cfg, &out, 600, 600, 40, 3, 0, t0);
        feed_pair(&st, &cfg, &out, 600, 600, 40, 3, 0x0003, 0x0001, t0 + MS(10));
        feed_pair(&st, &cfg, &out, 600, 600, 40, 3, 0x0303, 0x0001, t0 + MS(20));
        CHECK(count_events(&out, ALPS_CORE_EVT_ZOOM, 0) == 0,
              "B5 pinch only considers exactly two fingers");

        /* ---- B5/B6: 3-finger press works with a bitmap present, with
         * pinch both off and on. ---- */
        for (mode = 0; mode < 2; mode++) {
            cfg.enable_pinch = (uint32_t)mode;
            cfg.enable_three_press = 1;
            cfg.enable_three_flick = 0;
            alps_core_state_init(&st);
            out.count = 0;
            feed(&st, &cfg, &out, 600, 600, 40, 3, 0, t0);
            feed_pair(&st, &cfg, &out, 600, 600, 40, 3, 0x0007, 0x0001,
                      t0 + MS(400));
            CHECK(count_events(&out, ALPS_CORE_EVT_BUTTON,
                               ALPS_EVT_MIDDLE_DOWN) == 1,
                  "B5 3-finger press emits middle down with a bitmap present");
            feed(&st, &cfg, &out, 0, 0, 0, 0, 0, t0 + MS(500));
            CHECK(count_events(&out, ALPS_CORE_EVT_BUTTON,
                               ALPS_EVT_MIDDLE_UP) == 1 &&
                  count_events(&out, ALPS_CORE_EVT_BUTTON,
                               ALPS_EVT_MIDDLE_DOWN | ALPS_EVT_MIDDLE_UP) == 0,
                  "B5 3-finger press release emits up and no tap follows");
        }

        /* ---- B6: staggered 1,2,3,1 fingers then lift = one middle click. ---- */
        alps_core_config_vendor_defaults(&cfg);
        alps_core_state_init(&st);
        out.count = 0;
        feed(&st, &cfg, &out, 700, 700, 40, 1, 0, t0);
        feed(&st, &cfg, &out, 700, 700, 40, 2, 0, t0 + MS(20));
        feed(&st, &cfg, &out, 700, 700, 40, 3, 0, t0 + MS(40));
        feed(&st, &cfg, &out, 700, 700, 40, 1, 0, t0 + MS(60));
        feed(&st, &cfg, &out, 0, 0, 0, 0, 0, t0 + MS(80));
        CHECK(count_events(&out, ALPS_CORE_EVT_BUTTON,
                           ALPS_EVT_MIDDLE_DOWN | ALPS_EVT_MIDDLE_UP) == 1,
              "B6 staggered 1-2-3-1 gives exactly one middle click");
        CHECK(count_events(&out, ALPS_CORE_EVT_BUTTON,
                           ALPS_EVT_LEFT_DOWN | ALPS_EVT_LEFT_UP) == 0 &&
              count_events(&out, ALPS_CORE_EVT_BUTTON,
                           ALPS_EVT_RIGHT_DOWN | ALPS_EVT_RIGHT_UP) == 0,
              "B6 staggered taps add no left or right click");

        /* B6 palm protection: a contact that ever had 4 fingers never taps. */
        alps_core_state_init(&st);
        out.count = 0;
        feed(&st, &cfg, &out, 700, 700, 40, 1, 0, t0);
        feed(&st, &cfg, &out, 700, 700, 40, 4, 0, t0 + MS(20));
        feed(&st, &cfg, &out, 700, 700, 40, 1, 0, t0 + MS(40));
        feed(&st, &cfg, &out, 0, 0, 0, 0, 0, t0 + MS(60));
        CHECK(count_events(&out, ALPS_CORE_EVT_BUTTON, 0) == 0,
              "B6 a contact that had 4 fingers never taps");

        /* B5/B6: a 3-finger flick fires its wheel and no tap follows. */
        cfg.enable_three_press = 0;
        cfg.enable_three_flick = 1;
        alps_core_state_init(&st);
        out.count = 0;
        feed(&st, &cfg, &out, 600, 600, 40, 3, 0, t0);
        feed(&st, &cfg, &out, 600, 500, 40, 3, 0, t0 + MS(50));
        feed(&st, &cfg, &out, 0, 0, 0, 0, 0, t0 + MS(60));
        CHECK(sum_data(&out, ALPS_CORE_EVT_WHEEL) == 5,
              "B6 3-finger flick still fires 5 notches");
        CHECK(count_events(&out, ALPS_CORE_EVT_BUTTON,
                           ALPS_EVT_MIDDLE_DOWN | ALPS_EVT_MIDDLE_UP) == 0,
              "B6 flick suppresses the tap");
        cfg.enable_three_flick = 0;

        /* ---- B7: palm latch silences movement, scroll and clicks. ---- */
        alps_core_state_init(&st);
        out.count = 0;
        feed(&st, &cfg, &out, 600, 600, 40, 3, 0, t0);
        feed_pair(&st, &cfg, &out, 600, 600, 40, 3, 0x3FFF, 0x0000, t0 + MS(10));
        feed_pair(&st, &cfg, &out, 600, 600, 40, 3, 0x3FFF, 0x0000, t0 + MS(1300));
        CHECK(st.palm_active == 1, "B7 sustained wide contact latches palm");
        feed(&st, &cfg, &out, 600, 520, 40, 1, 0, t0 + MS(1400));
        feed(&st, &cfg, &out, 600, 460, 40, 3, 0, t0 + MS(1420));
        feed(&st, &cfg, &out, 600, 380, 40, 3, 0, t0 + MS(1425)); /* 3-finger drag */
        feed(&st, &cfg, &out, 600, 380, 40, 2, 0, t0 + MS(1440));
        feed(&st, &cfg, &out, 600, 460, 40, 1, 1, t0 + MS(1460));   /* button */
        feed(&st, &cfg, &out, 600, 460, 40, 1, 0, t0 + MS(1480));
        feed(&st, &cfg, &out, 0, 0, 0, 0, 0, t0 + MS(1500));    /* lift */
        CHECK(count_events(&out, ALPS_CORE_EVT_MOVE, 0) == 0,
              "B7 palm emits no pointer movement, even when a finger remains");
        CHECK(count_events(&out, ALPS_CORE_EVT_WHEEL, 0) == 0 &&
              count_events(&out, ALPS_CORE_EVT_HWHEEL, 0) == 0,
              "B7 3-finger-wide palm does not fall through to scrolling");
        CHECK(count_events(&out, ALPS_CORE_EVT_BUTTON, ALPS_EVT_LEFT_DOWN) == 1,
              "B7 physical button still passes through a palm");
        CHECK(count_events(&out, ALPS_CORE_EVT_BUTTON,
                           ALPS_EVT_LEFT_DOWN | ALPS_EVT_LEFT_UP) == 0 &&
              count_events(&out, ALPS_CORE_EVT_BUTTON,
                           ALPS_EVT_MIDDLE_DOWN | ALPS_EVT_MIDDLE_UP) == 0,
              "B7 palm that ends on one finger does not click");

        /* ---- B8: 3 -> 2 -> 1 fingers drift neither scrolls nor moves. ---- */
        alps_core_config_vendor_defaults(&cfg);
        alps_core_state_init(&st);
        out.count = 0;
        feed(&st, &cfg, &out, 800, 800, 40, 3, 0, t0);
        feed(&st, &cfg, &out, 800, 800, 40, 3, 0, t0 + MS(10));
        feed(&st, &cfg, &out, 800, 700, 40, 2, 0, t0 + MS(20));
        feed(&st, &cfg, &out, 800, 600, 40, 2, 0, t0 + MS(30));
        feed(&st, &cfg, &out, 800, 600, 40, 1, 0, t0 + MS(35));
        CHECK(count_events(&out, ALPS_CORE_EVT_WHEEL, 0) == 0 &&
              count_events(&out, ALPS_CORE_EVT_MOVE, 0) == 0,
              "B8 3->2->1 finger drift neither scrolls nor moves the pointer");
        feed(&st, &cfg, &out, 0, 0, 0, 0, 0, t0 + MS(40));
        CHECK(count_events(&out, ALPS_CORE_EVT_BUTTON, 0) == 0,
              "B8 the drifted contact does not click on lift");
        alps_core_state_init(&st);
        out.count = 0;
        feed(&st, &cfg, &out, 800, 800, 40, 3, 0, t0);
        feed(&st, &cfg, &out, 800, 700, 40, 3, 0, t0 + MS(10));
        feed(&st, &cfg, &out, 800, 600, 40, 3, 0, t0 + MS(20));
        CHECK(sum_data(&out, ALPS_CORE_EVT_WHEEL) == 0,
              "B8 3-finger drag with 3-finger gestures disabled does not scroll");

        /* ---- Press, staggered lift (3 -> 2 -> 0), then a second press. The
         * first press must release once and must not disable later ones. ---- */
        cfg.enable_three_press = 1;
        alps_core_state_init(&st);
        out.count = 0;
        for (i = 0; i < 2; i++) {
            uint64_t t = t0 + MS(2000) * (uint64_t)i;
            feed(&st, &cfg, &out, 800, 800, 40, 3, 0, t);
            feed(&st, &cfg, &out, 800, 800, 40, 3, 0, t + MS(400));
            feed(&st, &cfg, &out, 800, 800, 40, 2, 0, t + MS(420));
            feed(&st, &cfg, &out, 0, 0, 0, 0, 0, t + MS(440));
        }
        CHECK(count_events(&out, ALPS_CORE_EVT_BUTTON, ALPS_EVT_MIDDLE_DOWN) == 2 &&
              count_events(&out, ALPS_CORE_EVT_BUTTON, ALPS_EVT_MIDDLE_UP) == 2,
              "3-finger press still works after an earlier staggered lift");
        CHECK(out.count == 4, "staggered lifts after a press add no other events");
    }

    /* ---- 6. Capture ring: which entries the ISR may have overwritten ---- */
    CHECK(capture_ring_overwritten(0, 0, 8) == 0 &&
          capture_ring_overwritten(5, 12, 8) == 0,
          "ring: up to size - 1 unread entries are intact");
    CHECK(capture_ring_overwritten(5, 13, 8) == 1,
          "ring: a full ring may lose its oldest entry to the store in progress");
    CHECK(capture_ring_overwritten(5, 113, 8) == 101,
          "ring: a reader far behind loses all but size - 1");
    CHECK(capture_ring_overwritten(0xFFFFFFFEu, 2u, 8) == 0 &&
          capture_ring_overwritten(0xFFFFFFFEu, 7u, 8) == 2,
          "ring: the count may wrap");

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
