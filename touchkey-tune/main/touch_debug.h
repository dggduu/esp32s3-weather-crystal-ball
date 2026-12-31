#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Thread-safe snapshot of the touch state for other modules (Wi-Fi test). */
void touch_debug_read(uint32_t *amp, uint32_t *raw, int *state,
                      uint32_t *presses, uint32_t *short_cnt, uint32_t *long_cnt);

#ifdef __cplusplus
}
#endif
