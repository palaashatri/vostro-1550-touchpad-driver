/*
 * replay_tests.c - record/replay harness for raw pad byte logs (M1/M2).
 *
 * Usage:
 *   replay_tests.exe                 -> built-in synthetic stream self-test
 *   replay_tests.exe <capture.bin>   -> replay a tools/capture-pad.ps1 log
 *
 * Capture record format (16 bytes): uint64 KeQueryInterruptTime ticks,
 * uint8 byte, 7 pad bytes. Packets are 6-byte ALPS v3 (vendor decode when
 * ALPS_DECODE_VENDOR_V3 is set) and decoded events are counted/summarised.
 */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS /* MSVC CRT deprecates fopen(); C99 portable */
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../driver/shared/alps_core.h"

typedef struct {
    uint32_t moves, buttons, wheels, hwheels, zooms;
    int32_t wheel_sum, hwheel_sum;
    int32_t dx_sum, dy_sum;
    uint32_t clicks;
    uint32_t middle_clicks;
    uint32_t last_button_flags;
} stats_t;

static uint64_t replay_base_ticks = 0;
static uint32_t replay_segment = 0;
static stats_t seg_stats[6];

static void accumulate(stats_t *s, const alps_core_event_t *ev)
{
    switch (ev->kind) {
    case ALPS_CORE_EVT_MOVE:
        s->moves++;
        s->dx_sum += ev->dx;
        s->dy_sum += ev->dy;
        break;
    case ALPS_CORE_EVT_BUTTON:
        s->buttons++;
        if ((ev->button_flags & (ALPS_EVT_LEFT_DOWN | ALPS_EVT_LEFT_UP)) ==
            (ALPS_EVT_LEFT_DOWN | ALPS_EVT_LEFT_UP)) s->clicks++;
        if ((ev->button_flags & (ALPS_EVT_MIDDLE_DOWN | ALPS_EVT_MIDDLE_UP)) ==
            (ALPS_EVT_MIDDLE_DOWN | ALPS_EVT_MIDDLE_UP)) s->middle_clicks++;
        break;
    case ALPS_CORE_EVT_WHEEL:
        s->wheels++;
        s->wheel_sum += ev->data;
        break;
    case ALPS_CORE_EVT_HWHEEL:
        s->hwheels++;
        s->hwheel_sum += ev->data;
        break;
    case ALPS_CORE_EVT_ZOOM:
        s->zooms += (ev->data > 0) ? (uint32_t)ev->data : 1u;
        break;
    }
    s->last_button_flags = ev->button_flags;
}

static void count_event(void *user, const alps_core_event_t *ev)
{
    stats_t *s = (stats_t *)user;
    accumulate(s, ev);
    if (replay_base_ticks != 0 && replay_segment < 6)
        accumulate(&seg_stats[replay_segment], ev);
}

/* Simple 6-byte collector equivalent to vendor FUN_00023788 sync rules. */
typedef struct {
    uint8_t p[6];
    uint32_t len;
    uint32_t sync_errors;
} collector_t;

static int collect_byte(collector_t *c, uint8_t b, alps_packet_t *out,
                        uint32_t flags)
{
    if (c->len == 0) {
        if ((b & 0x8f) != 0x8f) {
            c->sync_errors++;
            return 0;
        }
    } else if (b & 0x80) {
        c->len = 0;
        c->sync_errors++;
        if ((b & 0x8f) == 0x8f) c->p[c->len++] = b;
        return 0;
    }
    c->p[c->len++] = b;
    if (c->len < 6) return 0;
    c->len = 0;
    return alps_decode_ex(ALPS_PROTO_V3, flags, c->p, 6, out);
}

static int failures = 0;
static int checks = 0;
#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); } \
} while (0)

