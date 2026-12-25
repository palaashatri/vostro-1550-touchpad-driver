/*
 * replay_tests.c - record/replay harness for raw pad byte logs (M1/M2).
 *
 * Usage:
 *   replay_tests.exe                          -> built-in synthetic stream self-test
 *   replay_tests.exe [--vendor|--legacy] <capture.bin>
 *                                             -> replay a capture, print a JSON summary
 *   replay_tests.exe --check [--vendor|--legacy] <capture.bin>
 *                                             -> replay and check objective bounds;
 *                                                exit 1 when a bound fails, 3 when
 *                                                evidence for one is missing
 *
 * --vendor (default) uses alps_core_config_vendor_defaults (the vendor-aligned
 * tuning, the same as the driver with VendorParity=1). --legacy uses
 * alps_core_config_init (the driver with VendorParity=0, its default).
 *
 * Capture record format (16 bytes, tools/capture-pad.ps1): uint64
 * KeQueryInterruptTime ticks, uint8 byte, 7 pad bytes. Pad bytes 0..3 hold the
 * cumulative lost-byte count (little endian); older recordings have zeros.
 *
 * Packet pairing follows the driver (ReportPosition in Dll0508Filter.c): a
 * position packet with multi_touch waits for the bitmap packet after it, and
 * the pair is processed with alps_core_process_pair. A position packet without
 * a bitmap is processed with fingers = 0 (alps_core_process_packet).
 *
 * The recorder's manifest (same name, .json) gives the cue times
 * (segment_starts_s, counted from start_ticks when present, else from the
 * first record) and the bytes lost since the recording began (lost_bytes). It
 * is used only when its record count matches the capture. Without it, loss is
 * known only while the driver's counter is still 0, and the segment checks are
 * skipped. People lag the cue, so segment boundaries are approximate. The cue
 * times of tests/fixtures/gestures.bin come from evidence/guided-capture.log.
 */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS /* MSVC CRT deprecates fopen(); C99 portable */
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../driver/shared/alps_core.h"

#define SEGMENTS 6
#define RECORD_BYTES 16

#define TICKS_PER_SECOND 10000000.0 /* 100 ns ticks */
/* --check needs at least 5 s of the last (palm) segment. */
#define MIN_LAST_SEGMENT_TICKS 50000000ULL

typedef struct {
    uint32_t moves;
    int32_t dx_sum, dy_sum;
    uint32_t left_taps;         /* one BUTTON event with LEFT down and up */
    uint32_t right_taps;
    uint32_t middle_taps;
    uint32_t middle_presses;    /* MIDDLE down without up (3-finger press) */
    uint32_t wheels;            /* vertical wheel events */
    int32_t wheel_sum;          /* signed notches, + = up */
    uint32_t wheel_abs;         /* absolute notches */
    uint32_t hwheels;           /* horizontal wheel events */
    int32_t hwheel_sum;         /* signed notches, + = right */
    uint32_t hwheel_abs;
    uint32_t zoom_in;           /* pinch steps, spread */
    uint32_t zoom_out;          /* pinch steps, pinch */
} stats_t;

typedef struct {
    stats_t total;
    stats_t seg[SEGMENTS];
    uint32_t segment;           /* current segment index (0-based) */
    int in_segments;            /* 0 for the synthetic stream */
    uint32_t bitmaps;           /* bitmap packets decoded */
} run_t;

static uint32_t abs_data(int32_t v)
{
    return (v < 0) ? (uint32_t)(-v) : (uint32_t)v;
}

static void accumulate(stats_t *s, const alps_core_event_t *ev)
{
    switch (ev->kind) {
    case ALPS_CORE_EVT_MOVE:
        s->moves++;
        s->dx_sum += ev->dx;
        s->dy_sum += ev->dy;
        break;
    case ALPS_CORE_EVT_BUTTON:
        if ((ev->button_flags & (ALPS_EVT_LEFT_DOWN | ALPS_EVT_LEFT_UP)) ==
            (ALPS_EVT_LEFT_DOWN | ALPS_EVT_LEFT_UP)) s->left_taps++;
        if ((ev->button_flags & (ALPS_EVT_RIGHT_DOWN | ALPS_EVT_RIGHT_UP)) ==
            (ALPS_EVT_RIGHT_DOWN | ALPS_EVT_RIGHT_UP)) s->right_taps++;
        if ((ev->button_flags & (ALPS_EVT_MIDDLE_DOWN | ALPS_EVT_MIDDLE_UP)) ==
            (ALPS_EVT_MIDDLE_DOWN | ALPS_EVT_MIDDLE_UP)) {
            s->middle_taps++;
        } else if (ev->button_flags & ALPS_EVT_MIDDLE_DOWN) {
            s->middle_presses++;
        }
        break;
    case ALPS_CORE_EVT_WHEEL:
        s->wheels++;
        s->wheel_sum += ev->data;
        s->wheel_abs += abs_data(ev->data);
        break;
    case ALPS_CORE_EVT_HWHEEL:
        s->hwheels++;
        s->hwheel_sum += ev->data;
        s->hwheel_abs += abs_data(ev->data);
        break;
    case ALPS_CORE_EVT_ZOOM:
        if (ev->data > 0) s->zoom_in++;
        else if (ev->data < 0) s->zoom_out++;
        break;
    }
}

