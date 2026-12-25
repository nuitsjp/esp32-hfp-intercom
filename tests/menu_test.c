#include <assert.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <unistd.h>

#include "esp_hf_defs.h"
typedef int esp_err_t;
#define CONFIG_BT_SMP_MAX_BONDS 15
enum { ESP_RST_POWERON=1, ESP_RST_SW=3, ESP_OK=0, ESP_FAIL=-1,
       ESP_BT_INQ_MODE_GENERAL_INQUIRY=1 };
static uint32_t ms;
static int total, removed, window, last_connect, last_audio, hangups, drops, cancels;
static int vgs[256], sends, writes, fail_write, fail_vgs;
static esp_bd_addr_t saved[CONFIG_BT_SMP_MAX_BONDS];
static jmp_buf restart;
static int esp_bt_gap_get_bond_device_num(void) { return total; }
static int esp_bt_gap_get_bond_device_list(int *n, esp_bd_addr_t *list)
{
    assert(*n == total);
    memcpy(list, saved, total * sizeof(esp_bd_addr_t));
    return 0;
}
static int esp_hf_ag_slc_connect(uint8_t *a) { last_connect = a[0]; return 0; }
static int esp_hf_ag_slc_disconnect(uint8_t *a) { assert(a[0]); drops++; return 0; }
static int esp_hf_ag_audio_connect(uint8_t *a) { last_audio = a[0]; return 0; }
static int esp_hf_ag_audio_disconnect(uint8_t *a) { assert(a[0]); hangups++; return 0; }
static int esp_hf_ag_volume_control(uint8_t *a, int type, int v)
{
    assert(type == ESP_HF_VOLUME_CONTROL_TARGET_SPK && v >= 0 && v <= 15 && a[0]);
    if (fail_vgs) return ESP_FAIL;
    vgs[a[0]] = v;
    ++sends;
    return ESP_OK;
}
static int esp_bt_gap_start_discovery(int m, int d, int n) { assert(m && d && !n); return 0; }
static int esp_bt_gap_cancel_discovery(void) { ++cancels; return 0; }
static int esp_bt_gap_remove_bond_device(uint8_t *a) { assert(!removed); removed = a[0]; return 0; }
static void esp_restart(void) { longjmp(restart, 1); }
#define pdMS_TO_TICKS(ms) (ms)
#define vTaskDelay(t) (ms+=(t))
#define esp_random() 7
#define esp_reset_reason() 3
#define esp_get_free_heap_size() 1
#define esp_get_minimum_free_heap_size() 1
#define esp_timer_get_time() ((int64_t)ms*1000)
static char log_line[96];
#define printf(...) snprintf(log_line, sizeof log_line, __VA_ARGS__)
#ifdef CONFIG_INTERCOM_PROBE
static const char *wire;
static int probe_read(int fd, char *p, size_t size)
{
    assert(fd == STDIN_FILENO && size == 1);
    if (!wire || !*wire) return 0;
    *p = *wire++;
    return 1;
}
#define read probe_read
#endif
#include "../main/main.c"
#undef printf

static Settings stored;
esp_err_t settings_load(Settings *s) { *s = stored; return ESP_OK; }
esp_err_t settings_save(const Settings *s)
{
    if (fail_write) return ESP_FAIL;
    stored = *s;
    ++writes;
    return ESP_OK;
}
esp_err_t radio_start(void) { return ESP_OK; }
void pair_window(const uint8_t *a) { window = a ? a[0] : 0; }
bool radio_next(Event *e) { (void)e; return false; }
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(x) assert(++*(x)==1)
#define portEXIT_CRITICAL(x) assert(--*(x)==0)
#include "../main/audio.c"
#include "silence.h"
#include "vectors.h"

static Snapshot view;
void panel_init(void) {}
static uint16_t screen[240][135];
static unsigned lcd_bytes, lcd_draws;
static int pressed, light;
static int gpio_get_level(int pin) { return pressed != pin; }
static int gpio_set_level(int pin, int value) { assert(pin == 4); light = value; return 0; }
typedef int esp_lcd_panel_handle_t;
typedef int esp_lcd_panel_io_handle_t;
#define DMA_ATTR
#define ESP_ERROR_CHECK(expr) assert((expr) == 0)
static int esp_lcd_panel_draw_bitmap(int device, int x0, int y0, int x1, int y1, uint16_t *data)
{
    assert(!device && 0 <= x0 && x0 < x1 && x1 <= 135 && 0 <= y0 && y0 < y1 && y1 <= 240);
    ++lcd_draws;
    lcd_bytes += (x1-x0)*(y1-y0)*sizeof *data;
    for (int y = y0; y < y1; ++y)
        memcpy(&screen[y][x0], data+(y-y0)*(x1-x0), (x1-x0)*sizeof *data);
    return 0;
}
static int esp_lcd_panel_io_tx_param(int device, int cmd, void *data, int size)
{
    assert(!device && cmd == -1 && !data && !size);
    return 0;
}
#include "panel.inc"

