#pragma once
#include <stdint.h>
#include <string.h>

// BLUS30442 01.06 places its 1 MiB command ring in the first mapped IO
// page. Geometry jobs leave a jump to the current address in each hole.
// The RSX thread polls that word until the job supplies live commands.
static inline int mcla_ring_span(uint32_t ea, uint32_t size) {
    const uint32_t offset = ea - 0x11000000u;
    return (offset & 3u) == 0 && offset < 0x100000u && size >= 4 &&
           size <= 0x100000u - offset;
}

static inline uint32_t mcla_ring_read(const uint8_t *src) {
    return __builtin_bswap32(__atomic_load_n((const uint32_t *)src, __ATOMIC_ACQUIRE));
}

// Only used for ordinary, unreserved geometry PUTs. A bulk copy can
// replace the wait word before the rest of the commands are visible.
// Keep it in place through the tail copy, then publish one aligned word.
static inline int mcla_geometry_put(uint32_t image, uint32_t ea, uint8_t *dst,
                                    const uint8_t *src, uint32_t size) {
    if (image != 0xa58880u || !mcla_ring_span(ea, size)) return 0;
    if (size > 4) {
        const uint32_t io = ea - 0x11000000u;
        const uint32_t old = mcla_ring_read(dst);
        if (old != (0x20000000u | io) && old != (io | 1u)) return 0;
        memcpy(dst + 4, src + 4, size - 4);
    }
    uint32_t word;
    memcpy(&word, src, sizeof word);
    __atomic_store_n((uint32_t *)dst, word, __ATOMIC_RELEASE);
    return 1;
}
