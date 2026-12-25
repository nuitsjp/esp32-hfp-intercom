#pragma once
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#include <stdbool.h>
#include <stdint.h>

enum { SIDES = 2, BODY = 57, FRAME = 60, HALF = 30, DEPTH = 3,
       AGE_MS = 24, STALL_MS = 100, NO_HANDLE = 65535 };

typedef struct {
    uint32_t rx, bad, valid, relay, tx, fail, done, drop, empty, gap_ms, max_age;
    uint32_t startup_ms, bad_ms;
#ifdef CONFIG_INTERCOM_PROBE
    uint32_t status_bad, length_bad;
    uint32_t rx_scale_zero, rx_scale_high, tx_scale_high;
    uint32_t header_bad, prefix_bad, crc_bad, uniform, shifted, shift_offset;
#endif
    int role;
    unsigned size;
} Counts;

typedef struct {
    uint8_t body[BODY];
    uint32_t at;
} Frame;

typedef struct {
    Counts c;
    uint16_t handle;
    bool up, good, ack, second, tx_second, damaged, eligible, forwarded, abnormal;
#ifdef CONFIG_INTERCOM_PROBE
    bool high_scale;
#endif
    uint8_t tail[HALF], split[HALF], seq, head, used;
    Frame q[DEPTH];
    const uint8_t (*tone)[BODY];
    unsigned remaining;
    uint32_t last_rx, last_done, last_good, before_gate, bad_since;
} Stream;

typedef struct {
    Stream side[SIDES];
    bool bridge, live;
#ifdef CONFIG_INTERCOM_PROBE
    bool test_path, mismatch;
#endif
    uint32_t epoch;
} Relay;

void relay_reset(Relay *r, bool bridge);
bool relay_open(Relay *r, int side, uint16_t handle, uint32_t now);
void relay_close(Relay *r, int side);
void relay_mute(Relay *r);
void relay_tick(Relay *r, uint32_t now);
int relay_packet(Relay *r, int side, uint16_t handle, int role, unsigned size,
                 const uint8_t *packet, unsigned len, bool bad, uint32_t now, uint8_t *out);
void relay_sent(Relay *r, uint16_t handle, bool accepted);
void relay_completed(Relay *r, uint16_t handle, unsigned count, uint32_t now);
bool valid_body(const uint8_t *body);
