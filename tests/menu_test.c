#include <assert.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>

typedef uint8_t esp_bd_addr_t[6];
typedef int esp_err_t;
enum { ESP_RST_POWERON=1, ESP_RST_SW=3, ESP_OK=0, ESP_FAIL=-1, ESP_BT_STATUS_SUCCESS=0, ESP_HF_INIT_SUCCESS=0,
       ESP_HF_CONNECTION_STATE_SLC_CONNECTED=3, ESP_HF_AUDIO_STATE_DISCONNECTED=0,
       ESP_HF_AUDIO_STATE_CONNECTED_MSBC=3 };
static uint32_t ms;
static int total, removed, window, last_connect, last_audio, hangups, drops;
static esp_bd_addr_t saved[2];
static jmp_buf restart;
static int esp_bt_gap_get_bond_device_num(void) { return total; }
static int esp_bt_gap_get_bond_device_list(int *n, esp_bd_addr_t *list)
{
    assert(*n == total);
    memcpy(list, saved, total * sizeof(esp_bd_addr_t));
    return 0;
}
static int esp_bt_gap_read_remote_name(uint8_t *a) { assert(a[0]); return 0; }
static int esp_hf_ag_slc_connect(uint8_t *a) { last_connect = a[0]; return 0; }
static int esp_hf_ag_slc_disconnect(uint8_t *a) { assert(a[0]); drops++; return 0; }
static int esp_hf_ag_audio_connect(uint8_t *a) { last_audio = a[0]; return 0; }
static int esp_hf_ag_audio_disconnect(uint8_t *a) { assert(a[0]); hangups++; return 0; }
#ifdef CONFIG_INTERCOM_LAB
enum { ESP_BT_INQ_MODE_GENERAL_INQUIRY=1 };
static int esp_bt_gap_start_discovery(int m, int d, int n) { assert(m && d && !n); return 0; }
static int esp_bt_gap_remove_bond_device(uint8_t *a) { removed = a[0]; return 0; }
#endif
static void esp_restart(void) { longjmp(restart, 1); }
#define pdMS_TO_TICKS(ms) (ms)
#define vTaskDelay(t) (ms+=(t))
#define esp_random() 7
#define esp_reset_reason() 3
#define esp_get_free_heap_size() 1
#define esp_get_minimum_free_heap_size() 1
#define esp_timer_get_time() (ms*1000)
#define printf(...) ((void)0)
#include "../main/main.c"
#undef printf

static const char *header, *label, *a_text, *b_text;
static Snapshot view;
static bool green;
void panel_init(void) {}
static uint16_t screen[240][135];
static int pressed;
static int gpio_get_level(int pin) { return pressed != pin; }
static int gpio_set_level(int pin, int value) { assert(pin == 4 && value == 1); return 0; }
typedef int esp_lcd_panel_handle_t;
typedef int esp_lcd_panel_io_handle_t;
#define DMA_ATTR
#define ESP_ERROR_CHECK(expr) assert((expr) == 0)
static int esp_lcd_panel_draw_bitmap(int device, int x0, int y0, int x1, int y1, uint16_t *data)
{
    assert(!device && x0 == 0 && x1 == 135 && y0 >= 0 && y1 <= 240 && y1-y0 == 24);
    memcpy(&screen[y0][0], data, 24*135*sizeof(uint16_t));
    return 0;
}
static int esp_lcd_panel_io_tx_param(int device, int cmd, void *data, int size)
{
    assert(!device && cmd == -1 && !data && !size);
    return 0;
}
#define display lcd_display
#include "panel.inc"
#undef display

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

