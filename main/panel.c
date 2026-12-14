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
static DMA_ATTR uint16_t pixels[W*ROW];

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
    {14,17,17,15,1,1,14}, {0,0,0,0,0,0,0}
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
    if (ink[row] == fg && paper[row] == bg && !strcmp(last[row], s)) return;
    snprintf(last[row], sizeof last[row], "%.*s", COLS, s);
    ink[row] = fg;
    paper[row] = bg;
    for (int i = 0; i < W*ROW; i++) pixels[i] = __builtin_bswap16(bg);
    int x0 = (W - 12 * strlen(last[row])) / 2;
    for (int i = 0; last[row][i]; ++i) {
        char c = last[row][i];
        int k = c >= 'A' && c <= 'Z' ? c-'A' : c >= '0' && c <= '9' ? c-'0'+26 : 36;
        for (int y = 0; y < 14; y++)
            for (int x = 0; x < 10; x++)
                if (alphabet[k][y/2] & (16 >> (x/2)))
                    pixels[(5+y)*W+x0+i*12+x] = __builtin_bswap16(fg);
    }
    ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(lcd, 0, row*ROW, W, (row+1)*ROW, pixels));
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(io, -1, NULL, 0));
}

void display(const char *state, const char *a, const char *b, const char *action,
             const char *keys, bool active)
{
    uint16_t accent = active ? 0x5ff3 : 0xfda6;
    line(0, "INTERCOM", 0x9e3f, 0x0883);
    line(1, state, accent, 0x0883);
    line(2, "A  BTR5", 0x865f, 0x10e5);
    line(3, a, 0xffff, 0x10e5);
    line(4, "B  BTR7", 0x865f, 0x0883);
    line(5, b, 0xffff, 0x0883);
    line(6, "", 1, 0x0883);
    line(7, action, 0x0883, accent);
    line(8, keys, 0xffff, 0x0883);
    line(9, !strcmp(state, "RADIO OFF") ? "" : "HOLD35 OFF", 0x9e3f, 0x0883);
    gpio_set_level(4, 1);
}
