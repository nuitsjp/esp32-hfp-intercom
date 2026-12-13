#pragma once
#include <stdint.h>
#include <stdbool.h>

enum button { KEY_NONE = -1, KEY_LEFT, KEY_RIGHT, HOLD_LEFT, HOLD_RIGHT };
typedef struct {
    uint32_t changed, since;
    unsigned mask, held;
    bool armed;
} buttons_t;

// A tap fires on release. A hold fires once, without a tap before or after it.
static inline enum button button_press(buttons_t *keys, unsigned mask, uint32_t now_ms)
{
    if (mask != keys->mask) {
        keys->changed = now_ms;
        keys->mask = mask;
        if (mask == 3 || (mask && keys->held && mask != keys->held)) {
            keys->held = 0;
            keys->armed = false;
        }
    }
    if (now_ms - keys->changed < 30) return KEY_NONE;
    if (!mask) {
        keys->armed = true;
        unsigned tap = keys->held;
        keys->held = 0;
        if (tap) return tap == 1 ? KEY_LEFT : KEY_RIGHT;
    } else if (keys->armed) {
        keys->armed = false;
        keys->held = mask;
        keys->since = now_ms;
    } else if (keys->held && now_ms - keys->since >= 2000) {
        keys->held = 0;
        return mask == 1 ? HOLD_LEFT : HOLD_RIGHT;
    }
    return KEY_NONE;
}