static void count_event(void *user, const alps_core_event_t *ev)
{
    run_t *r = (run_t *)user;
    accumulate(&r->total, ev);
    if (r->in_segments) accumulate(&r->seg[r->segment], ev);
}

/* What the recorder saved next to a capture. */
typedef struct {
    int has_records, has_lost, has_start, has_segments;
    uint64_t records, lost, start_ticks;
    uint64_t seg_start[SEGMENTS];
} manifest_t;

/* Text after "key": in the manifest, or NULL. The recorders write flat JSON
 * with unique keys, so no JSON parser is needed. */
static const char *manifest_value(const char *text, const char *key)
{
    size_t n = strlen(key);
    const char *p = text;
    while ((p = strchr(p, '"')) != NULL) {
        p++;
        if (strncmp(p, key, n) == 0 && p[n] == '"') {
            p += n + 1;
            p += strspn(p, " \t\r\n");
            if (*p == ':') return p + 1 + strspn(p + 1, " \t\r\n");
        }
    }
    return NULL;
}

static int manifest_u64(const char *text, const char *key, uint64_t *out)
{
    const char *p = manifest_value(text, key);
    if (p == NULL || *p < '0' || *p > '9') return 0; /* missing or null */
    *out = strtoull(p, NULL, 10);
    return 1;
}

static void read_manifest(const char *capture, manifest_t *m)
{
    static char text[65536];
    char path[1024];
    const char *p;
    size_t n = strlen(capture);
    FILE *f;
    int i;

    memset(m, 0, sizeof(*m));
    if (n < 4 || n + 2 > sizeof(path) || strcmp(capture + n - 4, ".bin") != 0) return;
    memcpy(path, capture, n - 4);
    memcpy(path + n - 4, ".json", 6);
    f = fopen(path, "rb");
    if (!f) return;
    n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = '\0';

    m->has_records = manifest_u64(text, "records", &m->records);
    m->has_lost = manifest_u64(text, "lost_bytes", &m->lost);
    m->has_start = manifest_u64(text, "start_ticks", &m->start_ticks);
    p = manifest_value(text, "segment_starts_s");
    if (p == NULL || *p++ != '[') return;
    for (i = 0; i < SEGMENTS; i++) {
        char *end;
        double s = strtod(p, &end);
        if (end == p || s < 0.0 || s > 86400.0) return;
        m->seg_start[i] = (uint64_t)(s * TICKS_PER_SECOND);
        if (i > 0 && m->seg_start[i] <= m->seg_start[i - 1]) return;
        p = end + strspn(end, " \t\r\n,");
    }
    m->has_segments = (*p == ']');
}

static uint32_t segment_of(const manifest_t *m, uint64_t elapsed_ticks)
{
    uint32_t s = 0, i;
    for (i = 1; i < SEGMENTS; i++) {
        if (elapsed_ticks >= m->seg_start[i]) s = i;
    }
    return s;
}

/* Byte collector: 6-byte ALPS v3 framing (vendor decode, see alps_decoder.h). */
typedef struct {
    uint8_t p[6];
    uint32_t len;
    uint32_t sync_errors;
} collector_t;

static int collect_byte(collector_t *c, uint8_t b, alps_packet_t *out)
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
    return alps_decode_ex(ALPS_PROTO_V3, ALPS_DECODE_VENDOR_V3, c->p, 6, out);
}

/* One decoded pad stream, paired the way the driver pairs packets. */
typedef struct {
    alps_core_config_t cfg;
    alps_core_state_t st;
    collector_t col;
    alps_packet_t pending_pos;
    uint32_t pending;
    run_t *run;
} replay_t;

static void replay_init(replay_t *r, int legacy, run_t *run)
{
    if (legacy) alps_core_config_init(&r->cfg);
    else alps_core_config_vendor_defaults(&r->cfg);
    alps_core_state_init(&r->st);
    memset(&r->col, 0, sizeof(r->col));
    r->pending = 0;
    r->run = run;
}

