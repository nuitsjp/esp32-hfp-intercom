#include "display.h"
#include <string.h>

// RGB565, five columns per glyph, top pixel in bit 0.
enum { NAVY=0x0863, SURFACE=0x1106, WHITE=0xf7bf, SOFT=0x9d56,
       GREEN=0x4fd3, BLUE=0x661f, GOLD=0xfda8, RED=0xfb4b };
static const uint8_t glyph[91][5] = {
    ['A']={126,9,9,9,126}, ['B']={127,73,73,73,54},
    ['C']={62,65,65,65,34}, ['D']={127,65,65,34,28},
    ['E']={127,73,73,73,65}, ['F']={127,9,9,9,1},
    ['G']={62,65,73,73,122}, ['H']={127,8,8,8,127},
    ['I']={0,65,127,65,0}, ['J']={32,64,65,63,1},
    ['K']={127,8,20,34,65}, ['L']={127,64,64,64,64},
    ['M']={127,2,12,2,127}, ['N']={127,4,8,16,127},
    ['O']={62,65,65,65,62}, ['P']={127,9,9,9,6},
    ['Q']={62,65,81,33,94}, ['R']={127,9,25,41,70},
    ['S']={38,73,73,73,50}, ['T']={1,1,127,1,1},
    ['U']={63,64,64,64,63}, ['V']={31,32,64,32,31},
    ['W']={63,64,56,64,63}, ['X']={99,20,8,20,99},
    ['Y']={3,4,120,4,3}, ['Z']={97,81,73,69,67},
    ['0']={62,81,73,69,62}, ['1']={0,66,127,64,0},
    ['2']={98,81,73,73,70}, ['3']={34,65,73,73,54},
    ['4']={24,20,18,127,16}, ['5']={39,69,69,69,57},
    ['6']={62,73,73,73,50}, ['7']={1,113,9,5,3},
    ['8']={54,73,73,73,54}, ['9']={38,73,73,73,62},
    ['?']={2,1,89,9,6}, ['-']={8,8,8,8,8},
    [':']={0,54,54,0,0}, ['.']={0,96,96,0,0},
};

static void line(uint16_t px[8][135], int offset, int center, const char *s, int scale, uint16_t color)
{
    if (!*s || offset >= scale * 7 || offset <= -8) return;
    int x = center - ((int)strlen(s) * 6 - 1) * scale / 2;
    for (; *s; ++s, x += 6*scale) {
        unsigned ch = (unsigned char)*s;
        if (ch == ' ') continue;
        if (ch >= 'a' && ch <= 'z') ch -= 'a'-'A';
        if (ch > 'Z' || !(ch >= 'A' || (ch >= '0' && ch <= '9') ||
                          ch == '-' || ch == ':' || ch == '.')) ch = '?';
        for (int dy = 0; dy < 8; ++dy) {
            int row = offset + dy;
            if (row < 0 || row >= scale*7) continue;
            for (int dx = 0; dx < 5*scale; ++dx) {
                if (glyph[ch][dx/scale] & (1u << (row/scale)))
                    px[dy][x+dx] = __builtin_bswap16(color);
            }
        }
    }
}

void screen_strip(const screen_t *s, int y, uint16_t px[8][135])
{
    uint16_t accent = s->alert ? RED : s->live ? GREEN : BLUE;
    bool home = !strcmp(s->title, "INTERCOM") || !strcmp(s->title, "SETUP");
    bool erase = !strncmp(s->title, "REMOVE ", 7);
    uint16_t action = s->live ? GREEN : BLUE;
    for (int dy = 0; dy < 8; ++dy) {
        int row = y + dy;
        for (int x = 0; x < 135; ++x) {
            uint16_t color = NAVY;
            if (row < 3) color = accent;
            if ((row >= 55 && row < 94) || (row >= 99 && row < 138)) color = SURFACE;
            if (row >= 200 && row < 237) {
                if (x >= 2 && x < 66 && s->left[0]) color = erase ? SURFACE : action;
                if (x >= 69 && x < 133 && s->right[0]) color = erase ? RED : SURFACE;
            }
            px[dy][x] = __builtin_bswap16(color);
        }
    }
    line(px, y-11, 67, s->title, 2, WHITE);
    line(px, y-33, 67, s->info, 2, !strcmp(s->info, "RADIO OFF") ? GOLD : accent);
    line(px, y-(home ? 64 : 68), 67, s->upper, home ? 3 : 2, WHITE);
    line(px, y-(home ? 108 : 112), 67, s->lower, home ? 3 : 2, WHITE);
    line(px, y-149, 67, s->detail, 2, s->alert || s->live ? accent : WHITE);
    line(px, y-174, 67, s->hint, 2, SOFT);
    if (s->left[0]) {
        line(px, y-204, 34, "L", 1, erase ? SOFT : NAVY);
        line(px, y-217, 34, s->left, 2, erase ? WHITE : NAVY);
    }
    if (s->right[0]) {
        line(px, y-204, 101, "R", 1, erase ? NAVY : SOFT);
        line(px, y-217, 101, s->right, 2, erase ? NAVY : WHITE);
    }
}
