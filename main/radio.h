#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_bt_defs.h"
#include "esp_err.h"

typedef enum { PROFILE, NAME, CONTROL, AUDIO_EVENT, FOUND, SCAN_END, REMOVE, AUTH, STOP, ACL_UP, ACL_DOWN, SYNC_FULL } Kind;
typedef struct {
    Kind kind;
    esp_bd_addr_t addr;
    int value;
    uint16_t handle;
} Event;

esp_err_t radio_start(void);
bool radio_next(Event *e);
void pair_window(const uint8_t *addr);
