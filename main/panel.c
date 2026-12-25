#include "panel.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_attr.h"
#include <stdio.h>
#include <string.h>

enum { W = 135, ROW = 24, COLS = 11 };
static esp_lcd_panel_handle_t lcd;
static esp_lcd_panel_io_handle_t io;
static DMA_ATTR uint16_t pixels[22*14];

// Hand-drawn 5x7 glyphs, most significant pixel on the left.
static const uint8_t alphabet[][7] = {
    {14,17,17,31,17,17,17}, {30,17,17,30,17,17,30}, {15,16,16,16,16,16,15},
    {30,17,17,17,17,17,30}, {31,16,16,30,16,16,31}, {31,16,16,30,16,16,16},
    {15,16,16,23,17,17,15}, {17,17,17,31,17,17,17}, {14,4,4,4,4,4,14},
    {7,2,2,2,2,18,12}, {17,18,20,24,20,18,17}, {16,16,16,16,16,16,31},
    {17,27,21,21,17,17,17}, {17,25,25,21,19,19,17}, {14,17,17,17,17,17,14},
    {30,17,17,30,16,16,16}, {14,17,17,17,21,18,13}, {30,17,17,30,20,18,17},
    {15,16,16,14,1,1,30}, {31,4,4,4,4,4,4}, {17,17,17,17,17,17,14},
    {17,17,17,17,17,10,4}, {17,17,17,21,21,27,17}, {17,17,10,4,10,17,17},
    {17,17,10,4,4,4,4}, {31,1,2,4,8,16,31},
    {14,17,19,21,25,17,14}, {4,12,4,4,4,4,14}, {14,17,1,2,4,8,31},
    {30,1,1,14,1,1,30}, {2,6,10,18,31,2,2}, {31,16,16,30,1,1,30},
    {14,16,16,30,17,17,14}, {31,1,2,4,8,8,8}, {14,17,17,14,17,17,14},
    {14,17,17,15,1,1,14}, {0,0,0,0,0,0,0},
    {0,0,0,31,0,0,0}, {0,4,4,31,4,4,0}, {1,2,2,4,8,8,16},
    {0,4,4,0,4,4,0}, {0,0,0,0,0,12,12}, {14,17,1,2,4,0,4},
    {0,0,31,0,31,0,0}, {14,8,8,8,8,8,14}, {14,2,2,2,2,2,14}
};

void panel_init(void)
{
    gpio_config_t keys = {.pin_bit_mask = (1ULL<<35) | 1, .mode = GPIO_MODE_INPUT};
    ESP_ERROR_CHECK(gpio_config(&keys));
    ESP_ERROR_CHECK(gpio_pullup_en(0));
    ESP_ERROR_CHECK(gpio_set_direction(4, GPIO_MODE_OUTPUT));
    ESP_ERROR_CHECK(gpio_set_level(4, 0));
    spi_bus_config_t spi = {.sclk_io_num=18, .mosi_io_num=19, .miso_io_num=-1,
        .quadwp_io_num=-1, .quadhd_io_num=-1, .max_transfer_sz=sizeof pixels};
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &spi, SPI_DMA_CH_AUTO));
    esp_lcd_panel_io_spi_config_t bus = {.cs_gpio_num=5, .dc_gpio_num=16,
        .pclk_hz=20000000, .lcd_cmd_bits=8, .lcd_param_bits=8, .trans_queue_depth=1};
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &bus, &io));
    esp_lcd_panel_dev_config_t panel = {.reset_gpio_num=23, .bits_per_pixel=16,
        .rgb_ele_order=LCD_RGB_ELEMENT_ORDER_RGB};
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(io, &panel, &lcd));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(lcd));
    ESP_ERROR_CHECK(esp_lcd_panel_init(lcd));
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(lcd, 52, 40));
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(lcd, true));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(lcd, true));
}

int button(unsigned now)
{
    static unsigned changed, down;
    static int raw, stable;
    static bool armed, held;
    int key = !gpio_get_level(35) ? OK : !gpio_get_level(0) ? NEXT : 0;
    if (raw != key) { raw = key; changed = now; }
    if (now - changed < 35) return 0;
    if (!armed) { armed = !key; return 0; }
    if (key == OK && stable == OK && !held && now - down >= 1600) {
        held = true;
        return POWER;
    }
    if (key == stable) return 0;
    int prev = stable;
    stable = key;
    if (key) { down = now; held = false; return 0; }
    return held ? 0 : prev;
}

