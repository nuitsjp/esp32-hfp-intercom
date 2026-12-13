#include <stdio.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "driver/gpio.h"
#include "esp_bt.h"
#include "esp_gap_bt_api.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "gateway.h"
#include "buttons.h"
#include "display.h"
#include "diagnostic.h"
#include "relay.h"

static panel_t panel;
static QueueHandle_t events;
static nvs_handle_t slots;
static const char *const slot_key[] = {"A", "B"};

static bool selftest(int side)
{
    bool ok = relay_selftest();
    panel.message = !ok ? "TEST FAIL" : side == 0 ? "A TEST OK" : side == 1 ? "B TEST OK" : "TEST OK";
    panel.alert = !ok;
    printf("TEST relay=%s radio=off\n", ok ? "PASS" : "FAIL");
    return ok;
}

static void redraw(void)
{
    screen_t view;
    panel_screen(&panel, &view);
    display_status(&view);
}

static void on_event(const gateway_notice_t *notice)
{
    // Bluedroid never waits for an LCD transfer or a flash write.
    if (!xQueueSend(events, notice, 0)) puts("ERROR panel queue full");
}

bool board_start(uint8_t saved[2][6])
{
    esp_err_t rc = nvs_flash_init();
    if (rc == ESP_OK) rc = nvs_open("intercom", NVS_READWRITE, &slots);
    if (rc != ESP_OK) {
        printf("ERROR nvs %s\n", esp_err_to_name(rc));
        return false;
    }
    for (int i = 0; i < 2; i++) {
        size_t size = 6;
        rc = nvs_get_blob(slots, slot_key[i], saved[i], &size);
        if (rc == ESP_ERR_NVS_NOT_FOUND) memset(saved[i], 0, 6);
        else if (rc != ESP_OK || size != 6) {
            printf("ERROR slot %c read %s size=%u\n", 'A'+i, esp_err_to_name(rc), (unsigned)size);
            nvs_close(slots);
            return false;
        }
        printf("SLOT %c %s\n", 'A'+i, rc == ESP_OK ? "saved" : "empty");
    }
    esp_bt_controller_config_t config = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_bt_controller_init(&config));
    ESP_ERROR_CHECK(esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT));
    ESP_ERROR_CHECK(esp_bredr_sco_datapath_set(ESP_SCO_DATA_PATH_HCI));
    return gateway_start(on_event);
}

static bool bonded(const uint8_t *address)
{
    int n = esp_bt_gap_get_bond_device_num();
    if (n <= 0) return false;
    esp_bd_addr_t *devices = calloc(n, sizeof(*devices));
    if (!devices) return false;
    bool found = false;
    if (esp_bt_gap_get_bond_device_list(&n, devices) == ESP_OK)
        for (int i = 0; i < n; i++) if (!memcmp(devices[i], address, 6)) found = true;
    free(devices);
    return found;
}

bool board_assign(int side, const uint8_t *address)
{
    if (address && !bonded(address)) {
        printf("ERROR slot %c not bonded\n", 'A'+side);
        return false;
    }
    esp_err_t rc = address ? nvs_set_blob(slots, slot_key[side], address, 6)
                           : nvs_erase_key(slots, slot_key[side]);
    if (rc == ESP_OK) rc = nvs_commit(slots);
    printf("SLOT %c %s rc=%s\n", 'A'+side, address ? "save" : "remove", esp_err_to_name(rc));
    return rc == ESP_OK;
}

bool board_remove(const uint8_t *address)
{
    esp_bd_addr_t target;
    memcpy(target, address, sizeof(target));
    return esp_bt_gap_remove_bond_device(target) == ESP_OK;
}

void board_reset(void)
{
    if (panel.online) {
        gateway_stop();
        ESP_ERROR_CHECK(esp_bt_controller_disable());
        puts("RADIO stopped");
        uart_wait_tx_done(UART_NUM_0, pdMS_TO_TICKS(100));
    }
    esp_restart();
}

