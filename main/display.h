#pragma once
#include "panel.h"

void display_init(void);
void display_status(const screen_t *screen);
void screen_strip(const screen_t *screen, int y, uint16_t pixels[8][135]);