static void row(int n, const char *text)
{
    static const char chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 -+/:.?=[]";
    int len = (int)strlen(text);
    assert(len <= COLS);
    int left = (W - len*12)/2;
    uint16_t bg = screen[n*ROW][0];
    for (int y = 0; y < ROW; ++y) {
        for (int x = 0; x < W; ++x) {
            bool ink = false;
            int col = x-left;
            if (col >= 0 && col/12 < len && col%12 < 10 && y >= 5 && y < 19) {
                const char *glyph = strchr(chars, text[col/12]);
                assert(glyph);
                ink = alphabet[glyph-chars][(y-5)/2] & (16 >> ((col%12)/2));
            }
            if ((screen[n*ROW+y][x] != bg) != ink) {
                fprintf(stderr, "Bad LCD row %d expected '%s', x=%d y=%d page=%d\n", n, text,x,y,page);
                assert(0);
            }
        }
    }
}

static void paint(const char *title, const char *label)
{
    render(&view, ms);
    assert(light == !asleep);
    row(0, "INTERCOM"); row(1, title); row(7, label);
    row(9, page == OFF ? "" : "HOLD35 OFF");
    for (int y = 0; y < 240; y++)
        assert(screen[y][0] && screen[y][0] == screen[y][134]);
#ifdef CAPTURE_LCD
    char name[100];
    snprintf(name, sizeof name, "generated/%s-%s.rgb565", title, label);
    FILE *f = fopen(name, "wb");
    assert(f && fwrite(screen, sizeof screen, 1, f)==1 && fclose(f)==0);
#endif
}

static void button_edges(void)
{
    pressed = 35;
    assert(!button(0) && !button(40) && !button(1800));
    pressed = -1;
    assert(!button(2000) && !button(2040));
    pressed = 0;
    assert(!button(2100) && !button(2120));
    pressed = -1;
    assert(!button(2121) && !button(2160));
    pressed = 0;
    assert(!button(2200) && !button(2235));
    pressed = -1;
    assert(!button(2300) && button(2335) == NEXT);
    pressed = 35;
    assert(!button(2400) && !button(2435));
    pressed = -1;
    assert(!button(2510) && button(2545) == OK);
    pressed = 35;
    assert(!button(2600) && !button(2635));
    assert(!button(4234) && button(4235) == POWER && !button(4400));
    pressed = -1;
    assert(!button(4500) && !button(4535));
    puts("PASS keys: startup hold, bounce, NEXT, OK, long hold without release action");
}

static void redraw(void)
{
    Panel p = {.page=TALKING, .action="VOL A", .name={"ALPHA", "BETA"}, .volume={8, 8}};
    display(&p);
    assert(lcd_bytes == sizeof screen);
    lcd_bytes = lcd_draws = 0;
    display(&p);
    assert(!lcd_bytes && !lcd_draws);
    p.action = "VOL B";
    display(&p);
    row(7, "VOL B");
    assert(lcd_draws == 1 && lcd_bytes == 10*14*2);
    p.action = "END CALL";
    display(&p);
    row(7, "END CALL");
    p.action = "VOL A";
    display(&p);
    row(7, "VOL A");
    strcpy(p.name[0], "NEW");
    display(&p);
    row(2, "A NEW");
}


static void event(Kind kind, int id, int value)
{
    Event e = {.kind=kind, .addr={(uint8_t)id}, .value=value, .handle=(uint16_t)(100+id)};
    handle(&e, ++ms);
}
static void key(int button_id) { input(button_id, ++ms); }
static void tick(void)
{
    ++ms;
    audio_snapshot(&view);
    progress(ms, &view);
    assert(!lock);
}
static void add_bond(int id)
{
    assert(total < CONFIG_BT_SMP_MAX_BONDS);
    saved[total++][0] = id;
}
static void acknowledge_removal(int id)
{
    assert(removed == id);
    int i = 0;
    while (i < total && saved[i][0] != id) ++i;
    assert(i < total);
    memcpy(saved[i], saved[--total], 6);
    removed = 0;
    event(REMOVE, id, ESP_BT_STATUS_SUCCESS);
}
static void reboot(int reason)
{
    audio_stop();
    view = (Snapshot){0};
    call = (Control){0};
    page = OFF; known = action = found = pick = 0; count = 0;
    job = NONE; notice = NULL;
    fresh_a = draining = announced = want_call = retry = asleep = confirm = false;
    last_connect = last_audio = window = removed = 0;
    boot_radio(reason);
}
static void factory(int n)
{
    fail_write = fail_vgs = total = 0;
    stored = EMPTY_SETTINGS;
    memset(saved, 0, sizeof saved);
    if (n > 1) {
        add_bond(22); stored.addr[1][0] = 22;
        strcpy(stored.name[1], "AIRPODS PRO");
    }
    if (n) {
        add_bond(11); stored.addr[0][0] = 11;
        strcpy(stored.name[0], "WF-1000XM5");
    }
}
static void boot_with(int n)
{
    factory(n);
    reboot(ESP_RST_SW);
    paint("RADIO OFF", "START"); row(8, "35 START");
    start_radio(false);
    assert(page == CONNECTING && !window);
    event(PROFILE, 0, ESP_HF_INIT_SUCCESS);
    assert(page == MENU && !want_call);
}
static void offer(int id, const char *name, int rssi, bool hfp)
{
    Event e = {.kind=FOUND, .addr={(uint8_t)id}, .value=rssi, .hfp=hfp};
    assert(strlen(name) <= NAME_LEN);
    strcpy(e.name, name);
    handle(&e, ++ms);
}

