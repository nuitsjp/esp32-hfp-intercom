// T-Display V1.1, USB connector at the bottom. Update on state changes only.
#include <stdio.h>
#include <string.h>
#include "driver/gpio.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_io_spi.h"
#include "display.h"

static esp_lcd_panel_io_handle_t io;
static esp_lcd_panel_handle_t panel;
static uint16_t strip[8][135] DMA_ATTR;

void display_init(void)
{
    spi_bus_config_t bus = {.mosi_io_num=19, .sclk_io_num=18, .miso_io_num=-1,
                            .quadwp_io_num=-1, .quadhd_io_num=-1};
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO));
    esp_lcd_panel_io_spi_config_t spi = {
        .cs_gpio_num=5, .dc_gpio_num=16, .pclk_hz=8000000, .trans_queue_depth=1,
        .lcd_cmd_bits=8, .lcd_param_bits=8, .flags.sio_mode=1,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI2_HOST, &spi, &io));
    esp_lcd_panel_dev_config_t cfg = {
        .reset_gpio_num=23, .rgb_ele_order=LCD_RGB_ELEMENT_ORDER_RGB, .bits_per_pixel=16,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(io, &cfg, &panel));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(panel, 52, 40));
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel, true));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));
    uint8_t format = 0;
    ESP_ERROR_CHECK(esp_lcd_panel_io_rx_param(io, 0x0c, &format, 1));
    printf("LCD ST7789 RDDCOLMOD=0x%02x\n", format);
    ESP_ERROR_CHECK(gpio_set_direction(GPIO_NUM_4, GPIO_MODE_OUTPUT));
}

void display_status(const screen_t *s)
{
    static screen_t last;
    if (!memcmp(s, &last, sizeof(*s))) return;
    last = *s;
    for (int y = 0; y < 240; y += 8) {
        screen_strip(s, y, strip);
        ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(panel, 0, y, 135, y+8, strip));
        // Wait for the previous DMA transfer before reusing this 2160-byte strip.
        ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(io, -1, NULL, 0));
    }
    ESP_ERROR_CHECK(gpio_set_level(GPIO_NUM_4, 1));
    // Never copy a device name or address from the selection screens to this log.
    if (!strcmp(s->title, "INTERCOM"))
        printf("PANEL %s | %s | %s | %s | L=%s R=%s\n",
               s->info, s->upper, s->lower, s->detail, s->left, s->right);
}
