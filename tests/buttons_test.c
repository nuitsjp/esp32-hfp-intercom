#include "buttons.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    buttons_t b = {0};
    // A key held during reset cannot start the radio.
    assert(button_press(&b, 1, 0) == KEY_NONE);
    assert(button_press(&b, 1, 2900) == KEY_NONE);
    assert(button_press(&b, 0, 3000) == KEY_NONE);
    assert(button_press(&b, 0, 3030) == KEY_NONE);
    // Contact bounce and a tap.
    assert(button_press(&b, 1, 3050) == KEY_NONE);
    assert(button_press(&b, 0, 3056) == KEY_NONE);
    assert(button_press(&b, 1, 3065) == KEY_NONE);
    assert(button_press(&b, 1, 3095) == KEY_NONE);
    assert(button_press(&b, 0, 3150) == KEY_NONE);
    assert(button_press(&b, 0, 3179) == KEY_NONE);
    assert(button_press(&b, 0, 3180) == KEY_LEFT);
    assert(button_press(&b, 0, 3200) == KEY_NONE);
    // A long confirmation must not emit a second event at release.
    assert(button_press(&b, 2, 3300) == KEY_NONE);
    assert(button_press(&b, 2, 3330) == KEY_NONE);
    assert(button_press(&b, 2, 5329) == KEY_NONE);
    assert(button_press(&b, 2, 5330) == HOLD_RIGHT);
    assert(button_press(&b, 2, 6000) == KEY_NONE);
    assert(button_press(&b, 0, 6100) == KEY_NONE);
    assert(button_press(&b, 0, 6130) == KEY_NONE);
    // Overlapping keys cancel the action until both have been released.
    assert(button_press(&b, 1, 6200) == KEY_NONE);
    assert(button_press(&b, 1, 6230) == KEY_NONE);
    assert(button_press(&b, 3, 6350) == KEY_NONE);
    assert(button_press(&b, 3, 6400) == KEY_NONE);
    assert(button_press(&b, 2, 6500) == KEY_NONE);
    assert(button_press(&b, 2, 8900) == KEY_NONE);
    assert(button_press(&b, 0, 8950) == KEY_NONE);
    assert(button_press(&b, 0, 8980) == KEY_NONE);
    assert(button_press(&b, 1, UINT32_MAX-50) == KEY_NONE);
    assert(button_press(&b, 1, UINT32_MAX-20) == KEY_NONE);
    assert(button_press(&b, 1, 1980) == HOLD_LEFT);
    assert(button_press(&b, 0, 1990) == KEY_NONE);
    assert(button_press(&b, 0, 2020) == KEY_NONE);
    puts("PASS buttons: held at boot, bounce, short/long, release, chord, wrap");
}
