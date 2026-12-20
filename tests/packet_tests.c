/*
 * packet_tests.c - user-mode unit tests for driver/shared/alps_decoder.h
 *
 * Build (any C99 compiler, e.g. zig cc):
 *   zig cc -std=c99 -Wall -Wextra -o packet_tests.exe packet_tests.c
 * Run:
 *   packet_tests.exe        (exit code 0 = all pass)
 *
 * Test vectors were constructed by hand from the kernel-documented
 * packet layouts (encoding the stated x/y/z/buttons into bytes with
 * the inverse bit placement), then checked against the decoder.
 */
#include <stdio.h>
#include <string.h>
#include "../driver/shared/alps_decoder.h"

static int failures = 0;
static int checks = 0;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); } \
} while (0)

int main(void)
{
    alps_packet_t pkt;

    /* ---- E6 identification ---- */
    {
        const uint8_t good1[3] = {0x00, 0x00, 0x0A};
        const uint8_t good2[3] = {0x05, 0x00, 0x64}; /* buttons in low bits */
        const uint8_t bad1[3]  = {0x08, 0x00, 0x0A};
        const uint8_t bad2[3]  = {0x00, 0x01, 0x0A};
        const uint8_t bad3[3]  = {0x00, 0x00, 0x32};
        CHECK(alps_is_alps_e6(good1) == 1, "E6 00-00-0A accepted");
        CHECK(alps_is_alps_e6(good2) == 1, "E6 with button bits accepted");
        CHECK(alps_is_alps_e6(bad1) == 0, "E6 sync bits rejected");
        CHECK(alps_is_alps_e6(bad2) == 0, "E6 byte1 nonzero rejected");
        CHECK(alps_is_alps_e6(bad3) == 0, "E6 byte2 value rejected");
    }

    /* ---- Classification from E7/EC probes ---- */
    {
        const uint8_t e7_v2[3]    = {0x73, 0x02, 0x50};
        const uint8_t e7_inter[3] = {0x62, 0x02, 0x14};
        const uint8_t e7_v4[3]    = {0x73, 0x02, 0x64};
        const uint8_t ec_v4[3]    = {0x00, 0x00, 0x8A};
        const uint8_t e7_v5[3]    = {0x73, 0x03, 0x50};
        const uint8_t ec_v5[3]    = {0x73, 0x01, 0x00};
        const uint8_t ec_pinn[3]  = {0x88, 0x07, 0x95};
        const uint8_t ec_pinn_bad[3] = {0x88, 0x07, 0x20};
        const uint8_t ec_rush[3]  = {0x88, 0x08, 0x00};

        CHECK(alps_classify(e7_v2, NULL) == ALPS_PROTO_V2, "E7 73 02 50 -> V2");
        CHECK(alps_classify(e7_inter, NULL) == ALPS_PROTO_V2_INTERLEAVED,
              "E7 62 02 14 -> V2 interleaved");
        CHECK(alps_classify(e7_v4, ec_v4) == ALPS_PROTO_V4, "E7+EC -> V4");
        CHECK(alps_classify(e7_v5, ec_v5) == ALPS_PROTO_V5, "E7+EC -> V5");
        CHECK(alps_classify(NULL, ec_pinn) == ALPS_PROTO_V3, "EC 88 07 95 -> V3 Pinnacle");
        CHECK(alps_classify(NULL, ec_pinn_bad) == ALPS_PROTO_UNKNOWN,
              "EC 88 07 20 -> unknown (no guessing)");
        CHECK(alps_classify(NULL, ec_rush) == ALPS_PROTO_V3, "EC 88 08 -> V3 Rushmore");
        CHECK(alps_classify(NULL, NULL) == ALPS_PROTO_UNKNOWN, "no probe -> unknown");
    }

    /* ---- v2 packet: x=0x2AB y=0x15C z=0x2A L=1 fin=1
     * Bytes hand-encoded from the v2 layout:
     *   p0=0x88 (sync) p1=x&0x7f=0x2B p2=((x>>7)<<3)|fin=0x2A
     *   p3=((y>>7)<<4)|0x08|L=0x29 p4=y&0x7f=0x5C p5=z=0x2A */
    {
        const uint8_t p[6] = {0x88, 0x2B, 0x2A, 0x29, 0x5C, 0x2A};
        CHECK(alps_decode_v2(p, &pkt) == 1, "v2 packet decodes");
        CHECK(pkt.x == 0x2AB, "v2 x");
        CHECK(pkt.y == 0x15C, "v2 y");
        CHECK(pkt.z == 0x2A, "v2 z");
        CHECK(pkt.button_left == 1 && pkt.button_right == 0 &&
              pkt.button_middle == 0, "v2 pad buttons");
        CHECK(pkt.finger_down == 1 && pkt.gesture == 0, "v2 fin/ges");
    }

    /* v2 sync failures must be rejected, not decoded as garbage. */
    {
        const uint8_t bad_sync[6] = {0x08, 0x2B, 0x2A, 0x29, 0x5C, 0x2A};
        const uint8_t bad_bit7[6] = {0x88, 0xAB, 0x2A, 0x29, 0x5C, 0x2A};
        CHECK(alps_decode_v2(bad_sync, &pkt) == 0, "v2 bad byte0 sync rejected");
        CHECK(alps_decode_v2(bad_bit7, &pkt) == 0, "v2 byte1 bit7 set rejected");
    }

    /* ---- v1 packet: x=0x2AB y=0x15C z=0x2A l=1 fin=1
     *   p0=0x88|(x>>7)=0x8D p1=0x2B p2=l(0x10)|fin(0x02)=0x12
     *   p3=(y>>7)=0x02 p4=0x5C p5=0x2A */
    {
        const uint8_t p[6] = {0x8D, 0x2B, 0x12, 0x02, 0x5C, 0x2A};
        CHECK(alps_decode_v1(p, &pkt) == 1, "v1 packet decodes");
        CHECK(pkt.x == 0x2AB && pkt.y == 0x15C && pkt.z == 0x2A, "v1 x/y/z");
        CHECK(pkt.button_left == 1 && pkt.button_right == 0, "v1 buttons");
        CHECK(pkt.finger_down == 1, "v1 fin");
    }

    /* ---- v3 position packet: x=0x555 y=0x2AA z=0x33 pad l=1 r=1
     *   p1=(x>>4)&0x7f=0x55 p2=(y>>4)&0x7f=0x2A
     *   p4=((x>>2)&3)<<4 | (y&0xf) = 0x1A
     *   p0=0x8f | ((x&3)<<4) = 0x9F   p3=0x08|r|l=0x0B  p5=0x33 */
    {
        const uint8_t p[6] = {0x9F, 0x55, 0x2A, 0x0B, 0x1A, 0x33};
        CHECK(alps_decode_v3(p, &pkt) == 1, "v3 position decodes");
        CHECK(pkt.kind == ALPS_PACKET_POSITION, "v3 kind=position");
        CHECK(pkt.x == 0x555 && pkt.y == 0x2AA && pkt.z == 0x33, "v3 x/y/z");
        CHECK(pkt.button_left == 1 && pkt.button_right == 1 &&
              pkt.button_middle == 0, "v3 pad buttons");
        CHECK(pkt.multi_touch == 0, "v3 mt clear");
    }

    /* ---- v3 bitmap packet: raw bytes checked against documented fields
     *   fingers=(p5&3)+1=2
     *   x_map=((0x5A&0x7e)<<8)|((0x55&0x7f)<<2)|((0xDF&0x30)>>4)=0x5B55
     *   y_map=((0x0B&0x70)<<4)|((0x2A&0x7f)<<1)|(0x5A&1)=0x54 */
    {
        const uint8_t p[6] = {0xDF, 0x55, 0x2A, 0x0B, 0x5A, 0x01};
        CHECK(alps_decode_v3(p, &pkt) == 1, "v3 bitmap decodes");
        CHECK(pkt.kind == ALPS_PACKET_BITMAP, "v3 kind=bitmap");
        CHECK(pkt.fingers == 2, "v3 bitmap fingers");
        CHECK(pkt.x_map == 0x5B55, "v3 bitmap x_map");
        CHECK(pkt.y_map == 0x54, "v3 bitmap y_map");
    }

    /* ---- v3 trackstick marker packet[5]==0x3f ---- */
    {
        const uint8_t p[6] = {0x9F, 0x55, 0x2A, 0x0B, 0x1A, 0x3F};
        CHECK(alps_decode_v3(p, &pkt) == 1, "v3 stick packet recognized");
        CHECK(pkt.kind == ALPS_PACKET_TRACKSTICK, "v3 kind=trackstick");
    }
    /* Stick packet with p0 bit6 set must still be a stick packet. */
    {
        const uint8_t p[6] = {0xDF, 0x55, 0x2A, 0x0B, 0x1A, 0x3F};
        CHECK(alps_decode_v3(p, &pkt) == 1, "v3 stick+bit6 recognized");
        CHECK(pkt.kind == ALPS_PACKET_TRACKSTICK, "v3 stick+bit6 kind");
    }

    /* ---- Dispatcher: unimplemented/unknown protocols refuse to decode
     * (caller falls back to PS/2 pass-through). ---- */
    {
        const uint8_t p[6] = {0x88, 0x2B, 0x2A, 0x29, 0x5C, 0x2A};
        CHECK(alps_decode(ALPS_PROTO_V2, p, 6, &pkt) == 1, "dispatch V2");
        CHECK(alps_decode(ALPS_PROTO_UNKNOWN, p, 6, &pkt) == 0,
              "dispatch UNKNOWN refuses");
        CHECK(alps_decode(ALPS_PROTO_V5, p, 6, &pkt) == 0,
              "dispatch V5 (no decoder yet) refuses");
        CHECK(alps_decode(ALPS_PROTO_V2, p, 5, &pkt) == 0,
              "short packet refuses");
    }

    /* ---- v3 firmware-id validation (command-mode entry) ---- */
    {
        const uint8_t id_pinn[3]  = {0x88, 0x07, 0x95};
        const uint8_t id_rush[3]  = {0x88, 0x08, 0x00};
        const uint8_t id_b[3]     = {0x88, 0xB2, 0x00};
        const uint8_t id_73[3]    = {0x73, 0x02, 0x50};
        const uint8_t id_bad[3]   = {0x88, 0x09, 0x00};
        const uint8_t id_zero[3]  = {0x00, 0x00, 0x00};
        CHECK(alps_v3_is_valid_firmware_id(id_pinn) == 1, "fwid 88 07 valid");
        CHECK(alps_v3_is_valid_firmware_id(id_rush) == 1, "fwid 88 08 valid");
        CHECK(alps_v3_is_valid_firmware_id(id_b) == 1, "fwid 88 B2 valid");
        CHECK(alps_v3_is_valid_firmware_id(id_73) == 1, "fwid 73 valid");
        CHECK(alps_v3_is_valid_firmware_id(id_bad) == 0, "fwid 88 09 rejected");
        CHECK(alps_v3_is_valid_firmware_id(id_zero) == 0, "fwid zeros rejected");
    }

    /* ---- v3 bitmap finger count from electrode maps ---- */
    {
        /* x: two runs (bits 0-2, 8-10); y: one run -> max = 2 */
        CHECK(alps_v3_bitmap_finger_count(0x0707, 0x0003) == 2,
              "bitmap 2 fingers (x runs)");
        /* x: one run; y: two runs -> max = 2 */
        CHECK(alps_v3_bitmap_finger_count(0x0007, 0x0303) == 2,
              "bitmap 2 fingers (y runs)");
        /* single finger both axes */
        CHECK(alps_v3_bitmap_finger_count(0x0007, 0x0001) == 1,
              "bitmap 1 finger");
        /* three runs on x */
        CHECK(alps_v3_bitmap_finger_count(0x010101, 0x0001) == 3,
              "bitmap 3 fingers");
        /* empty maps -> 0 (fall back to single-touch) */
        CHECK(alps_v3_bitmap_finger_count(0, 0x0001) == 0,
              "bitmap empty x -> 0");
        CHECK(alps_v3_bitmap_finger_count(0x0001, 0) == 0,
              "bitmap empty y -> 0");
    }

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