static void line(int row, const char *s, uint16_t fg, uint16_t bg)
{
    static char last[10][COLS + 1];
    static uint16_t ink[10], paper[10];
    int len = strlen(s), old = strlen(last[row]);
    if (len > COLS) len = COLS;
    int origin = (W - 12*len) / 2;
    int left = 0, right = W, top = 0, height = ROW;
    if (paper[row] == bg) {
        // With unchanged paper only the centered glyph area can differ.
        top = 5;
        height = 14;
        int widest = len > old ? len : old;
        left = (W - 12*widest) / 2;
        right = left + 12*widest - 2;
        if (len == old && ink[row] == fg) {
            int i = 0;
            while (i < len && s[i] == last[row][i]) ++i;
            if (i == len) return;
            left += i*12;
            while (s[old-1] == last[row][old-1]) { --old; right -= 12; }
        }
    }
    memcpy(last[row], s, len);
    last[row][len] = 0;
    ink[row] = fg;
    paper[row] = bg;

    const uint8_t *glyph[COLS];
    for (int i = 0; i < len; ++i) {
        static const char glyphs[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 -+/:.?=[]";
        const char *g = strchr(glyphs, s[i]);
        glyph[i] = alphabet[g ? g-glyphs : 36];
    }
    uint16_t pen = __builtin_bswap16(fg), paper_color = __builtin_bswap16(bg);
    // One tile holds two adjacent glyphs or a full-height strip on a color change.
    for (int x = left; x < right; ) {
        // Glyphs start at odd x. End tiles at odd x too, never split a 2x2 dot.
        int width = x == 0 ? 11 : height == ROW ? 12 : 22;
        if (width > right-x) width = right-x;
        for (int j = 0; j < width*height; ++j) pixels[j] = paper_color;
        for (int i = 0; i < len; ++i) {
            int dx = origin + 12*i - x;
            if (dx+10 <= 0 || dx >= width) continue;
            for (int j = 0; j < 10; j += 2) {
                if (dx+j < 0 || dx+j >= width) continue;
                int k = (5-top)*width + dx+j;
                int mask = 16 >> (j/2);
                for (int y = 0; y < 7; ++y, k += 2*width) {
                    uint16_t color = (glyph[i][y] & mask) ? pen : paper_color;
                    pixels[k] = pixels[k+1] = pixels[k+width] = pixels[k+width+1] = color;
                }
            }
        }
        int y = row*ROW + top;
        ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(lcd, x, y, x+width, y+height, pixels));
        ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(io, -1, NULL, 0));
        x += width;
    }
}

static void volume_digits(char *digits, unsigned level)
{
    digits[0] = '0' + level / 10;
    digits[1] = '0' + level % 10;
}