// Use complete mSBC frames on the real audio path, including its BTU hooks.
static void packet(int id, int side, int session, const uint8_t *expected)
{
    uint8_t in[FRAME] = {1, 8}, out[FRAME], addr[6] = {(uint8_t)id};
    memcpy(in+2, vectors[16*side + session%16], BODY);
    uint16_t h = 100+id;
    ms += 4;
    assert(ic_packet(addr, h, 0, FRAME, FRAME, in, FRAME, 0, out) == FRAME);
    assert(out[0] == 1 && !out[59] && valid_body(out+2));
    if (expected) assert(!memcmp(out+2, expected, BODY));
    ic_sent(h, 1);
    ic_completed(h, 1);
}

static void start_link(int session, unsigned delay)
{
    assert(call.link[0] == OPENING && last_audio == 11);
    event(AUDIO_EVENT, 11, 3);
    ms += delay - 4;
    packet(11, 0, session, silence);
    tick();
}
static void begin_talk(int session)
{
    assert(call.link[1] == OPENING && last_audio == 22);
    event(AUDIO_EVENT, 22, 3); tick();
    paint("CONNECTING", "CANCEL");
    for (int j = 0; j < 8; ++j) {
        int i = j%2;
        packet(i ? 22 : 11, i, session, j < 4 ? silence : vectors[16*(1-i) + session%16]);
    }
    tick();
    paint("TALKING", "VOL A");
    assert(view.live && view.c[0].relay == 2 && view.c[1].relay == 2);
    for (unsigned j = 0; j < sizeof tone_start/BODY; ++j) {
        packet(11, 0, session, tone_start[j]);
        packet(22, 1, session, tone_start[j]);
    }
    packet(11, 0, session, vectors[16+session%16]);
    packet(22, 1, session, vectors[session%16]);
    tick();
    assert(!view.playing && view.live);
}
static void call_from_menu(void)
{
    assert(page == MENU && action == MAKE_CALL);
    key(OK); tick();
    assert(last_connect == 11);
    event(CONTROL, 11, 3); tick();
    assert(last_connect == 22);
    event(CONTROL, 22, 3); tick();
    start_link(0, 4);
    begin_talk(0);
}

static void automatic_call(void)
{
    factory(2);
    for (int reason = 0; reason <= 12; ++reason) {
        reboot(reason);
#ifdef CONFIG_INTERCOM_LAB
        assert(page == OFF && !want_call);
#else
        assert(want_call == (reason == ESP_RST_POWERON));
        assert(page == (want_call ? CONNECTING : OFF));
#endif
        assert(!window);
    }
    reboot(ESP_RST_SW);
    ms += 60000; tick();
    assert(!want_call && page == OFF);
    key(POWER); assert(page == OFF);
    key(OK);
    assert(want_call && job == STARTING);
    key(OK);
    event(PROFILE, 0, ESP_HF_INIT_SUCCESS);
    ms += 60000; tick();
    assert(page == MENU && !want_call && call.phase == IDLE);
    reboot(ESP_RST_POWERON);
    if (page == OFF) key(OK);
    event(PROFILE, 0, ESP_HF_INIT_SUCCESS); tick();
    assert(known == 3 && call.link[0] == DIALING && last_connect == 11);
    paint("CONNECTING", "CANCEL"); row(3, "DIALING");
    event(CONTROL, 11, 3); tick();
    assert(last_connect == 22);
    for (int i=0; i<3; ++i) {
        event(CONTROL, 22, 0); tick();
        paint("RETRY SOON", "CANCEL");
        assert(call.phase == IDLE && retry && call.link[0] == SLC);
        ms = retry_at + RETRY_MS - 2; tick();
        assert(call.phase == IDLE);
        tick();
        assert(call.link[1] == DIALING && !window);
    }
    event(CONTROL, 22, 3); tick();
    assert(call.link[0] == OPENING);
    key(OK); tick();
    event(AUDIO_EVENT, 11, 0); tick();
    ms += 60000; tick();
    assert(call.phase == IDLE && !want_call && !view.live);
    boot_with(2);
    key(OK); tick(); event(CONTROL, 11, 0); tick();
    assert(retry);
    key(OK); ms += 60000; tick();
    assert(!retry && !want_call && call.phase == IDLE);
    factory(1); reboot(ESP_RST_SW); key(OK);
    event(PROFILE, 0, ESP_HF_INIT_SUCCESS); tick();
    paint("SETUP", "PAIR A"); row(6, "PAIR BOTH");
    assert(!want_call && !window && !last_connect);
    puts("PASS boot: power-on only, incomplete slots, late peer, cancel startup, setup and retry");
}

