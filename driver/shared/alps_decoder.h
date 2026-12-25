/*
 * alps_decoder.h - ALPS PS/2 touchpad packet decoding (shared logic).
 *
 * Clean-room implementation written from the public Linux kernel ALPS
 * protocol documentation and drivers/input/mouse/alps.c packet layouts
 * (kernel.org "ALPS touchpad protocol" docs, sections 1.5-1.14).
 * Hardware packet layouts are functional facts needed for
 * interoperability; no vendor code is reproduced here.
 *
 * This header uses only <stdint.h> types so the same code can be
 * compiled into the kernel filter driver and into the user-mode unit
 * tests (tests/packet_tests.c).
 *
 * IMPORTANT: the decoder selected for a device must come from runtime
 * probing (alps_classify() below, fed with E6/E7/EC responses), exactly
 * as the kernel's alps_identify()/alps_set_protocol() selects it. The
 * ACPI ID DLL0508 alone does not determine a protocol version.
 */
#ifndef ALPS_DECODER_H
#define ALPS_DECODER_H

#if defined(_KERNEL_MODE) || defined(_NTDDK_)
/* Kernel builds: WDK 26100 km headers ship no <stdint.h>, and MSVC's
 * user-mode stdint.h conflicts with km crtdefs (C4005/C4083 observed).
 * Provide fixed-width types directly, guarded so prior includes win. */
#ifndef _UINT8_T_DEFINED
typedef unsigned char uint8_t;
#define _UINT8_T_DEFINED
#endif
#ifndef _UINT16_T_DEFINED
typedef unsigned short uint16_t;
#define _UINT16_T_DEFINED
#endif
#ifndef _UINT32_T_DEFINED
typedef unsigned int uint32_t;
#define _UINT32_T_DEFINED
#endif
#ifndef _UINT64_T_DEFINED
typedef unsigned long long uint64_t;
#define _UINT64_T_DEFINED
#endif
#ifndef _INT8_T_DEFINED
typedef signed char int8_t;
#define _INT8_T_DEFINED
#endif
#ifndef _INT16_T_DEFINED
typedef short int16_t;
#define _INT16_T_DEFINED
#endif
#ifndef _INT32_T_DEFINED
typedef int int32_t;
#define _INT32_T_DEFINED
#endif
#ifndef _INT64_T_DEFINED
typedef long long int64_t;
#define _INT64_T_DEFINED
#endif
#else
#include <stdint.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ALPS_PROTO_UNKNOWN = 0,
    ALPS_PROTO_V1,          /* 6-byte absolute, 1023x767 reported range */
    ALPS_PROTO_V2,          /* 6-byte absolute, DualPoint/interleaved variants */
    ALPS_PROTO_V2_INTERLEAVED,
    ALPS_PROTO_V3,          /* "Pinnacle": 6-byte position + bitmap packets */
    ALPS_PROTO_V4,          /* 8-byte variant with bitmap fragments */
    ALPS_PROTO_V5,          /* "Dolphin" family */
    ALPS_PROTO_V7,
    ALPS_PROTO_V8
} alps_proto_t;

typedef enum {
    ALPS_PACKET_INVALID = 0,
    ALPS_PACKET_POSITION,   /* absolute x/y + pressure + pad buttons */
    ALPS_PACKET_BITMAP,     /* v3 semi-MT bitmap packet */
    ALPS_PACKET_TRACKSTICK  /* v3 trackstick packet (p[5] == 0x3f) */
} alps_packet_kind_t;