void display(const char *title, const char *a, const char *b, const char *action_text,
             const char *keys, bool active)
{
    assert(title && strlen(title) <= 11 && strlen(a) <= 11 && strlen(b) <= 11);
    assert(strlen(action_text) <= 11 && strlen(keys) <= 11);
    lcd_display(title, a, b, action_text, keys, active);
    for (int y = 0; y < 240; y++)
        assert(screen[y][0] && screen[y][0] == screen[y][134]);
#ifdef CAPTURE_LCD
    char name[100];
    snprintf(name, sizeof name, "generated/%s-%s.rgb565", title, action_text);
    FILE *f = fopen(name, "wb");
    assert(f && fwrite(screen, sizeof screen, 1, f)==1 && fclose(f)==0);
#endif
    header = title; label = action_text; a_text = a; b_text = b; green = active;
}
esp_err_t radio_start(void) { return 0; }
void pair_window(const uint8_t *a) { window = a ? a[0] : 0; }
bool radio_next(Event *e) { (void)e; return false; }
#ifdef TEST_SESSION
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(x) assert(++*(x)==1)
#define portEXIT_CRITICAL(x) assert(--*(x)==0)
#include "../main/audio.c"
#include "silence.h"
#include "vectors.h"
#else
static int stops, opened;
uint32_t clock_ms(void) { return ms; }
void audio_begin(Mode m, const uint8_t ids[2][6])
{
    assert(m == CALL && ids[0][0] == 11 && ids[1][0] == 22);
    view = (Snapshot){0};
}
void audio_stop(void) { view = (Snapshot){0}; stops++; }
void audio_snapshot(Snapshot *s) { *s = view; }
bool audio_open(int i, uint16_t handle, uint32_t now)
{
    assert(handle == 100+i && now == ms);
    opened++;
    return true;
}
#endif
static void event(Kind kind, int id, int value)
{
    Event e = {.kind=kind, .addr={(uint8_t)id}, .value=value, .handle=(uint16_t)(id==11 ? 100 : 101)};
    handle(&e, ++ms);
}
static void paint(const char *title, const char *action_text)
{
    render(&view);
    assert(!strcmp(title, header) && !strcmp(action_text, label));
    assert(green == (call.phase == ACTIVE && call.mode == CALL));
}
static void reset_board(int n)
{
    fresh_a = false;
    call = (Control){0}; known = action = 0; page = OFF; count = 0; total = n;
    want_call = retry = false;
    notice = NULL;
    memset(peers, 0, sizeof peers);
    memset(saved, 0, sizeof saved);
    saved[0][0]=22; saved[1][0]=11;
    paint("RADIO OFF", "START");
}
static void boot_with(int n)
{
    reset_board(n);
    start_radio(false);  // Wired O keeps the radio in manual measurement mode.
    assert(page == INIT && !window);
    event(PROFILE, 0, ESP_HF_INIT_SUCCESS);
}
static void tick(void)
{
    ms++;
    audio_snapshot(&view);
    progress(ms, &view);
}

#ifdef TEST_SESSION
// Exercise the device's CALL path with normal payloads, no probe substitution.
static void packet(int i, unsigned session, bool forward)
{
    uint8_t in[FRAME] = {1, 8}, out[FRAME];
    memcpy(in+2, vectors[16*i + session%16], BODY);
    uint16_t h = 100+i;
    ms += 4;
    assert(ic_packet(peers[i], h, 0, FRAME, FRAME, in, FRAME, 0, out) == FRAME);
    const uint8_t *want = forward ? vectors[16*(1-i) + session%16] : silence;
    assert(!memcmp(out+2, want, BODY));
    ic_sent(h, 1);
    ic_completed(h, 1);
}