static void volume_and_stop(void)
{
    boot_with(2);
    assert(known == 3 && settings.addr[0][0] == 11 && settings.addr[1][0] == 22);
    paint("READY", "CALL");
    row(2, "A WF-1000XM"); row(4, "B AIRPODS P");
    ms = activity + SLEEP_MS - 2; tick(); assert(!asleep);
    tick(); paint("READY", "CALL"); assert(!light);
    key(POWER); paint("READY", "CALL"); assert(light);
    call_from_menu();
    row(3, "MSBC  V08"); row(5, "MSBC  V08"); row(8, "0 NEXT 35OK");
    assert(vgs[11] == 8 && vgs[22] == 8);
    key(OK);
    paint("VOL A", "0 -    35 +");
    row(2, "WF-1000XM5"); row(3, "LEVEL 08/15"); row(4, "[=====----]");
    row(5, "AUTO OK 3S"); row(8, "TALKING...");
    key(NEXT);
    assert(vgs[11] == 7 && stored.volume[0] == 7 && stored.volume[1] == 8);
    for (unsigned j = 0; j < sizeof tone_level[7]/BODY; ++j) {
        packet(11, 0, 0, tone_level[7][j]);
        packet(22, 1, 0, vectors[0]);
    }
    int sent = sends, written = writes;
    event(SPEAKER, 11, 7); event(SPEAKER, 33, 10); event(SPEAKER, 22, -1); event(SPEAKER, 22, 16);
    assert(sent == sends && written == writes);
    event(SPEAKER, 11, 0); event(SPEAKER, 22, 14);
    assert(sent == sends && writes == written+2 && stored.volume[1] == 14);
    key(NEXT); paint("VOL A", "0 -    35 +");
    row(3, "LEVEL 00/15"); row(4, "[---------]");
    assert(sent == sends && writes == written+2);
    // Feed the live links throughout the countdown. Reset only on a local key.
    for (int j = 0; j < 300; ++j) {
        packet(11, 0, 0, NULL); packet(22, 1, 0, NULL);
    }
    tick(); paint("VOL A", "0 -    35 +"); row(5, "AUTO OK 1S");
    fail_vgs = 1; key(OK); fail_vgs = 0;
    assert(stored.volume[0] == 0 && settings.volume[0] == 0);
    key(OK);
    assert(vgs[11] == 1 && stored.volume[0] == 1);
    for (int j = 0; j < 374; ++j) {
        packet(11, 0, 0, NULL); packet(22, 1, 0, NULL);
    }
    ms = activity + 2998; tick();
    assert(page == VOLUME);
    tick(); paint("TALKING", "VOL A"); row(3, "MSBC  V01"); row(5, "MSBC  V14");
    key(NEXT); key(OK); key(OK);
    paint("VOL B", "0 -    35 +"); row(2, "AIRPODS PRO"); row(4, "[=========]");
    assert(vgs[22] == 15 && stored.volume[0] == 1);
    key(OK);
    assert(vgs[22] == 15 && sends == sent+2);
    for (int j = 0; j < 375; ++j) {
        packet(11, 0, 0, NULL); packet(22, 1, 0, NULL);
    }
    tick(); paint("TALKING", "VOL A");
    for (int j = 0; j < 1875; ++j) {
        packet(11, 0, 0, NULL); packet(22, 1, 0, NULL);
    }
    tick(); paint("TALKING", "VOL A"); assert(!light && view.live);
    key(NEXT); paint("TALKING", "VOL A"); assert(light);
    key(NEXT); paint("TALKING", "VOL B");
    key(NEXT); paint("TALKING", "END CALL");
    int before = drops;
    key(OK); tick(); paint("READY", "CALL");
    assert(!want_call && !view.live && !view.queued[0] && !view.queued[1]);
    key(OK); tick();
    assert(want_call && page == CONNECTING && call.phase == ENDING);
    for (unsigned j = 0; j < sizeof tone_end/BODY; ++j) {
        packet(11, 0, 0, tone_end[j]); packet(22, 1, 0, tone_end[j]);
    }
    tick(); tick();
    assert(call.link[0] == CLOSING && call.link[1] == CLOSING);
    event(AUDIO_EVENT, 11, 0); tick();
    assert(call.phase == ENDING && drops == before);
    event(AUDIO_EVENT, 22, 0); tick();
    assert(call.link[0] == SLC && call.link[1] == SLC);
    tick(); assert(call.link[0] == OPENING && !retry);
    start_link(1, 4); begin_talk(1);
    assert(vgs[11] == 1 && vgs[22] == 15 && drops == before);
    if (!setjmp(restart)) { key(POWER); assert(0); }
    assert(!window && drops == before+2);
    reboot(ESP_RST_SW);
    assert(page == OFF && settings.volume[0] == 1 && settings.volume[1] == 15);
    puts("PASS VGS: independent TX/RX, bounds, tone, 3 s, 15 s wake, END/CALL, retained SLC and volume");
}

