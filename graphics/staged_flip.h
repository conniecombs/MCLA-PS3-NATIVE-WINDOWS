#pragma once

#include <stdint.h>

// BLUS30442 01.06 builds display commands in 64 CPU-side slots. The guest
// reserves 76 bytes at the flip call, then copies the stream into RSX memory.
// Do not apply the SDK's mapped IO ring wrap policy to this staging area.
static inline int mcla_flip_slot(uint32_t ctx, uint32_t callback, uint32_t begin,
                                 uint32_t end, uint32_t at) {
    return ctx == 0x00ddc2b0u && callback == 0x00b7a590u &&
           begin >= 0x00d5c100u && begin < 0x00ddc100u &&
           ((begin - 0x00d5c100u) & 0x1fffu) == 0 && end == begin + 0x1fe0u &&
           at >= begin && at <= end - 76u && (at & 3u) == 0;
}

// Keep the two low command bits clear through the guest copy path. Bit 7
// distinguishes these payloads from the SDK's ordinary three-bit buffer IDs.
static inline uint32_t mcla_flip_tag(uint32_t buffer) {
    return 0x80u | (buffer << 2);
}

static inline uint32_t mcla_flip_buffer(uint32_t word) {
    return ((word & 0x80u) ? word >> 2 : word) & 7u;
}
