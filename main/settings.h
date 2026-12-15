#pragma once
#include "esp_bt_defs.h"
#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum { NAME_LEN = 11, DEFAULT_VOLUME = 8, MAX_VOLUME = 15 };

typedef struct {
    esp_bd_addr_t addr[2];
    char name[2][NAME_LEN + 1];
    uint8_t volume[2];
    // Resume interrupted key removal without guessing which bonds to delete.
    esp_bd_addr_t pending;
    uint8_t resetting;
} Settings;

#define EMPTY_SETTINGS ((Settings){.volume = {DEFAULT_VOLUME, DEFAULT_VOLUME}})

static inline bool same(const uint8_t *a, const uint8_t *b)
{
    return !memcmp(a, b, sizeof(esp_bd_addr_t));
}

static inline bool present(const uint8_t *a)
{
    return !same(a, (esp_bd_addr_t){0});
}

esp_err_t settings_load(Settings *settings);
esp_err_t settings_save(const Settings *settings);