static void replay_byte(replay_t *r, uint8_t b, uint64_t ticks)
{
    alps_packet_t pkt;
    if (!collect_byte(&r->col, b, &pkt)) return;

    if (pkt.kind == ALPS_PACKET_BITMAP) {
        r->run->bitmaps++;
        if (r->pending) {
            uint32_t fingers = pkt.fingers;
            uint32_t runs = alps_v3_bitmap_finger_count(pkt.x_map, pkt.y_map);
            if (runs > fingers) fingers = runs;
            alps_core_process_pair(&r->st, &r->cfg, &r->pending_pos, fingers,
                                   &pkt, ticks, count_event, r->run);
            r->pending = 0;
        }
        return;
    }
    if (pkt.kind != ALPS_PACKET_POSITION) {
        r->pending = 0;     /* trackstick: swallowed, pairing cleared */
        return;
    }
    if (pkt.multi_touch) {
        r->pending_pos = pkt;
        r->pending = 1;
        return;
    }
    r->pending = 0;
    alps_core_process_packet(&r->st, &r->cfg, &pkt, 0, ticks,
                             count_event, r->run);
}

static int failures = 0;
static int checks = 0;
#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); } \
} while (0)

static int run_synthetic(void)
{
    /* Packets with the multi_touch bit (p4 bit 6) are followed by a bitmap,
     * as on the pad. Position packets without it carry no finger count. */
    const uint8_t stream[] = {
        0x9F, 0x10, 0x10, 0x00, 0x01, 0x10, /* 1-finger contact at x=0x100 */
        0x9F, 0x14, 0x10, 0x00, 0x01, 0x10, /* 1-finger move +x */
        0x9F, 0x14, 0x10, 0x00, 0x41, 0x10, /* multi_touch -> bitmap follows */
        0x8F, 0x00, 0x00, 0x0F, 0x00, 0x41, /* 2-finger bitmap */
        0x9F, 0x14, 0x08, 0x00, 0x41, 0x10, /* 2-finger contact moves up */
        0x8F, 0x00, 0x00, 0x0F, 0x00, 0x41, /* bitmap */
        0x9F, 0x14, 0x00, 0x00, 0x41, 0x10, /* 2-finger, y keeps moving up */
        0x8F, 0x00, 0x00, 0x0F, 0x00, 0x41, /* bitmap */
        0x8F, 0x00, 0x00, 0x00, 0x00, 0x00  /* lift: x = y = z = 0 */
    };
    replay_t r;
    run_t run;
    uint32_t i;
    uint64_t t = 10000000ULL;

    memset(&run, 0, sizeof(run));
    run.in_segments = 0;
    /* Legacy tuning: the synthetic checks were written before vendor tuning. */
    replay_init(&r, 1, &run);
    for (i = 0; i < sizeof(stream); i++) {
        replay_byte(&r, stream[i], t);
        t += 10000ULL;
    }
    CHECK(run.bitmaps == 3, "synthetic stream contained three bitmap packets");
    CHECK(run.total.moves >= 1, "synthetic stream produced pointer motion");
    CHECK(run.total.wheels >= 1 && run.total.wheel_sum > 0,
          "synthetic stream produced upward wheel notch");
    CHECK(r.col.sync_errors == 0, "synthetic stream had no sync errors");
    return failures ? 1 : 0;
}

static void print_stats(const stats_t *s)
{
    printf("\"moves\":%u,\"dx_sum\":%d,\"dy_sum\":%d,"
           "\"left_taps\":%u,\"right_taps\":%u,\"middle_taps\":%u,"
           "\"middle_presses\":%u,"
           "\"wheels\":%u,\"wheel_sum\":%d,\"wheel_abs\":%u,"
           "\"hwheels\":%u,\"hwheel_sum\":%d,\"hwheel_abs\":%u,"
           "\"zoom_in\":%u,\"zoom_out\":%u",
           s->moves, s->dx_sum, s->dy_sum,
           s->left_taps, s->right_taps, s->middle_taps,
           s->middle_presses,
           s->wheels, s->wheel_sum, s->wheel_abs,
           s->hwheels, s->hwheel_sum, s->hwheel_abs,
           s->zoom_in, s->zoom_out);
}

