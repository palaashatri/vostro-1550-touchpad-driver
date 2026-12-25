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

static int failures = 0;
static int checks = 0;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); } \
} while (0)

typedef struct {
    alps_core_event_t ev[64];
    int count;
} sink_t;

static void collect(void *user, const alps_core_event_t *ev)
{
    sink_t *s = (sink_t *)user;
    if (s->count < 64) s->ev[s->count++] = *ev;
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
    pkt = make_pos(200, 200, 0, 0, 0, 0);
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
    pkt = make_pos(200, 200, 0, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 1, t0 + 20000ULL, collect, &out);
    out.count = 0;
    pkt = make_pos(200, 200, 20, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 1, t0 + 30000ULL, collect, &out);
    pkt = make_pos(200, 200, 0, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 1, t0 + 40000ULL, collect, &out);
    CHECK(!has_event(&out, ALPS_CORE_EVT_BUTTON,
                     ALPS_EVT_LEFT_DOWN | ALPS_EVT_LEFT_UP, 0),
          "no double tap inside post-gesture lockout");

    /* 2-finger tap -> right click; 3-finger tap -> middle click. */
    alps_core_state_init(&st);
    out.count = 0;
    pkt = make_pos(300, 300, 20, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 2, t0, collect, &out);
    pkt = make_pos(300, 300, 0, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 1, t0 + 20000ULL, collect, &out);
    CHECK(has_event(&out, ALPS_CORE_EVT_BUTTON,
                    ALPS_EVT_RIGHT_DOWN | ALPS_EVT_RIGHT_UP, 0),
          "2-finger tap -> right click");
    alps_core_state_init(&st);
    out.count = 0;
    pkt = make_pos(300, 300, 20, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 3, t0, collect, &out);
    pkt = make_pos(300, 300, 0, 0, 0, 0);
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
    pkt = make_pos(420, 420, 0, 0, 0, 0);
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
    CHECK(has_event(&out, ALPS_CORE_EVT_WHEEL, ALPS_EVT_WHEEL, 2),
          "cell-quantized vertical wheel emitted (120 counts / 75 cell)");
    CHECK(!has_event(&out, ALPS_CORE_EVT_HWHEEL, 0, 0),
          "no horizontal wheel while vertical axis locked");

    /* Scroll-lock hold: quick lift and re-touch keeps the axis. */
    pkt = make_pos(500, 380, 0, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 0, t0 + 30000ULL, collect, &out);
    pkt = make_pos(500, 380, 40, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 2, t0 + 40000ULL, collect, &out);
    CHECK(st.scroll_axis == 1, "scroll lock preserves axis across quick lift");

    /* ---- 4. M6 gestures (opt-in under vendor defaults) ---- */
    alps_core_config_vendor_defaults(&cfg);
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
    pkt = make_pos(600, 600, 0, 0, 0, 0);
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
    pkt = make_pos(600, 500, 0, 0, 0, 0);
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
    pkt = make_pos(600, 600, 0, 0, 0, 0);
    alps_core_process_packet(&st, &cfg, &pkt, 0, t0 + 20000ULL, collect, &out);
    CHECK(!has_event(&out, ALPS_CORE_EVT_BUTTON,
                     ALPS_EVT_MIDDLE_DOWN | ALPS_EVT_MIDDLE_UP, 0),
          "palm contact does not emit phantom middle click");
    CHECK(!has_event(&out, ALPS_CORE_EVT_BUTTON, ALPS_EVT_MIDDLE_DOWN, 0),
          "palm contact does not emit 3Press down");

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