static void recovery(void)
{
    boot_with(2);
    key(OK); tick();
    event(CONTROL, 11, 3); tick(); event(CONTROL, 22, 3); tick();
    start_link(0, 4);
    event(SYNC_FULL, 22, 0); tick();
    event(AUDIO_EVENT, 22, 0); event(AUDIO_EVENT, 11, 0); tick();
    assert(call.link[0] == CLOSING && call.link[1] == SLC);
    event(CONTROL, 11, 0); tick(); paint("RETRY SOON", "CANCEL"); row(5, "SYNC FULL");
    for (int n = 0; n <= 20; ++n) {
        int missing = n ? (n-1)%2 : 0;
        assert(call.link[missing] == DOWN && call.link[1-missing] == SLC);
        assert(want_call && retry && call.phase == IDLE);
        ms = retry_at + RETRY_MS-2; tick(); assert(call.phase == IDLE);
        tick(); assert(last_connect == settings.addr[missing][0]);
        event(CONTROL, last_connect, 3); tick();
        start_link(n, n == 1 ? 1430 : n == 3 ? 1000 : n == 5 ? 999 : 4);
        if (n == 1 || n == 3) {
            assert(!fresh_a && !view.live && !view.queued[0] && !view.queued[1]);
            assert(call.link[0] == CLOSING && call.link[1] == SLC);
            assert(!strcmp(call.reason, "REOPEN") && last_audio == 11);
            event(AUDIO_EVENT, 11, 0); tick();
            assert(call.link[0] == SLC && call.link[1] == SLC);
            ms += RETRY_MS; tick();
            start_link(n, 1430); // No second reopen on this same control.
        }
        begin_talk(n);
        if (n == 20) break;
        int lost = n%2, id = settings.addr[lost][0], other = settings.addr[1-lost][0];
        if (n%3 == 1) { key(NEXT); key(OK); assert(page == VOLUME); }
        if (n%4 < 2) {
            ms += STALL_MS; tick(); paint("LINK LOST", "CANCEL");
            packet(other, 1-lost, n, silence);
        }
        ic_lost(settings.addr[lost]);
        if (n%4 == 3) event(AUDIO_EVENT, id, 0);
        event(CONTROL, id, 0); tick();
        assert(!view.live && !view.queued[0] && !view.queued[1] && !window);
        assert(call.phase == ENDING && !asleep);
        for (unsigned j = 0; j < sizeof tone_lost/BODY; ++j)
            packet(other, 1-lost, n, tone_lost[j]);
        tick();
        assert(call.link[1-lost] == CLOSING);
        event(AUDIO_EVENT, id, 0); event(AUDIO_EVENT, other, 0); tick();
        assert(view.handle[0] == NO_HANDLE && view.handle[1] == NO_HANDLE);
        assert(!ic_packet(settings.addr[lost], 100+id, 0, FRAME, FRAME, NULL, 0, 1, NULL));
    }
    puts("PASS recovery: SYNC FULL, slow A at 999/1000/1430 ms, 10+10 losses and fresh opposite bodies");

    unsigned valid = view.c[0].valid;
    ms += STALL_MS; tick();
    for (int i = 0; i < 600 && call.phase == PREPARING; ++i) {
        uint8_t invalid[FRAME] = {0}, out[FRAME];
        ms += 4;
        assert(ic_packet(settings.addr[0], 111, 0, FRAME, FRAME, invalid, FRAME, 0, out) == FRAME);
        assert(!memcmp(out+2, silence, BODY));
        ic_sent(111, 1); ic_completed(111, 1);
        packet(22, 1, 20, silence); tick();
    }
    assert(view.c[0].valid == valid && view.c[0].bad > 500);
    assert(call.phase == ENDING && call.culprit == 0 && !strcmp(call.reason,"NO DATA"));
    ms += 400; tick(); tick();
    event(AUDIO_EVENT, 11, 0); event(AUDIO_EVENT, 22, 0);
    ms = UINT32_MAX - 1000;
    tick(); paint("RETRY SOON", "CANCEL");
    assert(call.link[0] == SLC && call.link[1] == SLC);
    ms += RETRY_MS-2; tick(); assert(call.phase == IDLE && retry);
    tick(); start_link(21, 4); begin_talk(21);
    key(NEXT); key(NEXT); key(OK);
    ms += 400; tick(); tick();
    event(AUDIO_EVENT, 11, 0); event(AUDIO_EVENT, 22, 0); tick();
    ms += 60000; tick();
    assert(!want_call && call.phase == IDLE && !view.live && !removed && !window);
    puts("PASS blocked invalid stream, tone timeout, automatic audio restart, timer wrap, intentional stop");
}