static void call_flow(void)
{
    boot_with(2);
    event(NAME, 22, -1);
    event(NAME, 11, -1);
    for (int i=0; i<3; ++i) {
        paint("CHECK HF", "CHECK");
        input(OK, ++ms);
        assert(last_connect == 22);
        event(CONTROL, 22, 0);
        assert(last_connect == 11);
        event(CONTROL, 11, 0);
        assert(!known && count == 2 && !window && !removed);
    }
    input(OK, ++ms);
    event(CONTROL, 22, 3); event(NAME, 22, 1);
    event(CONTROL, 11, 3); event(NAME, 11, 0);
    paint("CAN START", "CALL");
    input(OK, ++ms); tick();
    event(AUDIO_EVENT, 11, 3); tick();
    assert(call.link[1] == SLC);
    packet(0, 15, false); tick();
    assert(call.link[1] == OPENING);
    event(SYNC_FULL, 22, 0); tick();
    event(AUDIO_EVENT, 22, 0); event(AUDIO_EVENT, 11, 0); tick();
    assert(drops == 1 && hangups == 1 && !view.live);
    event(CONTROL, 11, 0); tick();
    paint("RETRY SOON", "CANCEL");
    assert(!strcmp(b_text, "SYNC FULL"));
    for (int n=0; n<=20; n++) {
        int missing = n ? (n-1)%2 : 0;
        assert(call.link[missing] == DOWN && call.link[1-missing] == SLC);
        assert(want_call && retry);
        ms = since + RETRY_MS - 2; tick();
        assert(call.phase == IDLE);
        tick();
        assert(last_connect == peers[missing][0]);
        event(CONTROL, last_connect, 3); tick();
        assert(call.link[0] == OPENING);
        event(AUDIO_EVENT, 11, 3); tick();
        assert(call.link[1] == SLC);
        // A control has just returned. Exercise the observed 1430 ms delay,
        // the inclusive threshold, and a just-under-threshold first input.
        if (n == 1) ms += 1430 - 5;
        if (n == 3) ms += SLOW_A_MS - 5;
        if (n == 5) ms += SLOW_A_MS - 6;
        packet(0, n, false); tick();
        if (n == 1 || n == 3) {
            assert(!view.live && !view.queued[0] && !view.queued[1]);
            assert(!fresh_a && want_call && call.phase == ENDING);
            assert(call.link[0] == CLOSING && call.link[1] == SLC);
            assert(!strcmp(call.reason, "REOPEN") && last_audio == 11);
            event(AUDIO_EVENT, 11, 0); tick();
            paint("RETRY SOON", "CANCEL");
            assert(call.link[0] == SLC && call.link[1] == SLC);
            ms = since + RETRY_MS - 2; tick(); assert(call.phase == IDLE);
            tick(); assert(call.link[0] == OPENING);
            event(AUDIO_EVENT, 11, 3); tick();
            // A second slow start on this same control must not make a loop.
            if (n == 3) ms += 1430 - 5;
            packet(0, n, false); tick();
        }
        assert(call.link[1] == OPENING && last_audio == 22);
        event(AUDIO_EVENT, 22, 3); tick();
        paint("PREPARING", "CANCEL");
        for (int j=0; j<8; j++) packet(j%2, n, j>=4);
        tick(); paint("TALKING", "END CALL");
        assert(!strcmp(a_text, "MSBC OK") && !strcmp(b_text, "MSBC OK"));
        assert(view.live && view.c[0].relay == 2 && view.c[1].relay == 2);
        if (n == 20) break;
        int lost = n%2, id = peers[lost][0];
        // Alternate late control notifications with immediate control loss.
        if (n%4 < 2) {
            ms += STALL_MS;
            tick(); paint("PREPARING", "CANCEL");
            packet(1-lost, n, false);
            ms += 5001; tick(); tick();
            assert(call.phase == ENDING);
            ms += 15000; tick();
        }
        ic_lost(peers[lost]);
        event(CONTROL, id, 0); tick();
        event(AUDIO_EVENT, id, 0);
        event(AUDIO_EVENT, peers[1-lost][0], 0); tick();
        assert(call.phase == IDLE && !view.live && !view.queued[0] && !view.queued[1]);
        assert(view.handle[0] == NO_HANDLE && view.handle[1] == NO_HANDLE);
        assert(!ic_packet(peers[lost], 100+lost, 0, FRAME, FRAME, NULL, 0, 1, NULL));
    }
    puts("PASS slow A after reconnect: one silent reopen at 1000/1430 ms, none at 999, both controls retained");
    // Reproduce the field symptom: packets continue but one source no longer
    // passes the format check. Both service links survive the audio restart.
    unsigned valid = view.c[0].valid;
    ms += STALL_MS;
    tick(); paint("PREPARING", "CANCEL");
    for (int i=0; i<600 && call.phase == PREPARING; ++i) {
        uint8_t invalid[FRAME] = {0}, out[FRAME];
        ms += 4;
        assert(ic_packet(peers[0], 100, 0, FRAME, FRAME, invalid, FRAME, 0, out) == FRAME);
        assert(!memcmp(out+2, silence, BODY));
        ic_sent(100, 1);
        ic_completed(100, 1);
        packet(1, 20, false);
        tick();
    }
    assert(view.c[0].valid == valid && view.c[0].bad > 500);
    assert(call.phase == ENDING && call.culprit == 0 && !strcmp(call.reason,"NO DATA"));
    tick();
    event(AUDIO_EVENT, 11, 0); event(AUDIO_EVENT, 22, 0);
    ms = UINT32_MAX - 1000;
    tick(); paint("RETRY SOON", "CANCEL");
    assert(!view.live && !view.queued[0] && !view.queued[1]);
    assert(call.link[0] == SLC && call.link[1] == SLC);
    ms += RETRY_MS-2; tick();
    assert(call.phase == IDLE && retry);
    tick();
    assert(call.phase == PREPARING && call.link[0] == OPENING);
    event(AUDIO_EVENT, 11, 3); tick(); packet(0, 21, false); tick();
    event(AUDIO_EVENT, 22, 3); tick();
    for (int j=0; j<8; ++j) packet(j%2, 21, j>=4);
    tick(); paint("TALKING", "END CALL");
    puts("PASS CALL automatic audio restart: invalid frames blocked, both controls kept, timer wrap");
    input(OK, ++ms); tick(); tick();
    event(AUDIO_EVENT, 11, 0); event(AUDIO_EVENT, 22, 0); tick();
    paint("CAN START", "CALL");
    assert(!view.live && !removed && !window && !lock);
    ms += 60000; tick();
    assert(!want_call && call.phase == IDLE);
    puts("PASS CALL simulation: 3 failed checks, SYNC FULL, 10+10 automatic recoveries, fresh opposite bodies");
}
#else

