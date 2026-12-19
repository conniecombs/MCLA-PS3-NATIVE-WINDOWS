#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Run once before any subsystem reads MCLA_HEADLESS or starts a thread. */
void mcla_input_normalize_headless(void);

/* Call on the window's thread after renderer initialization, before pumping
   messages. A null HWND finds the default Vulkan window on that thread. */
void mcla_input_attach(void* window);
void mcla_input_shutdown(void);

/* C ABI between the Win32 input layer and the SDK's libio implementation. */
enum { MCLA_PORTS = 4 };
typedef struct MclaPad {
    uint16_t buttons;
    uint8_t lx, ly, rx, ry, l2, r2, connected;
} MclaPad;

int mcla_input_uses_sdk(void);
int mcla_input_sample(MclaPad ports[MCLA_PORTS]);
void mcla_input_rumble(unsigned port, uint16_t low, uint16_t high);
void mcla_input_release(void);
#ifdef __cplusplus
}
#endif
