#pragma once
#include "buttons.h"
#include "gateway.h"

typedef struct {
    char title[12], info[12], upper[12], lower[12], detail[12], hint[12];
    char left[6], right[6];
    bool alert, live;
} screen_t;

typedef struct {
    uint8_t address[6];
    char name[23];
} candidate_t;

typedef struct {
    enum { HOME, SETUP, PICK, CONFIRM, FORGET } page;
    enum { READY, BOOT, LINKING, TALK, END_CALL, SCANNING, PAIRING, REMOVING, CLOSE_FOR_LINK } busy;
    uint32_t since;
    int side, item, count, cursor;
    candidate_t candidates[8];
    uint8_t saved[2][6], connected[2][6];
    const char *message;
    bool online, alert, link_on_ready;
} panel_t;

// Only the main task accesses the screen or persistent assignments.
void panel_power(panel_t *p, uint32_t now, bool setup, bool link);
void panel_event(panel_t *p, const gateway_notice_t *event, uint32_t now);
void panel_key(panel_t *p, enum button key, uint32_t now);
void panel_timeout(panel_t *p, uint32_t now);
void panel_screen(const panel_t *p, screen_t *s);
void panel_save(panel_t *p, int side);

// Device operations supplied by main.c, replaced with in-memory peers in tests.
bool board_start(uint8_t saved[2][6]);
void board_reset(void);
bool board_assign(int side, const uint8_t *address);
bool board_remove(const uint8_t *address);