typedef struct {
    alps_packet_kind_t kind;
    uint32_t x;             /* raw device coordinates */
    uint32_t y;
    uint32_t z;             /* pressure (v1/v2/v3 position packets) */
    uint32_t button_left : 1;
    uint32_t button_middle : 1;
    uint32_t button_right : 1;
    uint32_t finger_down : 1;   /* v1/v2: 'fin' bit */
    uint32_t gesture : 1;       /* v1/v2: 'ges' bit (hardware tap) */
    uint32_t multi_touch : 1;   /* v3: 'mt' bit on position packet */
    uint32_t p0_bit6 : 1;       /* v3: p0 bit6 (vendor position/bitmap flag) */
    uint32_t fingers;           /* v3 bitmap: 1..4 */
    uint32_t x_map;             /* v3 bitmap coordinates */
    uint32_t y_map;
} alps_packet_t;

/* Reported coordinate maxima per protocol (kernel ABS ranges). */
static const struct { uint32_t x_max; uint32_t y_max; } alps_proto_range[9] = {
    {0, 0},          /* UNKNOWN */
    {1023, 767},     /* V1 */
    {1023, 767},     /* V2 */
    {1023, 767},     /* V2_INTERLEAVED */
    {2000, 1400},    /* V3 */
    {2000, 1400},    /* V4 */
    {2000, 1400},    /* V5 */
    {4095, 2047},    /* V7 */
    {0, 0}           /* V8: device-specific, read at runtime */
};

/*
 * alps_is_alps_e6 - validate the E8-E6-E6-E6-E9 identification reply.
 * Kernel check: (e6[0]&0xf8)==0 && e6[1]==0 && (e6[2]==10 || e6[2]==100).
 * Low 3 bits of e6[0] are button presses in this reply.
 */
static inline int alps_is_alps_e6(const uint8_t e6[3])
{
    return ((e6[0] & 0xf8) == 0) && (e6[1] == 0) &&
           ((e6[2] == 10) || (e6[2] == 100));
}

/*
 * alps_classify - select protocol from E7 signature and EC command-mode
 * reply, mirroring the fallback identification in the kernel's
 * alps_identify(). Returns ALPS_PROTO_UNKNOWN when the evidence is not
 * conclusive; callers must then fall back to plain PS/2 relative mode
 * (pass-through) rather than guessing a decoder.
 *
 * e7/ec may be NULL if that probe was not performed.
 */
static inline alps_proto_t alps_classify(const uint8_t *e7, const uint8_t *ec)
{
    /* Known E7 signatures from the kernel model table (examples only;
     * none of these is evidence for any specific Dell ACPI ID). */
    if (e7 && e7[0] == 0x73 && e7[1] == 0x02 && e7[2] == 0x50)
        return ALPS_PROTO_V2;
    if (e7 && e7[0] == 0x62 && e7[1] == 0x02 && e7[2] == 0x14)
        return ALPS_PROTO_V2_INTERLEAVED;

    if (e7 && e7[0] == 0x73 && e7[1] == 0x02 && e7[2] == 0x64 &&
        ec && ec[2] == 0x8a)
        return ALPS_PROTO_V4;
    if (e7 && e7[0] == 0x73 && e7[1] == 0x03 && e7[2] == 0x50 &&
        ec && ec[0] == 0x73 && (ec[1] == 0x01 || ec[1] == 0x02))
        return ALPS_PROTO_V5;
    if (e7 && e7[0] == 0x73 && e7[1] == 0x03 &&
        (e7[2] == 0x14 || e7[2] == 0x28))
        return ALPS_PROTO_V8;

    if (ec) {
        if (ec[0] == 0x88 && ec[1] == 0x08)
            return ALPS_PROTO_V3;                    /* Rushmore */
        if (ec[0] == 0x88 && ec[1] == 0x07 &&
            ec[2] >= 0x90 && ec[2] <= 0x9d)
            return ALPS_PROTO_V3;                    /* Pinnacle */
        if (ec[0] == 0x88 && (ec[1] == 0xb0 || ec[1] == 0xc0))
            return ALPS_PROTO_V7;
    }
    return ALPS_PROTO_UNKNOWN;
}

