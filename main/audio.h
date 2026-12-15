#pragma once
#include "control.h"

typedef struct {
    Counts c[2];
    uint16_t handle[2];
    unsigned queued[2];
    uint32_t epoch, work_us;
    bool live, ready[2], mismatch, playing;
} Snapshot;

typedef enum { TONE_START, TONE_LOST, TONE_LEVEL, TONE_END, TONE_PAIRED } Tone;
void audio_notify(unsigned mask, Tone tone, unsigned volume);
void audio_begin(Mode mode, const uint8_t peers[2][6]);
void audio_stop(void);
bool audio_open(int side, uint16_t handle, uint32_t now);
void audio_snapshot(Snapshot *snap);
uint32_t clock_ms(void);
