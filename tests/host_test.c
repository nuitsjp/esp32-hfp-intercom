// Controller-free ESP32 integration test. The simulated controller exchanges
// H4 packets with the real Bluedroid host through its external-driver API.
#include <stdio.h>
#include <string.h>
#include "esp_bluedroid_hci.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "stack/hcidefs.h"
#include "../main/gateway.h"
#include "../main/diagnostic.h"
#include "../main/buttons.h"
#include "../main/display.h"

#define CHECK(x)                                                                                             \
    do {                                                                                                     \
        if (!(x)) {                                                                                          \
            printf("HOST FAIL line=%d %s\n", __LINE__, #x);                                                  \
            abort();                                                                                         \
        }                                                                                                    \
    } while (0)

static const esp_bluedroid_hci_driver_callbacks_t *host;
static esp_err_t bind_driver(const esp_bluedroid_hci_driver_callbacks_t *cb)
{
    host = cb;
    return ESP_OK;
}
static bool available(void)
{
    return true;
}

static uint16_t word(const uint8_t *p)
{
    return p[0] | p[1] << 8;
}

static void rx(uint8_t *p, unsigned n)
{
    CHECK(host->notify_host_recv(p, n) == 0);
}

// HCI events have a one-byte parameter count. H4 packet type 4 is an event.
#define EVENT(type, ...)                                                                                     \
    do {                                                                                                     \
        uint8_t msg[] = {4, type, 0, __VA_ARGS__};                                                           \
        msg[2] = sizeof(msg) - 3;                                                                            \
        rx(msg, sizeof(msg));                                                                                \
    } while (0)

static const uint8_t addr[2][6] = {{1, 0, 0, 0, 0, 2}, {2, 0, 0, 0, 0, 2}};
static const uint16_t audio[2] = {0x127, 0x143};
static _Atomic bool reject_next;
static _Atomic unsigned inquiries, slcs[2], setups[2];
static const uint8_t features[2][8] = {
    {0x87, 0x08, 0x01, 0x82, 0, 0x20, 0x08, 0x80}, // Sniff, SCO, CVSD, EV3, 2-EV3, SSP
    {1},                                           // SSP host
};
enum { ACL_BASE = 0x20 };

static void command(uint8_t *h)
{
    uint16_t op = word(h);
    const uint8_t *p = h + 3;
    uint8_t reply[262] = {4, HCI_COMMAND_COMPLETE_EVT, 4, 1, h[0], h[1], 0};
    uint8_t *r = reply + 7;
    unsigned n = 0;
#define STATUS() EVENT(HCI_COMMAND_STATUS_EVT, 0, 1, h[0], h[1])
    switch (op) {
    case HCI_RESET:
    case HCI_SET_EVENT_MASK:
    case HCI_SET_EVENT_FILTER:
    case HCI_WRITE_DEF_POLICY_SETTINGS:
    case HCI_WRITE_PAGE_TOUT:
    case HCI_WRITE_SCAN_ENABLE:
    case HCI_WRITE_INQUIRYSCAN_CFG:
    case HCI_WRITE_CLASS_OF_DEVICE:
    case HCI_WRITE_VOICE_SETTINGS:
    case HCI_WRITE_SCO_FLOW_CTRL_ENABLE:
    case HCI_SET_HC_TO_HOST_FLOW_CTRL:
    case HCI_HOST_BUFFER_SIZE:
    case HCI_WRITE_SIMPLE_PAIRING_MODE:
    case HCI_WRITE_ERRONEOUS_DATA_RPT:
    case HCI_CHANGE_LOCAL_NAME:
        break;
    case HCI_WRITE_POLICY_SETTINGS:
    case HCI_WRITE_LINK_SUPER_TOUT:
        r[0] = p[0];
        r[1] = p[1];
        n = 2;
        break;
    case HCI_INQUIRY:
        STATUS();
        for (int i = 0; i < 2; i++) {
            EVENT(HCI_INQUIRY_RESULT_EVT, 1, i + 1, 0, 0, 0, 0, 2, 1, 0, 0, 4, 4, 0x20, 1, 0);
        }
        EVENT(HCI_INQUIRY_COMP_EVT, 0);
        inquiries++;
        return;
    case HCI_READ_BUFFER_SIZE:
        r[0] = 0xfd;
        r[1] = 3;
        r[2] = 120;
        r[3] = 8;
        r[5] = 4;
        n = 7;
        break;
    case HCI_READ_LOCAL_VERSION_INFO:
        r[0] = r[3] = 8;
        n = 8;
        break;
    case HCI_READ_BD_ADDR:
        r[0] = 0xff;
        r[5] = 2;
        n = 6;
        break;
    case HCI_READ_LOCAL_SUPPORTED_CMDS:
        r[2] = 0xe9;
        r[3] = 1;
        n = 64;
        break;
    case HCI_READ_LOCAL_EXT_FEATURES:
        CHECK(p[0] < 2);
        r[0] = p[0];
        r[1] = 1;
        memcpy(r + 2, features[p[0]], 8);
        n = 10;
        break;
    case HCI_READ_LOCAL_NAME:
        memcpy(r, "Emulator", 8);
        n = 248;
        break;
    case HCI_CREATE_CONNECTION: {
        int i = p[0] - 1;
        CHECK(i >= 0 && i < 2 && !memcmp(p, addr[i], 6));
        CHECK(p[12] == 0);
        STATUS();
        EVENT(HCI_CONNECTION_COMP_EVT, 0, ACL_BASE + i, 0, p[0], 0, 0, 0, 0, 2, 1, 0);
        return;
    }
    case HCI_READ_RMT_VERSION_INFO:
        STATUS();
        EVENT(HCI_READ_RMT_VERSION_COMP_EVT, 0, p[0], p[1], 8, 0, 0, 0, 0);
        return;
    case HCI_READ_RMT_CLOCK_OFFSET:
        STATUS();
        EVENT(HCI_READ_CLOCK_OFF_COMP_EVT, 0, p[0], p[1], 1, 0);
        return;
    case HCI_READ_RMT_FEATURES:
    case HCI_READ_RMT_EXT_FEATURES: {
        STATUS();
        bool ext = op == HCI_READ_RMT_EXT_FEATURES;
        unsigned page = ext ? p[2] : 0;
        CHECK(page < 2);
        uint8_t f[16] = {4,
                         ext ? HCI_READ_RMT_EXT_FEATURES_COMP_EVT : HCI_READ_RMT_FEATURES_COMP_EVT,
                         ext ? 13 : 11,
                         0,
                         p[0],
                         p[1],
                         page,
                         1};
        memcpy(f + (ext ? 8 : 6), features[page], 8);
        rx(f, f[2] + 3);
        return;
    }
    case HCI_RMT_NAME_REQUEST: {
        STATUS();
        uint8_t name[258] = {4, HCI_RMT_NAME_REQUEST_COMP_EVT, 255, 0};
        memcpy(name + 4, p, 6);
        memcpy(name + 10, p[0] == 1 ? "Test A" : "Test B", 6);
        rx(name, sizeof(name));
        return;
    }
    case HCI_CHANGE_CONN_PACKET_TYPE:
        STATUS();
        EVENT(HCI_CONN_PKT_TYPE_CHANGE_EVT, 0, p[0], p[1], p[2], p[3]);
        return;
    case HCI_AUTHENTICATION_REQUESTED:
        STATUS();
        EVENT(HCI_AUTHENTICATION_COMP_EVT, 0, p[0], p[1]);
        return;
    case HCI_SET_CONN_ENCRYPTION:
        STATUS();
        EVENT(HCI_ENCRYPTION_CHANGE_EVT, 0, p[0], p[1], p[2]);
        return;
    case HCI_READ_ENCR_KEY_SIZE:
        r[0] = p[0];
        r[1] = p[1];
        r[2] = 16;
        n = 3;
        break;
    case HCI_ROLE_DISCOVERY:
        r[0] = p[0];
        r[1] = p[1];
        n = 3;
        break;
    case HCI_SETUP_ESCO_CONNECTION: {
        int i = word(p) - ACL_BASE;
        CHECK(i >= 0 && i < 2 && word(p + 12) == 0x60);
        CHECK(word(p + 2) == 8000 && word(p + 6) == 8000 && word(p + 10) == (i ? 12 : 10));
        CHECK(p[14] == (i ? 2 : 1) && (word(p + 15) & 0x4f) == (i ? 0 : 8));
        setups[i]++;
        if (reject_next) {
            EVENT(HCI_COMMAND_STATUS_EVT, HCI_ERR_MAX_NUM_OF_SCOS, 1, h[0], h[1]);
            reject_next = false;
            return;
        }
        uint16_t s = audio[i];
        STATUS();
        EVENT(HCI_ESCO_CONNECTION_COMP_EVT, 0, (uint8_t)s, s >> 8, i + 1, 0, 0, 0, 0, 2, 2, 12, 2, 60, 0, 60,
              0, 2);
        return;
    }
    case HCI_DISCONNECT:
        STATUS();
        EVENT(HCI_DISCONNECTION_COMP_EVT, 0, p[0], p[1], 0x16);
        return;
    case HCI_HOST_NUM_PACKETS_DONE:
        return;
    default:
        printf("Unexpected HCI command %04x\n", op);
        CHECK(false);
    }
    reply[2] += n;
    rx(reply, 7 + n);
#undef STATUS
}

// One dynamic channel for SDP (PSM 1), one for RFCOMM (PSM 3) per headset.
enum { SDP_CID = 0x51, RFC_CID = 0x53 };
static uint16_t local_cid[2][4];

static void acl_in(int i, uint16_t cid, const uint8_t *payload, unsigned n)
{
    uint8_t f[160] = {2, ACL_BASE + i, 0x20, 4 + n, 0, n, 0, cid, cid >> 8};
    CHECK(n <= sizeof(f) - 9);
    memcpy(f + 9, payload, n);
    rx(f, 9 + n);
}

static void rf_in(int i, uint8_t address, uint8_t type, const uint8_t *payload, unsigned n)
{
    uint8_t f[70] = {address, type, (n << 1) | 1};
    CHECK(n < 64);
    if (n) memcpy(f + 3, payload, n);
    unsigned crc = 0xff;
    for (unsigned j = 0; j < (type == 0xef ? 2 : 3); ++j) {
        crc ^= f[j];
        for (unsigned k = 0; k < 8; ++k) crc = (crc >> 1) ^ (crc & 1 ? 0xe0 : 0);
    }
    f[3 + n] = 0xff - crc;
    acl_in(i, local_cid[i][3], f, n + 4);
}

static void rf_out(int i, const uint8_t *p, unsigned len)
{
    static unsigned step[2];
    static char reply[2][512];
    if (p[1] == 0x3f || p[1] == 0x53) { // SABM or DISC
        if (p[1] == 0x3f && p[0] == 3) {
            step[i] = 0;
            reply[i][0] = 0;
        }
        rf_in(i, p[0], 0x73, NULL, 0); // UA
        return;
    }
    CHECK((p[1] & 0xef) == 0xef);
    unsigned n = p[2] >> 1;
    unsigned off = 3;
    if (!(p[2] & 1)) {
        n += p[3] << 7;
        ++off;
    }
    CHECK(n + off + 1 == len);
    if ((p[0] >> 2) && n) {
        static const char *const at[] = {"AT+CIND=?\r", "AT+CIND?\r", "AT+CMER=3,0,0,1\r"};
        static const char *const expect[] = {"+BRSF:", "+CIND:", "0,0,1,5,0,5,0", "OK"};
        if (step[i] == 4) return;
        size_t used = strlen(reply[i]);
        CHECK(used + n < sizeof(reply[i]));
        memcpy(reply[i] + used, p + off, n);
        reply[i][used + n] = 0;
        if (strstr(reply[i], "OK") && step[i] < 4) {
            CHECK(strstr(reply[i], expect[step[i]]));
            if (step[i] < 3) {
                const char *next = at[step[i]];
                rf_in(i, 0x11, 0xef, (const uint8_t *)next, strlen(next));
            }
            reply[i][0] = 0;
            step[i]++;
            if (step[i] == 4) slcs[i]++;
        }
        return;
    }
    if (n && (p[3] & 2)) {
        uint8_t msg[12];
        CHECK(n <= sizeof(msg));
        memcpy(msg, p + 3, n);
        msg[0] &= ~2;
        if (p[3] == 0x83) { // PN: non-credit based flow control
            msg[3] = 0;
            msg[9] = 0;
        }
        rf_in(i, 1, 0xef, msg, n);
        if (p[3] == 0xe3) { // MSC
            rf_in(i, 1, 0xef, p + 3, n);
            const char *brsf = i ? "AT+BRSF=640\r" : "AT+BRSF=0\r";
            rf_in(i, 0x11, 0xef, (const uint8_t *)brsf, strlen(brsf));
        }
    }
}

#define SIGNAL(...)                                                                                          \
    do {                                                                                                     \
        uint8_t sig[] = {__VA_ARGS__};                                                                       \
        acl_in(i, 1, sig, sizeof(sig));                                                                      \
    } while (0)

static void acl_out(int i, uint16_t cid, const uint8_t *p, unsigned len)
{
    CHECK(i >= 0 && i < 2 && len >= 4);
    uint8_t id = p[1];
    if (cid == 1) {
        switch (p[0]) {
        case 0x0a: // Information response, no L2CAP extended features.
            SIGNAL(0x0b, id, 8, 0, p[4], p[5], 0, 0, 0, 0, 0, 0);
            break;
        case 2: { // Connection request
            unsigned psm = word(p + 4);
            CHECK(psm == 1 || psm == 3);
            local_cid[i][psm] = word(p + 6);
            SIGNAL(3, id, 8, 0, 0x50 + psm, 0, p[6], p[7], 0, 0, 0, 0);
            SIGNAL(4, 0x80 + psm, 4, 0, p[6], p[7], 0, 0);
            break;
        }
        case 4: { // Configuration request
            CHECK(p[4] == SDP_CID || p[4] == RFC_CID);
            uint16_t c = local_cid[i][p[4] - 0x50];
            SIGNAL(5, id, 6, 0, c, c >> 8, 0, 0, 0, 0);
            break;
        }
        case 6:
            SIGNAL(7, id, 4, 0, p[4], p[5], p[6], p[7]);
            break;
        }
    } else if (cid == SDP_CID) {
        CHECK(p[0] == 6);
        // ServiceSearchAttributeResponse: Hands-Free 1.7, RFCOMM channel 2.
        uint8_t s[] = {7,    p[1], p[2], 0,    51,   0, 48, 0x35, 46,   0x35, 44,   9,    0,    1,
                       0x35, 3,    0x19, 0x11, 0x1e, 9, 0,  4,    0x35, 12,   0x35, 3,    0x19, 1,
                       0,    0x35, 5,    0x19, 0,    3, 8,  2,    9,    0,    9,    0x35, 8,    0x35,
                       6,    0x19, 0x11, 0x1e, 9,    1, 7,  9,    3,    0x11, 9,    0,    0,    0};
        acl_in(i, local_cid[i][1], s, sizeof(s));
    } else if (cid == RFC_CID) {
        rf_out(i, p, len);
    }
}

// Real H4 SCO frames carrying two distinguishable PCM16 sequences.
enum { PCM_BYTES = 120, PERIOD_US = 7500 };
static _Atomic unsigned sent[2];
static bool solo, tone_test;
static unsigned tone_samples;
static unsigned run;
// From simulated HCI input to the other simulated HCI output, including
// waiting for the opposite link's clock. No codec, air or acoustic delay.
enum { BIN_US = 100, BINS = 201, MINUTE = 8000 };
static struct {
    uint32_t input[8], hist[BINS], peak;
} timing[2];
static bool measuring;

static void timed_output(int source, unsigned sequence)
{
    uint32_t elapsed = (uint32_t)esp_timer_get_time() - timing[source].input[sequence % 8];
    unsigned bin = elapsed / BIN_US;
    timing[source].hist[bin < BINS ? bin : BINS - 1]++;
    if (elapsed > timing[source].peak) timing[source].peak = elapsed;
}

static unsigned percentile_bin(int i, unsigned rank)
{
    unsigned n = 0;
    for (unsigned b = 0; b < BINS; b++) {
        n += timing[i].hist[b];
        if (n >= rank) return b;
    }
    CHECK(false);
    return 0;
}

static void pattern(uint8_t *dst, int source, unsigned seq)
{
    for (unsigned j = 0; j < PCM_BYTES; ++j) dst[j] = (seq + j * 13) ^ (source ? 0xc3 : 0x17);
    memcpy(dst + 1, &seq, sizeof(seq));
    dst[5] = run;
}

static void audio_in(int i, unsigned seq)
{
    uint8_t f[4 + PCM_BYTES] = {3, (uint8_t)audio[i], audio[i] >> 8, PCM_BYTES};
    pattern(f + 4, i, seq);
    if (measuring) timing[i].input[seq % 8] = esp_timer_get_time();
    rx(f, sizeof(f));
}

static void audio_out(const uint8_t *p, unsigned n)
{
    int i = word(p + 1) == audio[0] ? 0 : 1;
    CHECK(word(p + 1) == audio[i] && n == PCM_BYTES + 4 && p[3] == PCM_BYTES);
    unsigned k = sent[i];
    uint8_t expected[PCM_BYTES] = {0};
    if (!solo && (i || k)) pattern(expected, 1 - i, i ? k : k - 1);
    if (tone_test) {
        CHECK(i == 0 && solo);
        for (unsigned j = 0; j < PCM_BYTES; j += 2) {
            unsigned pos = k * 60 + j / 2;
            int sample = (int16_t)word(p + 4 + j);
            CHECK(sample >= -512 && sample <= 512);
            if (pos >= 4000 || pos % 8 == 0)
                CHECK(sample == 0);
            else {
                CHECK(pos % 16 < 8 ? sample > 0 : sample < 0);
                tone_samples++;
            }
        }
    } else if (memcmp(p + 4, expected, PCM_BYTES)) {
        printf("PCM mismatch side=%c frame=%u got=%02x want=%02x\n", 'A' + i, k, p[4], expected[0]);
        CHECK(false);
    }
    if (measuring && (i || k)) timed_output(1 - i, i ? k : k - 1);
    sent[i]++;
}

static void send_packet(uint8_t *data, uint16_t len)
{
    if (data[0] == 1) {
        command(data + 1);
        return;
    }
    EVENT(HCI_NUM_COMPL_DATA_PKTS_EVT, 1, data[1], data[2] & 15, 1, 0);
    if (data[0] == 2)
        acl_out(data[1] - ACL_BASE, word(data + 7), data + 9, len - 9);
    else if (data[0] == 3)
        audio_out(data, len);
    else
        CHECK(false);
}

static void expect_state(int side, enum link_state expected)
{
    int64_t deadline = esp_timer_get_time() + 2000000;
    while (gateway_state(side) != expected) {
        CHECK(esp_timer_get_time() < deadline);
        vTaskDelay(1);
    }
}

static void duplex(unsigned frames)
{
    run++;
    sent[0] = sent[1] = 0;
    solo = false;
    for (unsigned k = 0; k < frames; ++k) {
        audio_in(0, k);
        audio_in(1, k);
        vTaskDelay(1);
    }
    vTaskDelay(2);
    printf("HOST packets A=%u B=%u\n", sent[0], sent[1]);
    CHECK(sent[0] == frames && sent[1] == frames);
}

static void connect(int i)
{
    unsigned before = slcs[i];
    gateway_command(i ? "connect B 02:00:00:00:00:02" : "connect A 02:00:00:00:00:01");
    expect_state(i, HFP);
    vTaskDelay(2);
    CHECK(slcs[i] == before + 1);
}

static void timer_tick(void *task)
{
    xTaskNotifyGive(task);
}

// N-05. Simulate button edges, but use the physical panel and real SPI DMA.
// Keep the panel explicitly offline. There are no actual headsets.
static _Atomic unsigned draws;
static unsigned max_draw_us;

static void redraw(void *unused)
{
    buttons_t keys = {.changed = esp_timer_get_time() / 1000};
    TickType_t at = xTaskGetTickCount();
    for (unsigned n = 0; n < 120; ++n) {
        unsigned mask = 1u << (n % 2);
        button_press(&keys, 0, esp_timer_get_time() / 1000);
        vTaskDelayUntil(&at, pdMS_TO_TICKS(50));
        button_press(&keys, 0, esp_timer_get_time() / 1000);
        button_press(&keys, mask, esp_timer_get_time() / 1000);
        vTaskDelayUntil(&at, pdMS_TO_TICKS(50));
        button_press(&keys, mask, esp_timer_get_time() / 1000);
        button_press(&keys, 0, esp_timer_get_time() / 1000);
        vTaskDelayUntil(&at, pdMS_TO_TICKS(50));
        int side = button_press(&keys, 0, esp_timer_get_time() / 1000);
        CHECK(side == (int)(n % 2));
        int64_t start = esp_timer_get_time();
        screen_t screen = {.title="INTERCOM", .info="RADIO OFF", .upper="A IDLE", .lower="B IDLE",
                           .hint="HOLD 2 SEC", .left="LINK", .right="SET"};
        strcpy(screen.detail, side ? "B TEST OK" : "A TEST OK");
        display_status(&screen);
        unsigned duration = esp_timer_get_time() - start;
        if (duration > max_draw_us) max_draw_us = duration;
        draws++;
        if (n < 119) vTaskDelayUntil(&at, pdMS_TO_TICKS(350));
    }
    vTaskDelete(NULL);
}

static void paced(unsigned frames, bool screen)
{
    gateway_command("stop A");
    expect_state(0, HFP);
    gateway_command("stop B");
    expect_state(1, HFP);
    // Also test the opposite start order with fresh queues and counters.
    gateway_command("start A");
    expect_state(0, AUDIO);
    gateway_command("start B");
    expect_state(1, AUDIO);
    vTaskDelay(3);
    run++;
    sent[0] = sent[1] = 0;
    memset(timing, 0, sizeof(timing));
    esp_timer_handle_t timer;
    esp_timer_create_args_t args = {
        .callback = timer_tick, .name = "hci_frames", .arg = xTaskGetCurrentTaskHandle()};
    ESP_ERROR_CHECK(esp_timer_create(&args, &timer));
    CHECK(heap_caps_check_integrity_all(true));
    printf("PACE begin frames=%u period_us=%u heap=%lu\n", frames, PERIOD_US,
           (unsigned long)esp_get_free_heap_size());
    if (screen) {
        CHECK(xTaskCreatePinnedToCore(redraw, "display", 4096, NULL,
                                      uxTaskPriorityGet(NULL), NULL, xPortGetCoreID()) == pdPASS);
    }
    measuring = true;
    uint32_t max_gap = 0, pending = 0;
    int64_t start = esp_timer_get_time(), previous = start;
    int64_t next_status = start + 5000000;
    ESP_ERROR_CHECK(esp_timer_start_periodic(timer, PERIOD_US));
    for (unsigned k = 0; k < frames; ++k) {
        uint32_t notifications = ulTaskNotifyTake(pdFALSE, pdMS_TO_TICKS(1000));
        CHECK(notifications);
        if (notifications > 1) pending++;
        int64_t t = esp_timer_get_time();
        if (t - previous > max_gap) max_gap = t - previous;
        previous = t;
        CHECK(k - sent[0] < 8 && k - sent[1] < 8);
        audio_in(0, k);
        audio_in(1, k);
        if ((k + 1) % MINUTE == 0) {
            diagnostic("PACE minute=%u gap_us=%lu pending=%lu heap=%lu low=%lu largest=%u\r\n", (k + 1) / MINUTE,
                   (unsigned long)max_gap, (unsigned long)pending, (unsigned long)esp_get_free_heap_size(),
                   (unsigned long)esp_get_minimum_free_heap_size(),
                   (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        }
        if (t >= next_status && k + 1 < frames) {
            gateway_status();
            next_status += 5000000;
        }
    }
    ESP_ERROR_CHECK(esp_timer_stop(timer));
    ESP_ERROR_CHECK(esp_timer_delete(timer));
    int64_t elapsed = previous - start;
    // Clock the final B payload out with one extra A packet.
    audio_in(0, frames);
    vTaskDelay(4);
    CHECK(sent[0] == frames + 1 && sent[1] == frames);
    measuring = false;
    gateway_status();
    vTaskDelay(3);
    for (int i = 0; i < 2; ++i) {
        unsigned total = 0;
        for (int j = 0; j < BINS; j++) total += timing[i].hist[j];
        CHECK(total == frames);
        printf("PACE %c->%c frames=%u bin_us=%d p50_bin=%u p95_bin=%u max_us=%lu\n", 'A' + i, 'B' - i, total,
               BIN_US, percentile_bin(i, (total + 1) / 2), percentile_bin(i, (total * 95 + 99) / 100),
               (unsigned long)timing[i].peak);
    }
    CHECK(heap_caps_check_integrity_all(true));
    if (screen) {
        CHECK(draws == 120);
        printf("DISPLAY PASS simulated_keys=%u redraws=%u max_draw_us=%u\n", draws, draws, max_draw_us);
    }
    printf("PACE PASS frames=%u elapsed_us=%lld gap_us=%lu pending=%lu heap=%lu\n", frames, elapsed,
           (unsigned long)max_gap, (unsigned long)pending, (unsigned long)esp_get_free_heap_size());
}

void app_main(void)
{
    puts("HOST begin controller=disabled nvs=memory");
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0, 512, 2048, 0, NULL, 0));
    uart_vfs_dev_use_driver(UART_NUM_0);
    const esp_bluedroid_hci_driver_operations_t driver = {
        .send = send_packet,
        .check_send_available = available,
        .register_host_callback = bind_driver,
    };
    ESP_ERROR_CHECK(esp_bluedroid_attach_hci_driver(&driver));
    CHECK(gateway_start(NULL));
    vTaskDelay(pdMS_TO_TICKS(200));
    gateway_command("scan");
    vTaskDelay(pdMS_TO_TICKS(200));
    CHECK(inquiries == 1);
    connect(0);
    // A change to Peripheral must prevent the gateway initiating eSCO.
    EVENT(HCI_ROLE_CHANGE_EVT, 0, 1, 0, 0, 0, 0, 2, 1);
    vTaskDelay(2);
    gateway_command("start A");
    vTaskDelay(3);
    CHECK(!setups[0] && gateway_state(0) == HFP);
    EVENT(HCI_ROLE_CHANGE_EVT, 0, 1, 0, 0, 0, 0, 2, 0);
    vTaskDelay(2);
    gateway_command("start A");
    expect_state(0, AUDIO);
    solo = true;
    audio_in(0, 0);
    vTaskDelay(2);
    CHECK(sent[0] == 1);
    tone_test = true;
    sent[0] = 0;
    gateway_command("tone A");
    vTaskDelay(2);
    for (unsigned k = 0; k < 68; k++) {
        audio_in(0, k);
        vTaskDelay(1);
    }
    CHECK(sent[0] == 68 && tone_samples == 3500);
    tone_test = false;
    puts("HOST single PASS role_guard silence tone=4000_samples");
    gateway_command("stop A");
    expect_state(0, HFP);
    gateway_command("connect B 02:00:00:00:00:01");
    vTaskDelay(2);
    CHECK(gateway_state(1) == IDLE);
    connect(1);
    gateway_command("start B");
    expect_state(1, AUDIO);
    reject_next = true;
    gateway_command("start A");
    vTaskDelay(pdMS_TO_TICKS(100));
    CHECK(!reject_next && gateway_state(0) == HFP && gateway_state(1) == AUDIO);
    audio_in(1, 0);
    vTaskDelay(2);
    CHECK(sent[1] == 1);
    gateway_command("start A");
    expect_state(0, AUDIO);
    CHECK(gateway_state(1) == AUDIO);
    puts("HOST control PASS");
    duplex(100);
    gateway_status();
    for (int round = 0; round < 20; ++round) {
        int i = round % 2;
        EVENT(HCI_DISCONNECTION_COMP_EVT, 0, ACL_BASE + i, 0, 0x08);
        expect_state(i, IDLE);
        CHECK(gateway_state(1 - i) == AUDIO);
        solo = true;
        unsigned before = sent[1 - i];
        audio_in(1 - i, 0);
        vTaskDelay(2);
        CHECK(sent[1 - i] == before + 1);
        connect(i);
        gateway_command(i ? "start B" : "start A");
        expect_state(i, AUDIO);
        duplex(8);
    }
    CHECK(slcs[0] == 11 && slcs[1] == 11 && setups[0] == 13 && setups[1] == 11);
    // Run past Bluedroid's 7.197 s AG idle policy timeout.
    paced(1200, false);
    puts("HOST PASS reconnect_A=10 reconnect_B=10 radio=off");
    puts("HOST send h for 60 min or d for display");
    uint8_t key;
    do {
        CHECK(uart_read_bytes(UART_NUM_0, &key, 1, portMAX_DELAY) == 1);
    } while (key != 'h' && key != 'd');
    if (key == 'd') {
        display_init();
        paced(MINUTE, true);
        puts("HOST display PASS radio=off");
    } else {
        paced(60 * MINUTE, false);
        puts("HOST 60min PASS radio=off");
    }
}
