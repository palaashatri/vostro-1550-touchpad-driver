/*
 * capture_ring.h - overwrite check for the capture byte ring.
 *
 * One producer (the mouse ISR) stores slot `n % size` first and then raises
 * the write count to n + 1. The reader copies without stopping the producer,
 * so it must check afterwards which of the copied slots may have changed.
 *
 * Shared by the driver and the user-mode tests (tests/core_tests.c).
 */
#ifndef CAPTURE_RING_H
#define CAPTURE_RING_H

#include "alps_decoder.h" /* fixed-width types, kernel and user mode */

/*
 * How many entries from `read` on are gone or uncertain when the producer's
 * count is `write`. The slot being stored right now (number `write`) is not
 * counted yet, so only the newest size - 1 entries are certain. Counts may
 * wrap; the reader must be less than 2^31 entries behind.
 */
static inline uint32_t capture_ring_overwritten(uint32_t read, uint32_t write,
                                                uint32_t size)
{
    uint32_t behind = write - read;
    return (behind > size - 1u) ? behind - (size - 1u) : 0u;
}

#endif /* CAPTURE_RING_H */