static void call_flow(void)
{
    boot_with(2);
    event(NAME, 22, 1);
    event(NAME, 11, -1);
    paint("CHECK HF", "CHECK");
    assert(call.phase == IDLE && !window);
    input(NEXT, ++ms);
    paint("NO CALL", "P1 B");
    input(NEXT, ++ms);
    assert(action == REFRESH);
    input(OK, ++ms);
    assert(page == LOOKUP && last_connect == 11);
    event(CONTROL, 11, 3);
    event(NAME, 11, 0);
    paint("CAN START", "CALL");
    assert(!strcmp(a_text,"CONTROL") && !strcmp(b_text,"PAIRED"));
    event(CONTROL, 33, 3);
    event(AUDIO_EVENT, 33, 3);
    assert(drops == 1 && hangups == 1 && !opened && !window);
    input(OK, ++ms); tick();
    assert(last_connect == 22);
    event(CONTROL, 22, 3); tick();
    assert(last_audio == 11);
    event(AUDIO_EVENT, 11, 3); tick();
    assert(last_audio == 11);
    view.ready[0]=true; tick();
    assert(last_audio == 22);
    event(AUDIO_EVENT, 22, 3); tick();
    paint("PREPARING", "CANCEL");
    assert(opened == 2 && !green);
    view.ready[0]=view.ready[1]=true;
    tick(); paint("PREPARING", "CANCEL");
    view.live = true; tick();
    paint("TALKING", "END CALL");
    assert(!strcmp(a_text,"MSBC OK") && !strcmp(b_text,"MSBC OK"));
    view.live = false; tick();
    paint("PREPARING", "CANCEL");
    view.live = true; tick();
    paint("TALKING", "END CALL");
    input(OK, ++ms); tick(); tick();
    paint("ENDING", "WAIT");
    assert(!green && hangups == 3 && stops);
    event(AUDIO_EVENT, 11, 0); tick();
    ms += 30001; tick();
    paint("STOP TIME", "HOLD 35");
    input(OK, ++ms); tick();
    assert(call.phase == FAULT && call.link[1] == CLOSING && !green && hangups == 3);
    event(AUDIO_EVENT, 22, 0); tick();
    paint("STOP TIME", "CALL");
    assert(!strcmp(a_text,"CONTROL") && !strcmp(b_text,"CONTROL") && !green);
    input(OK, ++ms); tick();
    paint("PREPARING", "CANCEL");
    assert(call.link[0] == OPENING && call.link[1] == SLC && !green);
    puts("PASS delayed close: start blocked until both controls ready, explicit CALL accepted");
    event(AUDIO_EVENT, 11, 1); tick();
    assert(!green && call.phase == ENDING && !window);
    event(AUDIO_EVENT, 11, 0); tick();
    paint("RETRY SOON", "CANCEL");
    assert(!strcmp(a_text,"NO MSBC") && !strcmp(b_text,"CONTROL"));
    if (setjmp(restart)==0) {
        input(POWER, ++ms);
        assert(false);
    }
    assert(drops == 3 && !window);
    boot_with(2);
    event(NAME, 22, 1);
    event(NAME, 11, 0);
    input(OK, ++ms); tick();
    input(OK, ++ms); tick();
    ms += 10500;
    tick(); paint("ENDING", "WAIT");
    int before = opened;
    event(CONTROL, 11, 3);
    assert(drops == 5 && opened == before);
    event(CONTROL, 11, 0); tick(); paint("CAN START", "CALL");
    input(OK, ++ms); tick();
    event(CONTROL, 11, 3); tick();
    event(CONTROL, 22, 3); tick();
    assert(call.link[0] == OPENING);
    input(OK, ++ms); tick();
    event(AUDIO_EVENT, 11, 0); tick(); paint("CAN START", "CALL");
    assert(opened == before && !green);
    input(OK, ++ms); tick();
    event(AUDIO_EVENT, 11, 3); tick();
    ms += 5001; tick();
    assert(call.phase == ENDING && call.link[1] == SLC);
    event(AUDIO_EVENT, 11, 0); tick(); paint("RETRY SOON", "CANCEL");
    assert(!strcmp(a_text, "NO DATA"));
    ms += RETRY_MS; tick();
    event(AUDIO_EVENT, 11, 3); view.ready[0]=true; tick();
    assert(call.link[1] == OPENING);
    event(SYNC_FULL, 22, 0); event(AUDIO_EVENT, 22, 0); tick();
    assert(call.phase == ENDING && call.link[0] == CLOSING && call.link[1] == SLC);
    int prior_drops = drops;
    event(AUDIO_EVENT, 11, 0); tick();
    ms += 20000; tick();
    assert(drops == prior_drops+1 && call.phase == ENDING && !green);
    event(CONTROL, 11, 0); tick(); paint("RETRY SOON", "CANCEL");
    assert(call.link[0] == DOWN && call.link[1] == SLC && !strcmp(b_text, "SYNC FULL"));
    ms += RETRY_MS; tick();
    assert(last_connect == 11 && call.link[0] == DIALING);
    boot_with(2);
    event(NAME, 22, -1);
    event(NAME, 11, -1);
    paint("CHECK HF", "CHECK");
    assert(next_action() == REFRESH);
    boot_with(2);
    event(NAME, 22, 1);
    event(NAME, 11, 1);
    paint("AMBIGUOUS", "HOLD 35");
    assert(!green && !window);
}

