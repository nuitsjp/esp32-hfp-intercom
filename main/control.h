#pragma once
#include "relay.h"

typedef enum { CALL, TEST_A, TEST_B, TEST_AB, TEST_PATH } Mode;
typedef enum { IDLE, PREPARING, ACTIVE, ENDING, FAULT } Phase;
typedef enum { DOWN, DIALING, SLC, OPENING, WIDE, CLOSING } Link;
typedef enum { WAIT, CONNECT, AUDIO, HANGUP, DROP } Operation;
typedef struct { Operation op; int side; } Command;

typedef struct {
    Mode mode;
    Phase phase;
    Link link[2];
    uint32_t since;
    int culprit;
    const char *reason;
    bool pending[2], release_first;
} Control;

unsigned targets(Mode mode);
bool begin(Control *c, Mode mode, unsigned known, uint32_t now);
void finish(Control *c, int side, const char *reason, uint32_t now);
void control_link(Control *c, int side, bool connected, uint32_t now);
void audio_link(Control *c, int side, bool wide, bool closed, uint32_t now);
Command advance(Control *c, bool flowing, uint32_t now);
int model(const uint8_t *name, unsigned length);
