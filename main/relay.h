#pragma once
#include <stdbool.h>
#include <stdint.h>

// CVSD is converted to signed mono PCM16 at 8 kHz by the controller.
enum { FRAME_MAX = 120, QUEUE_BYTES = 480, EXPIRE_MS = 30, FADE_SAMPLES = 16 };

typedef struct {
    uint8_t pcm[QUEUE_BYTES];
    unsigned head, size, peak;
    uint32_t last_ms, dropped, missing;
    int16_t last_sample;
    bool was_bad;
} pcm_queue_t;

typedef struct {
    pcm_queue_t from[2];
} relay_t;

// Called on the BTU task only. Each received frame clocks one TX on that link.
void relay_frame(relay_t *r, unsigned side, uint32_t now, const uint8_t *in,
                 unsigned len, bool bad, uint8_t *out);
bool relay_selftest(void);