/*
 * alps_proto_has_decoder - protocols for which this header provides a
 * packet decoder. The driver's transform path must refuse to consume
 * device bytes for any other protocol (V4/V5/V7/V8, PinnacleAG 9-byte):
 * swallowing packets it cannot parse would break pointer input.
 */
static inline int alps_proto_has_decoder(alps_proto_t proto)
{
    return proto == ALPS_PROTO_V1 ||
           proto == ALPS_PROTO_V2 ||
           proto == ALPS_PROTO_V2_INTERLEAVED ||
           proto == ALPS_PROTO_V3;
}

/* Sync check helpers. Bytes 1..5 of every ALPS packet have bit7 clear. */
static inline int alps_bytes_1_to_5_clear(const uint8_t p[6])
{
    int i;
    for (i = 1; i < 6; i++)
        if (p[i] & 0x80)
            return 0;
    return 1;
}

/* v1 6-byte absolute packet (sync: (p0 & 0xf8) == 0x88). */
static inline int alps_decode_v1(const uint8_t p[6], alps_packet_t *out)
{
    if ((p[0] & 0xf8) != 0x88 || !alps_bytes_1_to_5_clear(p))
        return 0;
    out->kind = ALPS_PACKET_POSITION;
    out->x = p[1] | ((p[0] & 0x07) << 7);
    out->y = p[4] | ((p[3] & 0x07) << 7);
    out->z = p[5] & 0x7f;
    out->button_left = (p[2] & 0x10) != 0;
    out->button_right = (p[2] & 0x08) != 0;
    out->button_middle = 0;
    out->finger_down = (p[2] & 0x02) != 0;
    out->gesture = (p[2] & 0x01) != 0;
    out->multi_touch = 0;
    out->fingers = 0;
    out->x_map = out->y_map = 0;
    return 1;
}

/* v2 6-byte absolute packet (sync: (p0 & 0x88) == 0x88). */
static inline int alps_decode_v2(const uint8_t p[6], alps_packet_t *out)
{
    if ((p[0] & 0x88) != 0x88 || !alps_bytes_1_to_5_clear(p))
        return 0;
    out->kind = ALPS_PACKET_POSITION;
    out->x = p[1] | ((p[2] & 0x78) << 4);
    out->y = p[4] | ((p[3] & 0x70) << 3);
    out->z = p[5] & 0x7f;
    out->button_left = (p[3] & 0x01) != 0;
    out->button_right = (p[3] & 0x02) != 0;
    out->button_middle = (p[3] & 0x04) != 0;
    out->gesture = (p[2] & 0x01) != 0;
    out->finger_down = (p[2] & 0x02) != 0;
    out->multi_touch = 0;
    out->fingers = 0;
    out->x_map = out->y_map = 0;
    return 1;
}

/*
 * v3 ("Pinnacle") 6-byte packets (sync: (p0 & 0x8f) == 0x8f):
 *  - p0 bit6 set        -> bitmap (semi-MT) packet
 *  - p5 == 0x3f         -> trackstick packet (layout not decoded here)
 *  - otherwise          -> position packet
 */
