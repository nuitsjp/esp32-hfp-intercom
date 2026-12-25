#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "settings.h"

typedef enum { PROFILE, SPEAKER, CONTROL, AUDIO_EVENT, FOUND, SCAN_END, REMOVE,
               AUTH, STOP, ACL_UP, ACL_DOWN, SYNC_FULL, BOND_ERROR } Kind;
typedef struct {
    int value;
    esp_bd_addr_t addr;
    uint16_t handle;
    char name[NAME_LEN + 1];
    uint8_t kind;
    bool hfp;
} Event;

esp_err_t radio_start(void);
bool radio_next(Event *e);
void pair_window(const uint8_t *addr);