static void status(void)
{
    diagnostic("STATUS ms=%lld radio=%s heap=%" PRIu32 " low=%" PRIu32 " largest=%zu\r\n",
           esp_timer_get_time() / 1000, panel.online ? "on" : "off", esp_get_free_heap_size(),
           esp_get_minimum_free_heap_size(), heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    if (panel.online) gateway_status();
}

static void command(const char *line)
{
    if (!strcmp(line, "status")) {
        status();
    } else if (!strcmp(line, "test") && !panel.online) {
        selftest(-1);
    } else if (!strcmp(line, "radio on") && !panel.online) {
        panel_power(&panel, esp_timer_get_time() / 1000, false, false);
    } else if (!strcmp(line, "reset")) {
        board_reset();
    } else if (panel.online && panel.busy != READY) {
        puts("BUSY panel");
    } else if (panel.online && (!strcmp(line, "save A") || !strcmp(line, "save B"))) {
        panel_save(&panel, line[5]-'A');
        printf("SAVE %c %s\n", line[5], panel.message);
    } else if (panel.online) {
        gateway_command(line);
    } else {
        puts("OFFLINE: test | status | radio on | reset");
    }
}

void app_main(void)
{
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    uint32_t flash = 0;
    ESP_ERROR_CHECK(esp_flash_get_size(NULL, &flash));
    printf("P0 idf=%s rev=%u cores=%u flash=%lu slot=%s acl=%d sync=%d\n",
           esp_get_idf_version(), chip.revision, chip.cores, (unsigned long)flash,
           esp_ota_get_running_partition()->label, CONFIG_BTDM_CTRL_BR_EDR_MAX_ACL_CONN,
           CONFIG_BTDM_CTRL_BR_EDR_MAX_SYNC_CONN);
    bool ok = selftest(-1);
    display_init();
    redraw();
    if (!ok) return;
    events = xQueueCreate(24, sizeof(gateway_notice_t));
    ESP_ERROR_CHECK(events ? ESP_OK : ESP_ERR_NO_MEM);
    const gpio_config_t pins = {
        .pin_bit_mask = (1ULL << GPIO_NUM_0) | (1ULL << GPIO_NUM_35),
        .mode = GPIO_MODE_INPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&pins));
    buttons_t keys = {.changed = esp_timer_get_time() / 1000};
    printf("KEYS gpio0=%d gpio35=%d\n", gpio_get_level(GPIO_NUM_0), gpio_get_level(GPIO_NUM_35));
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0, 512, 2048, 0, NULL, 0));
    uart_vfs_dev_use_driver(UART_NUM_0);
    status();
    char line[64];
    unsigned n = 0;
    int64_t next = 0;
    while (true) {
        bool changed = false;
        gateway_notice_t notice;
        while (xQueueReceive(events, &notice, 0)) {
            panel_event(&panel, &notice, esp_timer_get_time() / 1000);
            if (notice.event != GW_FOUND) changed = true;
        }
        uint8_t ch;
        if (uart_read_bytes(UART_NUM_0, &ch, 1, pdMS_TO_TICKS(10)) == 1) {
            if (ch == '\r' || ch == '\n') {
                if (n && n < sizeof(line)) {
                    line[n] = '\0';
                    command(line);
                    changed = true;
                }
                n = 0;
            } else if (n < sizeof(line)) {
                line[n++] = ch;
            }
        }
        unsigned mask = (gpio_get_level(GPIO_NUM_0) == 0 ? 1u : 0u) |
                        (gpio_get_level(GPIO_NUM_35) == 0 ? 2u : 0u);
        uint32_t now = esp_timer_get_time() / 1000;
        enum button key = button_press(&keys, mask, now);
        if (key != KEY_NONE) {
            diagnostic("KEY %c radio=%s hold=%d\r\n", 'A'+(key & 1), panel.online ? "on" : "off", key >= HOLD_LEFT);
            if (!panel.online && key <= KEY_RIGHT) selftest(key);
            else panel_key(&panel, key, now);
            changed = true;
        }
        if (panel.busy != READY) {
            panel_timeout(&panel, now);
            if (panel.busy == READY) changed = true;
        }
        if (panel.online && esp_timer_get_time() >= next) {
            status();
            next = esp_timer_get_time() + 5000000;
        }
        if (changed) redraw();
    }
}
