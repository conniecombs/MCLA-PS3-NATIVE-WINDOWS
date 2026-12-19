#pragma once

#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

// Worker-thread bridge for the SDK's cellAudio ring consumer.
// Apply the two host category trims to the game's normalized mixer input.
double mcla_audio_category(unsigned byte_offset, double level);
void mcla_audio_open(void);
void mcla_audio_close(void);
int mcla_audio_room(void);
unsigned mcla_audio_capacity(void);
void mcla_audio_wait(void);
float mcla_audio_level(uint64_t attr, uint32_t level_bits);
void mcla_audio_begin(void);
void mcla_audio_add(const void* be_pcm, unsigned channels, float level);
void mcla_audio_finish(float* stereo);
unsigned mcla_audio_submit(void);

typedef struct {
    uint64_t blocks, nonzero, submitted;
    unsigned device_attempts;
} MclaAudioCounters;
// Read on the mix thread or after cellAudioQuit joins it.
MclaAudioCounters mcla_audio_counters(void);

#ifdef __cplusplus
}
#endif