static inline int alps_decode_v3(const uint8_t p[6], alps_packet_t *out)
{
    if ((p[0] & 0x8f) != 0x8f || !alps_bytes_1_to_5_clear(p))
        return 0;

    /* Trackstick first (kernel order): real stick packets can have p0
     * bit6 set, which would otherwise be misread as a bitmap packet. */
    if (p[5] == 0x3f) {
        out->kind = ALPS_PACKET_TRACKSTICK;
        out->x = out->y = out->z = 0;
        out->button_left = out->button_middle = out->button_right = 0;
        out->finger_down = out->gesture = out->multi_touch = 0;
        out->fingers = 0;
        out->x_map = out->y_map = 0;
        return 1;
    }

    if (p[0] & 0x40) {
        out->kind = ALPS_PACKET_BITMAP;
        out->fingers = (p[5] & 0x03) + 1;
        out->x_map = ((p[4] & 0x7e) << 8) | ((p[1] & 0x7f) << 2) |
                     ((p[0] & 0x30) >> 4);
        out->y_map = ((p[3] & 0x70) << 4) | ((p[2] & 0x7f) << 1) |
                     (p[4] & 0x01);
        out->x = out->y = out->z = 0;
        out->button_left = out->button_middle = out->button_right = 0;
        out->finger_down = out->gesture = 0;
        out->multi_touch = 1;
        return 1;
    }

    if (p[5] == 0x3f) {
        out->kind = ALPS_PACKET_TRACKSTICK;
        out->x = out->y = out->z = 0;
        out->button_left = out->button_middle = out->button_right = 0;
        out->finger_down = out->gesture = out->multi_touch = 0;
        out->fingers = 0;
        out->x_map = out->y_map = 0;
        return 1;
    }

    out->kind = ALPS_PACKET_POSITION;
    out->x = ((p[1] & 0x7f) << 4) | ((p[4] & 0x30) >> 2) |
             ((p[0] & 0x30) >> 4);
    out->y = ((p[2] & 0x7f) << 4) | (p[4] & 0x0f);
    out->z = p[5] & 0x7f;
    out->button_left = (p[3] & 0x01) != 0;    /* pad buttons: bits 0..2 */
    out->button_right = (p[3] & 0x02) != 0;
    out->button_middle = (p[3] & 0x04) != 0;
    out->multi_touch = (p[4] & 0x40) != 0;
    out->finger_down = out->gesture = 0;
    out->fingers = 0;
    out->x_map = out->y_map = 0;
    return 1;
}

/* Decode flag for vendor-aligned behaviour on this pad (E7 73 02 64,
 * EC 88 07 9d, FUN_00023788 / docs/REA-VENDOR-RE.md 6.0). */
#define ALPS_DECODE_VENDOR_V3 0x00000001u

/*
 * alps_decode_v3_vendor - 6-byte Pinnacle decode used by the installed Dell
 * Apfiltr.sys on E7 73 02 64 / EC 88 07 9d (6-byte collector FUN_00023788).
 * Differences from Linux ALPS v3 (alps_decode_v3 above):
 *   - Pressure z = (p5 & 0x3f) * 2 (Linux: p5 & 0x7f).
 *   - Bitmap packet test is (p3 & 0x0f) == 0x0f && (p5 & 0xfc) == 0x40,
 *     not p0 bit 6. Position packets with p0 bit 6 set are still decoded;
 *     the bit is preserved in out->p0_bit6 and +0x316f.
 *   - Bitmap X/Y are 15-bit/11-bit (p5 bits do not contribute here).
 * Trackstick (p5 == 0x3f) is checked first, as in the vendor collector.
 */
static inline int alps_decode_v3_vendor(const uint8_t p[6], alps_packet_t *out)
{
    if ((p[0] & 0x8f) != 0x8f || !alps_bytes_1_to_5_clear(p))
        return 0;

    out->p0_bit6 = (p[0] & 0x40) ? 1u : 0u;
    out->fingers = 0;
    out->x_map = out->y_map = 0;
    out->button_left = out->button_middle = out->button_right = 0;
    out->finger_down = out->gesture = 0;
    out->x = out->y = out->z = 0;
    out->multi_touch = 0;

    if (p[5] == 0x3f) {
        out->kind = ALPS_PACKET_TRACKSTICK;
        return 1;
    }

    if ((p[3] & 0x0f) == 0x0f && (p[5] & 0xfc) == 0x40) {
        out->kind = ALPS_PACKET_BITMAP;
        out->fingers = (p[5] & 0x03) + 1u;
        out->x_map = ((p[4] & 0x7e) << 8) | ((p[1] & 0x7f) << 2) |
                     ((p[0] & 0x30) >> 4);
        out->y_map = ((p[3] & 0x70) << 4) | ((p[2] & 0x7f) << 1) |
                     (p[4] & 0x01);
        out->multi_touch = 1u;
        return 1;
    }

    out->kind = ALPS_PACKET_POSITION;
    out->x = ((p[1] & 0x7f) << 4) | ((p[4] & 0x30) >> 2) |
             ((p[0] & 0x30) >> 4);
    out->y = ((p[2] & 0x7f) << 4) | (p[4] & 0x0f);
    out->z = (p[5] & 0x3f) * 2u;
    out->button_left = (p[3] & 0x01) != 0;
    out->button_right = (p[3] & 0x02) != 0;
    out->button_middle = (p[3] & 0x04) != 0;
    out->multi_touch = (p[4] & 0x40) != 0;
    return 1;
}