static void select_slot(unsigned target)
{
    assert(page == MENU && job == NONE && call.phase == IDLE);
    for (int i = 0; action != PAIR_A+target && i < 4; ++i) key(NEXT);
    assert(action == PAIR_A+target);
    key(OK);
    if (job == FREE_SLOT) event(CONTROL, settings.addr[target][0], 0);
    assert(page == SCANNING && slot == target && job == INQUIRY);
    paint(target ? "PAIR B" : "PAIR A", "CANCEL");
    row(2, "SCANNING..."); row(3, "SET PAIR"); row(4, "MODE ON HF");
}
static void choose(int id)
{
    offer(id, "NEW HF", -51, false); event(SCAN_END, 0, 0);
    assert(found == 1 && pick == 0 && !window);
    key(OK);
    assert(page == PAIRING && window == id && last_connect == id && job == AUTHENTICATING);
}
static void authenticate(int id)
{
    add_bond(id);
    event(AUTH, id, 0);
    assert(!window);
    event(CONTROL, id, 3);
    assert(job == CHECK_MSBC && last_audio == id && vgs[id] == 8);
    paint(slot ? "PAIRING B" : "PAIRING A", "CANCEL");
    row(3, "CHECK MSBC");
}
static void complete_pair(int id)
{
    event(AUDIO_EVENT, id, 3); tick();
    assert(job == CHECK_DATA && !view.live && stored.addr[slot][0] != id);
    packet(id, slot, 1, silence); tick();
    assert(page == MENU && !window && stored.addr[slot][0] == id && call.phase == ENDING);
    assert(!view.live && settings.volume[slot] == 8);
    for (unsigned j = 0; j < sizeof tone_paired/BODY; ++j)
        packet(id, slot, 2, tone_paired[j]);
    tick(); assert(call.link[slot] == CLOSING);
    event(AUDIO_EVENT, id, 0); tick(); tick();
    assert(!view.live && call.link[slot] == SLC && call.phase == IDLE);
}

static void pairing_limits(void)
{
    static const char *const message[] = {"AUTH TIME", "NO MSBC", "NO DATA"};
    static const unsigned timeout[] = {30000, 15000, 5000};
    boot_with(2);
    ms = UINT32_MAX - 1000;
    for (int stage = 0; stage < 3; ++stage) {
        select_slot(1); choose(44);
        if (stage) authenticate(44);
        if (stage == 2) {
            event(AUDIO_EVENT, 44, 3);
            uint8_t in[FRAME] = {1,8}, out[FRAME];
            memcpy(in+2, vectors[16], BODY);
            assert(ic_packet(candidates[0].addr, 144, 0, FRAME, FRAME, in, FRAME, 0, out) == FRAME);
            ic_sent(144, 1); // Missing controller completion cannot confirm a new registration.
            assert(!memcmp(out+2, silence, BODY));
        }
        ms = job_since + timeout[stage] - 2; tick();
        assert(page == PAIRING && !view.live && !view.ready[1]);
        tick();
        assert(page == MENU && !strcmp(notice, message[stage]) && job == ABORT_PAIR);
        assert(!window && known == 3 && stored.addr[1][0] == 22 && !want_call);
        event(CONTROL, 44, 0);
        if (stage) acknowledge_removal(44);
        assert(job == NONE && total == 2 && !present(stored.pending));
    }
    select_slot(0);
    for (int i = 0; i <= MAX_FOUND; ++i) offer(40+i, "", -80, false);
    offer(40, "HEADSET", -30, true);
    event(SCAN_END, 0, 0);
    assert(found == MAX_FOUND && !strcmp(candidates[0].name, "HEADSET"));
    for (unsigned i = 0; i < MAX_FOUND; ++i) key(NEXT);
    assert(pick == found);
    key(NEXT); key(OK);
    assert(page == MENU && !window);
    while (total < CONFIG_BT_SMP_MAX_BONDS) add_bond(100+total);
    select_slot(0); offer(55, "EXTRA", -45, true); event(SCAN_END, 0, 0); key(OK);
    assert(page == MENU && !strcmp(notice, "BONDS FULL") && !window && !removed);
    assert(known == 3 && total == CONFIG_BT_SMP_MAX_BONDS && !present(stored.pending));
    puts("PASS pairing limits: authentication, mSBC and data deadlines, full scan and key storage");
}