#endif

#ifdef CONFIG_INTERCOM_LAB
static void register_flow(void)
{
    boot_with(0);
    paint("NO CALL", "ADD A");
    assert(next_action() == ADD_B);
    assert(!strcmp(a_text, "UNPAIRED") && !strcmp(b_text, "UNPAIRED"));
    action = ADD_A;
    input(OK, ++ms); event(FOUND, 11, 0); event(FOUND, 33, 0); event(SCAN_END, 0, 0);
    assert(page == MENU && !window);
    for (int i = 0; i < 2; i++) {
        int id = i ? 22 : 11;
        action = ADD_A+i;
        input(OK, ++ms); event(FOUND, id, i); event(SCAN_END, 0, 0);
        paint(i ? "BTR7" : "BTR5", "CONFIRM");
        assert(!window);
        input(OK, ++ms);
        assert(window == id && last_connect == id);
        saved[total++][0] = id;
        event(AUTH, id, 0); event(CONTROL, id, 3);
        assert(page == MENU && !window && count == i+1);
    }
    assert(known == 3 && peers[0][0] == 11 && peers[1][0] == 22);
    assert(!selectable(DEL_A) && !selectable(DEL_B) && !removed);
    event(CONTROL, 11, 0);
    assert(selectable(DEL_A) && !selectable(DEL_B));
    action = DEL_A;
    input(OK, ++ms);
    paint("DELETE A", "CONFIRM");
    input(NEXT, ++ms);
    assert(page == MENU && !removed);
    input(OK, ++ms); input(OK, ++ms);
    assert(removed == 11 && page == REMOVING);
    saved[0][0] = 22; total=1;
    event(REMOVE, 11, 0);
    assert(!window && known == 2 && count == 1 && peers[1][0] == 22);
}
#endif

