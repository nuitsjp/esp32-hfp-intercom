#pragma once
#include <stdbool.h>
#include <stdint.h>
enum { NEXT = 1, OK, POWER };
typedef enum { OFF, CONNECTING, TALKING, MENU, VOLUME, SCANNING, PICK, PAIRING,
               CONFIRM_RESET, ERROR_PAGE } Page;
typedef struct {
    Page page;
    const char *name[2], *status[2], *notice, *action, *candidate;
    uint8_t volume[2], slot, seconds, found, pick;
    int rssi;
    bool hfp, checking, asleep, confirm;
} Panel;

void panel_init(void);
int button(unsigned now);
void display(const Panel *p);
