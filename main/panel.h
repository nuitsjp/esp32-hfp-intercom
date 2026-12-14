#pragma once
#include <stdbool.h>
enum { NEXT = 1, OK, POWER };
void panel_init(void);
int button(unsigned now);
void display(const char *state, const char *a, const char *b, const char *action,
             const char *keys, bool active);