/*
 * alps_v3_is_valid_firmware_id - validate the EC EC EC E9 reply that
 * confirms command mode (kernel alps_check_valid_firmware_id): the
 * first byte is 0x73, or 0x88 with second byte 0x07/0x08/0xBx/0xCx.
 * Register traffic is only safe after this check passes.
 */
static inline int alps_v3_is_valid_firmware_id(const uint8_t id[3])
{
    if (id[0] == 0x73)
        return 1;
    return id[0] == 0x88 &&
           (id[1] == 0x07 || id[1] == 0x08 ||
            (id[1] & 0xf0) == 0xb0 || (id[1] & 0xf0) == 0xc0);
}

/* Count set-bit runs in one bitmap axis (kernel alps_get_bitmap_points). */
static inline uint32_t alps_bitmap_run_count(uint32_t map)
{
    uint32_t fingers = 0;
    uint32_t prev = 0;
    while (map) {
        uint32_t bit = map & 1;
        if (bit && !prev)
            fingers++;
        prev = bit;
        map >>= 1;
    }
    return fingers;
}

/*
 * alps_v3_bitmap_finger_count - finger count for a v3 bitmap packet,
 * from the x/y electrode maps. Fingers can overlap on one axis, so the
 * kernel uses the maximum run count of either axis. Returns 0 when
 * either map is empty (caller then falls back to single-touch data).
 */
static inline uint32_t alps_v3_bitmap_finger_count(uint32_t x_map,
                                                   uint32_t y_map)
{
    uint32_t fx, fy;
    if (!x_map || !y_map)
        return 0;
    fx = alps_bitmap_run_count(x_map);
    fy = alps_bitmap_run_count(y_map);
    return fx > fy ? fx : fy;
}

/*
 * alps_decode - decode one packet with the decoder selected by probing.
 * Protocols without a decoder here (V4/V5/V7/V8 and the capture-only
 * PinnacleAG 9-byte mode) return 0 so the caller can pass PS/2 bytes
 * through untouched instead of misinterpreting them.
 */
static inline int alps_decode(alps_proto_t proto, const uint8_t *p,
                              uint32_t len, alps_packet_t *out)
{
    if (!p || !out || len < 6)
        return 0;
    switch (proto) {
    case ALPS_PROTO_V1:
        return alps_decode_v1(p, out);
    case ALPS_PROTO_V2:
    case ALPS_PROTO_V2_INTERLEAVED:
        return alps_decode_v2(p, out);
    case ALPS_PROTO_V3:
        return alps_decode_v3(p, out);
    default:
        return 0;
    }
}

/* Decoder with optional flags (ALPS_DECODE_VENDOR_V3). */
static inline int alps_decode_ex(alps_proto_t proto, uint32_t flags,
                                 const uint8_t *p, uint32_t len,
                                 alps_packet_t *out)
{
    if (!p || !out || len < 6)
        return 0;
    if (proto == ALPS_PROTO_V3 && (flags & ALPS_DECODE_VENDOR_V3))
        return alps_decode_v3_vendor(p, out);
    return alps_decode(proto, p, len, out);
}

#ifdef __cplusplus
}
#endif

#endif /* ALPS_DECODER_H */
