#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t input, consumed, produced, output, reset, available;
} MclaMp3Call;

void mcla_mp3_prepare(void);
void mcla_mp3_close(void);
void mcla_audio_stage(unsigned stage, const uint8_t* ls);
void mcla_audio_submit_stage(unsigned stage, unsigned distance);
uint32_t mcla_mp3_decode(uint8_t* ls, const MclaMp3Call* args);

#ifdef __cplusplus
}
#endif