void display(const Panel *p)
{
    enum { BG = 0x0883, BAND = 0x10e5, TITLE = 0x9e3f, LABEL = 0x865f,
           WHITE = 0xffff, GREEN = 0x5ff3, AMBER = 0xfda6, RED = 0xfaed };
    const char *title = "", *action = p->action, *keys = "0 NEXT 35OK";
    const char *msg = p->notice ? p->notice : "";
    uint16_t accent = AMBER, button_color = AMBER;
    uint16_t ink[] = {LABEL, WHITE, LABEL, WHITE};
    char names[2][COLS+1] = {"A ", "B "}, tmp[2][20], bar[COLS+1] = "[---------]";
    const char *rows[4];
    for (int i = 0; i < 2; ++i) {
        if (p->name[i][0]) memcpy(names[i]+2, p->name[i], COLS-2);
        else strcpy(names[i]+2, "EMPTY");
        rows[2*i] = names[i];
        rows[2*i+1] = p->name[i][0] ? p->status[i] : "NOT PAIRED";
    }
    switch (p->page) {
    case OFF:
        title = "RADIO OFF"; action = "START"; keys = "35 START";
        break;
    case CONNECTING:
        title = p->notice ? p->notice : "CONNECTING";
        msg = ""; action = "CANCEL"; keys = "35 CANCEL";
        break;
    case TALKING:
        title = "TALKING";
        accent = GREEN;
        if (strcmp(action, "END CALL")) button_color = GREEN;
        for (int i = 0; i < 2; ++i) {
            strcpy(tmp[i], "MSBC  V00");
            volume_digits(tmp[i]+7, p->volume[i]);
            rows[2*i+1] = tmp[i];
        }
        break;
    case VOLUME: {
        unsigned v = p->volume[p->slot];
        title = p->slot ? "VOL B" : "VOL A";
        accent = button_color = GREEN;
        rows[0] = p->name[p->slot];
        strcpy(tmp[0], "LEVEL 00/15");
        volume_digits(tmp[0]+6, v);
        rows[1] = tmp[0];
        memset(bar + 1, '=', (v * 9 + 7) / 15);
        rows[2] = bar; ink[2] = GREEN;
        strcpy(tmp[1], "AUTO OK 0S");
        tmp[1][8] += p->seconds;
        rows[3] = tmp[1]; ink[3] = TITLE;
        action = "0 -    35 +"; keys = "TALKING...";
        break;
    }
    case MENU:
        title = p->name[0][0] && p->name[1][0] ? "READY" : "SETUP";
        if (p->checking) { title = "TEST ONLY"; keys = "35 END"; }
        break;
    case SCANNING:
        title = p->slot ? "PAIR B" : "PAIR A";
        rows[0] = "SCANNING..."; ink[0] = WHITE;
        rows[1] = "SET PAIR"; ink[1] = TITLE;
        rows[2] = "MODE ON HF"; ink[2] = TITLE;
        rows[3] = ""; action = "CANCEL"; keys = "35 CANCEL";
        break;
    case PICK:
        title = p->slot ? "PICK B" : "PICK A";
        if (p->pick < p->found) {
            snprintf(tmp[0], sizeof tmp[0], "FOUND %u/%u", p->pick + 1, p->found);
            rows[0] = tmp[0]; rows[1] = p->candidate;
            snprintf(tmp[1], sizeof tmp[1], "RSSI %d", p->rssi);
            rows[2] = p->rssi == 127 ? "RSSI ?" : tmp[1];
            rows[3] = p->hfp ? "HFP READY" : "HFP?";
            action = "PAIR THIS"; button_color = GREEN;
        } else {
            action = p->pick == p->found ? "RESCAN" : "CANCEL";
            rows[0] = "OPTION"; rows[1] = action;
            rows[2] = rows[3] = "";
        }
        ink[2] = ink[3] = TITLE;
        break;
    case PAIRING:
        title = p->slot ? "PAIRING B" : "PAIRING A";
        rows[0] = p->candidate; rows[1] = p->checking ? "CHECK MSBC" : "AUTH...";
        rows[2] = "WAIT..."; ink[2] = TITLE; rows[3] = "";
        action = "CANCEL"; keys = "35 CANCEL";
        break;
    case CONFIRM_RESET:
        title = "RESET ALL";
        rows[0] = "FORGET BOTH"; ink[0] = RED; rows[1] = "A AND B ?";
        rows[2] = rows[3] = "";
        action = p->confirm ? "YES ERASE" : "NO CANCEL"; keys = "0 CHG  35OK";
        if (p->confirm) button_color = RED;
        break;
    case ERROR_PAGE:
        title = "ERROR"; accent = button_color = RED;
        action = "HOLD 35"; keys = "TO REBOOT";
        if (!p->notice) msg = "FAULT";
        break;
    }
    line(0, "INTERCOM", TITLE, BG);
    line(1, title, accent, BG);
    for (int i = 0; i < 4; ++i) line(2+i, rows[i], ink[i], i < 2 ? BAND : BG);
    line(6, msg, p->page == ERROR_PAGE ? RED : AMBER, BG);
    line(7, action, BG, button_color);
    line(8, keys, WHITE, BG);
    line(9, p->page == OFF ? "" : "HOLD35 OFF", TITLE, BG);
    static bool backlight_off = true;
    if (backlight_off != p->asleep) {
        backlight_off = p->asleep;
        ESP_ERROR_CHECK(gpio_set_level(4, !backlight_off));
    }
}