static uint32_t le32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int replay_file(const char *path, int legacy, int check)
{
    FILE *f = fopen(path, "rb");
    unsigned char rec[RECORD_BYTES];
    replay_t r;
    run_t run;
    uint64_t records = 0, base = 0;
    uint32_t first_lost = 0, last_lost = 0;
    uint64_t lost;
    int lost_known;
    manifest_t m;
    uint64_t seg_records[SEGMENTS] = { 0 };
    uint64_t elapsed = 0;
    size_t got;
    int have_base = 0, i;

    if (!f) { perror(path); return 2; }
    /* A manifest for another recording proves nothing about this one. */
    read_manifest(path, &m);
    while (fread(rec, 1, sizeof(rec), f) == sizeof(rec)) records++;
    rewind(f);
    if (!m.has_records || m.records != records) memset(&m, 0, sizeof(m));
    records = 0;

    memset(&run, 0, sizeof(run));
    run.in_segments = m.has_segments;
    replay_init(&r, legacy, &run);

    while ((got = fread(rec, 1, sizeof(rec), f)) == sizeof(rec)) {
        uint64_t ticks;
        memcpy(&ticks, rec, sizeof(ticks));
        if (!have_base) {
            base = m.has_start ? m.start_ticks : ticks;
            have_base = 1;
            first_lost = le32(rec + 9);
        }
        last_lost = le32(rec + 9);
        elapsed = (ticks > base) ? ticks - base : 0;
        if (m.has_segments) {
            run.segment = segment_of(&m, elapsed);
            seg_records[run.segment]++;
        }
        records++;
        replay_byte(&r, rec[8], ticks);
    }
    fclose(f);

    /* The counter is cumulative since the driver loaded. The records show only
     * the loss between them; the manifest also covers the time before the
     * first one. A counter still at 0 means that nothing was ever lost. */
    lost = (uint32_t)(last_lost - first_lost);
    lost_known = m.has_lost || lost > 0 || (records > 0 && last_lost == 0);
    if (m.has_lost && m.lost > lost) lost = m.lost;

    printf("{\"file\":\"%s\",\"config\":\"%s\",\"records\":%llu,"
           "\"sync_errors\":%u,\"lost_bytes\":",
           path, legacy ? "legacy" : "vendor", (unsigned long long)records,
           r.col.sync_errors);
    if (lost_known) printf("%llu,", (unsigned long long)lost);
    else printf("null,");
    printf("\"total\":{");
    print_stats(&run.total);
    printf("},\"segments\":[");
    for (i = 0; m.has_segments && i < SEGMENTS; i++) {
        printf("%s{\"s\":%d,", i ? "," : "", i + 1);
        print_stats(&run.seg[i]);
        printf("}");
    }
    printf("]}\n");

    if (check) {
        /* Objective bounds only (see the file header). Thresholds are not
         * tuned here; a failing bound is a real finding. */
        stats_t *s6 = &run.seg[5];
        stats_t *s1 = &run.seg[0];
        stats_t *s2 = &run.seg[1];
        int covered = 1, unknown = 0;

        /* An empty or cut-off capture would pass every bound below, because
         * nothing in it can produce a wrong event. */
        for (i = 0; i < SEGMENTS; i++) {
            if (seg_records[i] == 0) covered = 0;
        }
        CHECK(records > 0, "the capture is not empty");
        CHECK(got == 0, "the capture ends on a complete record");
        if (lost_known) {
            CHECK(lost == 0, "no bytes were lost during the capture");
        } else {
            unknown++;
            fprintf(stderr, "UNKNOWN: no loss count from the recorder for this capture\n");
        }
        CHECK(r.col.sync_errors == 0, "no sync errors in the capture");
        CHECK(run.total.zoom_in + run.total.zoom_out == 0,
              "no zoom events in the capture");
        if (m.has_segments) {
            CHECK(covered && elapsed >= m.seg_start[SEGMENTS - 1] +
                                        MIN_LAST_SEGMENT_TICKS,
                  "the capture covers all segments, with 5 s or more of the last");
            CHECK(s6->left_taps + s6->right_taps + s6->middle_taps + s6->middle_presses == 0,
                  "segment 6 (palm) has no clicks");
            CHECK(s6->wheels + s6->hwheels == 0,
                  "segment 6 (palm) has no wheel events");
            CHECK(s1->wheels + s1->hwheels + s2->wheels + s2->hwheels == 0,
                  "segments 1-2 have no wheel events");
        } else {
            unknown++;
            fprintf(stderr, "UNKNOWN: no cue times for this capture, segment checks skipped\n");
        }
        printf("%s: %d checks, %d failures, %d unknown\n", path, checks, failures, unknown);
        return failures ? 1 : (unknown ? 3 : 0);
    }
    return 0;
}

int main(int argc, char **argv)
{
    int i, check = 0, legacy = 0;
    const char *path = NULL;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--check") == 0) check = 1;
        else if (strcmp(argv[i], "--legacy") == 0) legacy = 1;
        else if (strcmp(argv[i], "--vendor") == 0) legacy = 0;
        else path = argv[i];
    }
    if (path == NULL) {
        if (check) {
            fprintf(stderr, "usage: replay_tests.exe --check [--vendor|--legacy] <capture.bin>\n");
            return 2;
        }
        {
            int rc = run_synthetic();
            printf("%d checks, %d failures\n", checks, failures);
            return rc;
        }
    }
    return replay_file(path, legacy, check);
}
