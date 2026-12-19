#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The translated player retains responsibility for I/O, timing and audio. */
void mcla_movie_frame(uint32_t player);
void mcla_movie_end(uint32_t player);
int mcla_movie_active(void);
int mcla_movie_rgba(void* destination, uint32_t width, uint32_t height);

#ifdef __cplusplus
}
#endif
