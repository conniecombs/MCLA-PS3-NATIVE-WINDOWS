#pragma once
#include <stdint.h>
#include <stdatomic.h>

// The guest always mixes up to eight discrete LPCM channels. WASAPI's
// physical endpoint layout is handled separately, after the guest mix.
typedef struct MclaOutput {
    uint8_t channels, encoder;
    uint32_t downmixer;
} MclaOutput;

// A single atomic snapshot keeps readers from seeing half of a new mode.
static _Atomic uint64_t output_word = CELL_AUDIO_OUT_CHNUM_8;

static void mcla_output_set(uint32_t config) {
    const uint64_t channels = vm_read8(config);
    const uint64_t encoder = vm_read8(config + 1);
    const uint64_t downmixer = vm_read32(config + 12);
    atomic_store(&output_word, channels | (encoder << 8) | (downmixer << 16));
}

static MclaOutput mcla_output_get(void) {
    const uint64_t word = atomic_load(&output_word);
    const MclaOutput state = {(uint8_t)word, (uint8_t)(word >> 8), (uint32_t)(word >> 16)};
    return state;
}