static void partial_registration(void)
{
    // Old keys alone have no slot assignment. Never guess from order or name.
    factory(0); add_bond(11); add_bond(22);
    reboot(ESP_RST_SW); key(OK); event(PROFILE, 0, 0); tick();
    assert(page == MENU && !known && !want_call && total == 2 && !removed);
    select_slot(1); choose(22);
    assert(!present(stored.pending));
    event(CONTROL, 22, 3); assert(job == CHECK_MSBC && !window);
    complete_pair(22);
    assert(known == 2 && !removed && total == 2 && !present(stored.pending));

    // Only A still has a key. Power fails while B pairs with its old address.
    factory(2); saved[0][0] = 11; total = 1;
    reboot(ESP_RST_SW); key(OK); event(PROFILE, 0, 0); tick();
    assert(known == 1 && !want_call && page == MENU);
    select_slot(1); choose(22);
    assert(stored.pending[0] == 22 && !present(stored.addr[1]) && stored.addr[0][0] == 11);
    add_bond(22);
    reboot(ESP_RST_SW); key(OK); event(PROFILE, 0, 0);
    assert(job == REMOVING && removed == 22);
    acknowledge_removal(22);
    assert(total == 1 && known == 1 && !want_call && !present(stored.pending));
    select_slot(1); choose(22); authenticate(22); complete_pair(22);
    assert(known == 3 && !removed);
    puts("PASS interrupted pairing: unassigned keys, missing key, same-address retry and cleanup");
}

static void pairing_and_reset(void)
{
    boot_with(0); paint("SETUP", "PAIR A");
    row(2, "A EMPTY"); row(3, "NOT PAIRED");
    key(NEXT); paint("SETUP", "PAIR B"); row(6, "PAIR BOTH"); key(NEXT); assert(action == PAIR_A);
    select_slot(0); key(OK); assert(page == MENU && job == CANCEL_SCAN && cancels);
    offer(11, "LATE", -90, false); event(SCAN_END, 0, 0);
    assert(!window && !found && job == NONE);
    select_slot(0); event(SCAN_END, 0, 0); paint("PICK A", "RESCAN");
    key(OK); assert(job == INQUIRY);
    offer(12, "SAME", -78, false); offer(13, "SAME", -85, false);
    event(SCAN_END, 0, 0); assert(found == 2);
    key(NEXT); key(NEXT); paint("PICK A", "RESCAN");
    key(NEXT); paint("PICK A", "CANCEL"); key(OK);
    assert(page == MENU && !window);
    select_slot(0);
    offer(33, "OLD BT EAR", -66, false);
    offer(11, "", -41, true); offer(11, "WF-1000XM5", 127, false);
    event(SCAN_END, 0, 0); paint("PICK A", "PAIR THIS");
    row(2, "FOUND 1/2"); row(3, "OLD BT EAR"); row(5, "HFP?");
    key(NEXT); paint("PICK A", "PAIR THIS"); row(2, "FOUND 2/2");
    row(3, "WF-1000XM5"); row(4, "RSSI -41"); row(5, "HFP READY");
    key(OK); paint("PAIRING A", "CANCEL"); row(3, "AUTH...");
    assert(window == 11 && last_connect == 11);
    event(AUTH, 55, 0);
    event(CONTROL, 11, 3); assert(job == AUTHENTICATING);
    add_bond(11); event(AUTH, 11, 0);
    assert(job == CHECK_MSBC && !window);
    complete_pair(11);
    paint("SETUP", "PAIR A"); row(6, "PAIRED OK");
    assert(!removed && known == 1);
    select_slot(1); offer(11, "OTHER SLOT", -30, true); assert(!found);
    choose(22); authenticate(22); complete_pair(22);
    paint("READY", "CALL"); row(6, "PAIRED OK");
    assert(total == 2 && known == 3 && !want_call);
    event(SPEAKER, 11, 12); event(SPEAKER, 22, 5);
    assert(stored.volume[0] == 12 && stored.volume[1] == 5);

    for (int failure=0; failure<5; ++failure) {
        select_slot(0); choose(33);
        if (failure == 0) {
            key(OK);
            event(CONTROL, 33, 3); // Late successful connection after cancel.
        } else if (failure == 1) {
            event(AUTH, 33, 1);
        } else {
            authenticate(33);
            if (failure == 2) key(OK);
            else {
                event(AUDIO_EVENT, 33, failure == 3 ? ESP_HF_AUDIO_STATE_CONNECTED :
                                                       ESP_HF_AUDIO_STATE_DISCONNECTED);
                paint("READY", "CALL"); row(6, "NO MSBC");
            }
        }
        assert(page == MENU && !window && job == ABORT_PAIR);
        event(CONTROL, 33, 0);
        if (failure >= 2) acknowledge_removal(33);
        assert(job == NONE && !removed && count == 2 && !present(stored.pending));
        assert(stored.addr[0][0] == 11 && stored.volume[0] == 12 && call.link[1] == SLC);
    }
    select_slot(0); choose(33); authenticate(33); complete_pair(33);
    assert(removed == 11 && stored.pending[0] == 11 && stored.addr[0][0] == 33);
    assert(stored.volume[1] == 5 && stored.addr[1][0] == 22);
    // Power interruption between replacing the slot and removing the old key.
    reboot(ESP_RST_SW); start_radio(false); event(PROFILE, 0, 0);
    assert(job == REMOVING && known == 3);
    acknowledge_removal(11);
    assert(job == NONE && count == 2 && !present(stored.pending));
    assert(!strcmp(stored.name[0], "NEW HF"));
    select_slot(1); choose(44); authenticate(44);
    reboot(ESP_RST_SW); start_radio(false); event(PROFILE, 0, 0);
    acknowledge_removal(44);
    assert(total == 2 && settings.addr[1][0] == 22 && settings.volume[1] == 5);
    puts("PASS pairing: scan, duplicate names, rescan, cancel, SSP, CVSD refusal, replace and power loss");

    key(OK); tick(); event(CONTROL, 33, 3); tick(); event(CONTROL, 22, 3); tick();
    key(OK); tick(); event(AUDIO_EVENT, 33, 0); tick();
    for (int attempt = 0; attempt < 2; ++attempt) {
        key(NEXT); key(NEXT); key(NEXT); paint("READY", "RESET ALL"); key(OK);
        paint("RESET ALL", "NO CANCEL"); row(2, "FORGET BOTH"); row(3, "A AND B ?");
        assert(!confirm);
        if (attempt) { key(NEXT); paint("RESET ALL", "YES ERASE"); }
        key(OK);
        if (!attempt) assert(total == 2 && !removed && page == MENU && !stored.resetting);
    }
    assert(job == RESET_LINKS && !removed);
    event(CONTROL, 22, 0); tick(); assert(!removed);
    event(CONTROL, 33, 0); tick();
    assert(removed == 33 && stored.resetting && !known);
    acknowledge_removal(33);
    reboot(ESP_RST_SW); key(OK); event(PROFILE, 0, 0);
    acknowledge_removal(22);
    paint("SETUP", "PAIR A"); row(6, "CLEARED");
    assert(!known && !total && !want_call && !stored.resetting);
    assert(!present(stored.addr[0]) && !present(stored.addr[1]));
    assert(stored.volume[0] == 8 && stored.volume[1] == 8);
    puts("PASS RESET ALL: default NO, close before removal, restart-safe clear of keys, names and volume");
}