#ifndef CONFIG_INTERCOM_LAB
static void automatic_call(void)
{
    reset_board(2);
    boot_radio(ESP_RST_SW);
    ms += 60000; tick();
    assert(!want_call && page == OFF);
    input(OK, ++ms);
    assert(want_call && page == INIT);
    input(OK, ++ms); // Cancel before identification; no delayed auto-start.
    event(PROFILE, 0, ESP_HF_INIT_SUCCESS);
    event(NAME, 22, 1); event(NAME, 11, 0);
    ms += 60000; tick();
    assert(!want_call && call.phase == IDLE);
    reset_board(2);
    boot_radio(ESP_RST_POWERON);
    assert(page == INIT && want_call && !window);
    event(PROFILE, 0, ESP_HF_INIT_SUCCESS);
    event(NAME, 22, -1); event(NAME, 11, 0);
    tick(); paint("RETRY SOON", "CANCEL");
    assert(known == 1 && !view.live);
    ms += RETRY_MS; tick();
    assert(page == LOOKUP && last_connect == 22);
    event(CONTROL, 22, 0); tick();
    assert(call.phase == IDLE && !window && known == 1);
    ms += RETRY_MS; tick();
    event(CONTROL, 22, 3); event(NAME, 22, 1); tick();
    assert(known == 3 && last_connect == 11 && call.link[0] == DIALING);
    event(CONTROL, 11, 3); tick();
    assert(call.link[0] == OPENING && call.link[1] == SLC);
    input(OK, ++ms); tick();
    event(AUDIO_EVENT, 11, 0); tick();
    ms += 60000; tick();
    assert(call.phase == IDLE && !want_call && !view.live);

    reset_board(2);
    boot_radio(ESP_RST_POWERON);
    event(PROFILE, 0, ESP_HF_INIT_SUCCESS);
    event(NAME, 22, 1); event(NAME, 11, 0); tick();
    assert(call.phase == PREPARING && call.link[0] == DIALING);
    event(CONTROL, 11, 0); tick();
    assert(call.phase == IDLE && retry);
    input(OK, ++ms);
    ms += 60000; tick();
    assert(!want_call && !retry && call.phase == IDLE);
    puts("PASS automatic boot: identify both, late peer, cancel setup and retry, software stop stays off");
}
#endif

int main(void)
{
    button_edges();
    call_flow();
#ifdef CONFIG_INTERCOM_LAB
    register_flow();
    puts("PASS lab menu doubles: ambiguous discovery, explicit pairing, cancel, single removal");
#else
    automatic_call();
    boot_with(1);
    assert(page == ERROR_PAGE && !window && !removed);
    puts("PASS protected menu doubles: names, both controls, readiness, end, off, refusal");
#endif
}