static int run_synthetic(void)
{
    alps_core_config_t cfg;
    alps_core_state_t st;
    collector_t col;
    stats_t stats;
    alps_packet_t pkt;
    /* Position (x=0x100,y=0x100,z=0x20), then move to x=0x140,
     * then 2-finger scroll up 160 counts, then lift. */
    const uint8_t stream[] = {
        0x9F, 0x10, 0x10, 0x00, 0x01, 0x10,
        0x9F, 0x14, 0x10, 0x00, 0x01, 0x10,
        0x9F, 0x14, 0x10, 0x00, 0x41, 0x10, /* multi_touch -> bitmap follows */
        0x8F, 0x00, 0x00, 0x0F, 0x00, 0x41, /* 2-finger bitmap */
        0x9F, 0x14, 0x08, 0x00, 0x01, 0x10, /* 2-finger scroll starts */
        0x9F, 0x14, 0x00, 0x00, 0x01, 0x10, /* y decreases further -> wheel */
        0x9F, 0x14, 0x00, 0x00, 0x01, 0x00  /* lift z=0 */
    };
    uint32_t i;
    int got_bitmap = 0;
    uint64_t t = 10000000ULL;
    alps_packet_t pending_pos;
    uint32_t pending = 0, sticky_fingers = 0;

    alps_core_config_init(&cfg);
    alps_core_state_init(&st);
    memset(&col, 0, sizeof(col));
    memset(&stats, 0, sizeof(stats));

    for (i = 0; i < sizeof(stream); i++) {
        if (!collect_byte(&col, stream[i], &pkt, ALPS_DECODE_VENDOR_V3))
            continue;
        if (pkt.kind == ALPS_PACKET_BITMAP) {
            got_bitmap = 1;
            sticky_fingers = pkt.fingers;
            if (pending) {
                uint32_t fingers = pkt.fingers;
                uint32_t runs = alps_v3_bitmap_finger_count(pkt.x_map, pkt.y_map);
                if (runs > fingers) fingers = runs;
                alps_core_process_packet(&st, &cfg, &pending_pos, fingers,
                                         t, count_event, &stats);
                pending = 0;
                t += 10000ULL;
            }
            continue;
        }
        if (pkt.z == 0) sticky_fingers = 0;
        if (pkt.multi_touch) {
            pending_pos = pkt;
            pending = 1;
            continue;
        }
        alps_core_process_packet(&st, &cfg, &pkt, sticky_fingers,
                                 t, count_event, &stats);
        t += 10000ULL;
    }
    CHECK(got_bitmap == 1, "synthetic stream contained a bitmap packet");
    CHECK(stats.moves >= 1, "synthetic stream produced pointer motion");
    CHECK(stats.wheels >= 1 && stats.wheel_sum > 0,
          "synthetic stream produced upward wheel notch");
    CHECK(col.sync_errors == 0, "synthetic stream had no sync errors");
    return failures ? 1 : 0;
}

static int replay_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    unsigned char rec[16];
    alps_core_config_t cfg;
    alps_core_state_t st;
    collector_t col;
    stats_t stats;
    alps_packet_t pkt, pending_pos;
    uint32_t pending = 0, sticky_fingers = 0;
    uint64_t records = 0;
    uint64_t last_ticks = 0;
    int i;

    if (!f) { perror(path); return 2; }
    memset(seg_stats, 0, sizeof(seg_stats));
    replay_base_ticks = 0;
    replay_segment = 0;
    alps_core_config_vendor_defaults(&cfg); /* matches live VendorParity=1 */
    alps_core_state_init(&st);
    memset(&col, 0, sizeof(col));
    memset(&stats, 0, sizeof(stats));

    while (fread(rec, 1, sizeof(rec), f) == sizeof(rec)) {
        uint64_t ticks;
        memcpy(&ticks, rec, sizeof(ticks));
        if (replay_base_ticks == 0) replay_base_ticks = ticks;
        replay_segment = (uint32_t)((ticks - replay_base_ticks) / 150000000ULL);
        if (replay_segment > 5) replay_segment = 5;
        records++;
        if (collect_byte(&col, rec[8], &pkt, ALPS_DECODE_VENDOR_V3)) {
            if (pkt.kind == ALPS_PACKET_BITMAP) {
                sticky_fingers = pkt.fingers;
                if (pending) {
                    uint32_t fingers = pkt.fingers;
                    uint32_t runs = alps_v3_bitmap_finger_count(pkt.x_map, pkt.y_map);
                    if (runs > fingers) fingers = runs;
                    alps_core_process_packet(&st, &cfg, &pending_pos, fingers,
                                             ticks ? ticks : last_ticks,
                                             count_event, &stats);
                    pending = 0;
                }
            } else if (pkt.kind == ALPS_PACKET_POSITION) {
                if (pkt.z == 0) sticky_fingers = 0;
                if (pkt.multi_touch) {
                    pending_pos = pkt;
                    pending = 1;
                } else {
                    alps_core_process_packet(&st, &cfg, &pkt, sticky_fingers,
                                             ticks ? ticks : last_ticks,
                                             count_event, &stats);
                }
            }
        }
        last_ticks = ticks;
    }
    fclose(f);
    printf("{\"file\":\"%s\",\"records\":%llu,\"moves\":%u,\"clicks\":%u,"
           "\"wheels\":%u,\"wheel_sum\":%d,\"hwheels\":%u,\"hwheel_sum\":%d,"
           "\"zooms\":%u,\"dx_sum\":%d,\"dy_sum\":%d,\"segments\":[",
           path, (unsigned long long)records, stats.moves, stats.clicks,
           stats.wheels, stats.wheel_sum, stats.hwheels, stats.hwheel_sum,
           stats.zooms, stats.dx_sum, stats.dy_sum);
    for (i = 0; i < 6; i++) {
        stats_t *g = &seg_stats[i];
        printf("%s{\"s\":%d,\"moves\":%u,\"clicks\":%u,\"middle\":%u,"
               "\"wheels\":%u,\"wheel_sum\":%d,\"hwheels\":%u,\"hwheel_sum\":%d,"
               "\"zooms\":%u}", i ? "," : "", i + 1, g->moves, g->clicks,
               g->middle_clicks, g->wheels, g->wheel_sum,
               g->hwheels, g->hwheel_sum, g->zooms);
    }
    printf("]}\n");
    return 0;
}

int main(int argc, char **argv)
{
    int rc = argc > 1 ? replay_file(argv[1]) : run_synthetic();
    if (argc <= 1)
        printf("%d checks, %d failures\n", checks, failures);
    return rc;
}