static void failures(void)
{
    boot_with(2);
    int before = drops;
    event(CONTROL, 33, 3); event(AUDIO_EVENT, 33, 3);
    assert(drops == before+1 && hangups && !window);
    key(OK); tick(); key(OK); tick();
    assert(call.phase == ENDING);
    event(CONTROL, 11, 3);
    assert(drops == before+3);
    ms += 30001; tick(); paint("ERROR", "HOLD 35"); row(6, "STOP TIME");
    event(CONTROL, 11, 0); key(NEXT); key(OK); tick();
    assert(page == ERROR_PAGE && !window && !want_call);
    if (!setjmp(restart)) { key(POWER); assert(0); }
    boot_with(1); select_slot(1); fail_write = 1;
    offer(33, "HF", -40, false); event(SCAN_END, 0, 0); key(OK);
    paint("ERROR", "HOLD 35"); row(6, "NVS ERROR");
    assert(!window && total == 1 && stored.addr[0][0] == 11);
    boot_with(0); select_slot(1); choose(44);
    event(STOP, 0, 0);
    assert(page == ERROR_PAGE && !window && !view.live);
    boot_with(2); call_from_menu(); key(OK);
    event(BOND_ERROR, 0, 0); tick(); paint("ERROR", "HOLD 35"); row(6, "NVS ERROR");
    assert(!view.live && !want_call && !window);
    puts("PASS fail closed: unknown links, late SLC, STOP TIME, NVS, queue overflow and reboot");
}

#ifdef CONFIG_INTERCOM_PROBE
static void wired(void)
{
    factory(2); reboot(ESP_RST_SW);
    wire = "IC?\nICO\n"; probe(ms);
    assert(job == STARTING && !want_call);
    event(PROFILE, 0, 0); tick();
    wire = "ICC\nICR\nICPAIR\nIC?\n"; probe(ms);
    assert(!strcmp(log_line, "PROBE 3 3 0 0 2\n") && job == NONE && !window && !want_call);
    wire = "ICS\n"; probe(ms);
    assert(call.mode == TEST_PATH && call.phase == PREPARING && !want_call);
    wire = "IC?\n"; probe(ms);
    assert(!strcmp(log_line, "PROBE 3 3 1 3 2\n"));
    wire = "ICE\n"; probe(ms); tick();
    assert(call.phase == IDLE);
    call_from_menu();
    key(OK); assert(page == VOLUME);
    wire = "ICE\n"; probe(ms);
    assert(!want_call && call.phase == ENDING && page == MENU);
    puts("PASS probe: wired status, test-only input, no pairing or CALL, stop works in VOLUME");
}
#endif

int main(void)
{
    button_edges();
    redraw();
    automatic_call();
    volume_and_stop();
    recovery();
    pairing_limits();
    partial_registration();
    pairing_and_reset();
    failures();
#ifdef CONFIG_INTERCOM_PROBE
    wired();
#endif
    assert(!lock);
    return 0;
}
