#include "audio.h"
#include "panel.h"
#include "radio.h"
#include "esp_bt_main.h"
#include "esp_gap_bt_api.h"
#include "esp_hf_ag_api.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <unistd.h>
#include <string.h>

enum Page { OFF, INIT, LOOKUP, MENU, SCANNING, VERIFY, PAIRING, FORGET, REMOVING, ERROR_PAGE };
enum Action { REFRESH = 4, ADD_A, ADD_B, DEL_A, DEL_B };
static const char *const actions[] = {"CALL", "P1 A", "P1 B", "P2 AB", "CHECK",
#ifdef CONFIG_INTERCOM_LAB
    "ADD A", "ADD B", "DELETE A", "DELETE B"
#endif
};
static const char *const modes[] = {"CALL", "A", "B", "AB", "PATH"};
static enum Page page;
static Control call;
static esp_bd_addr_t bonds[2], peers[2];
static unsigned known, action, since, boot, last_report, panel_us;
static int count, cursor;
static bool checking, attached;
// A normal call can survive a lost link. Probe tests never request one.
static bool want_call, retry;
static bool fresh_a;
enum { RETRY_MS = 2000, SLOW_A_MS = 1000 };
static const char *notice;
#ifdef CONFIG_INTERCOM_LAB
static int slot;
static esp_bd_addr_t candidate;
static unsigned matches;
static bool authenticated;
#endif

static bool same(const uint8_t *a, const uint8_t *b) { return !memcmp(a, b, 6); }

static int side_of(const uint8_t *addr)
{
    for (int i = 0; i < SIDES; ++i)
        if ((known & (1u << i)) && same(peers[i], addr)) return i;
    return -1;
}

static int identified(void) { return (int)((known & 1u) + (known >> 1)); }

static bool selectable(unsigned item)
{
    if (item < REFRESH) return (known & targets((Mode)item)) == targets((Mode)item);
    if (item == REFRESH) return count > identified();
#ifdef CONFIG_INTERCOM_LAB
    if (count != identified()) return false;
    if (item == ADD_A || item == ADD_B) return !(known & (1u << (item - ADD_A)));
    int i = item - DEL_A;
    return (known & (1u << i)) && call.link[i] == DOWN;
#else
    return false;
#endif
}

static unsigned next_action(void)
{
    unsigned next = action;
    do {
        next = (next + 1) % (sizeof actions / sizeof actions[0]);
    } while (next != action && !selectable(next));
    return next;
}

static void change(enum Page next, const char *msg)
{
    page = next;
    since = clock_ms();
    notice = msg;
    if (next == MENU && !selectable(action)) {
        action = known == 3 ? CALL : REFRESH;
#ifdef CONFIG_INTERCOM_LAB
        if (known != 3 && count == identified()) action = (known & 1) ? ADD_B : ADD_A;
#endif
    }
    printf("STATE %u %s\n", next, msg ? msg : "OK");
    if (next != PAIRING) pair_window(NULL);
    if (next == ERROR_PAGE) {
        want_call = retry = false;
        audio_stop();
    }
}

static int registered(esp_bd_addr_t list[2])
{
    int n = esp_bt_gap_get_bond_device_num();
    if (n < 0 || n > 2) return -1;
    if (!n) return 0;
    int actual = n;
    if (esp_bt_gap_get_bond_device_list(&actual, list) != ESP_OK || actual != n ||
        (n == 2 && same(list[0], list[1]))) return -1;
    return n;
}

static void lookup(void)
{
    while (cursor < count && side_of(bonds[cursor]) >= 0) cursor++;
    if (cursor == count) {
        action = 0;
        retry = want_call && known != 3;
        change(MENU, count > identified() ? "CHECK HF" : NULL);
    } else {
        change(LOOKUP, NULL);
        attached = false;
        esp_err_t result = checking ? esp_hf_ag_slc_connect(bonds[cursor]) :
                                     esp_bt_gap_read_remote_name(bonds[cursor]);
        if (result != ESP_OK) {
            if (want_call) {
                retry = true;
                change(MENU, "CHECK FAIL");
            } else change(ERROR_PAGE, "CHECK FAIL");
        }
    }
}

static void identify(bool connect)
{
    checking = connect;
    count = registered(bonds);
#ifndef CONFIG_INTERCOM_LAB
    if (count != 2) { change(ERROR_PAGE, "NEED 2"); return; }
#endif
    if (count < 0) { change(ERROR_PAGE, "BOND ERROR"); return; }
    cursor = 0;
    lookup();
}

#ifdef CONFIG_INTERCOM_LAB
static bool lab_event(const Event *e)
{
    if (page == SCANNING && e->kind == FOUND && e->value == slot && side_of(e->addr) < 0) {
        if (!matches) { memcpy(candidate, e->addr, 6); matches = 1; }
        else if (!same(candidate, e->addr)) matches = 2;
        return true;
    }
    if (page == SCANNING && e->kind == SCAN_END) {
        if (matches == 1) change(VERIFY, slot ? "BTR7" : "BTR5");
        else change(MENU, matches ? "AMBIGUOUS" : "NOT FOUND");
        return true;
    }
    if (page == PAIRING && same(e->addr, candidate)) {
        if (e->kind == AUTH) {
            authenticated = e->value == ESP_BT_STATUS_SUCCESS;
            if (!authenticated) change(ERROR_PAGE, "PAIR FAIL");
        }
        if (e->kind == CONTROL) {
            pair_window(NULL);
            esp_bd_addr_t list[2];
            int n = registered(list);
            bool hit = false, other = !count;
            for (int i = 0; i < n; ++i) {
                hit |= same(list[i], candidate);
                other |= same(list[i], peers[1-slot]);
            }
            if (!authenticated || !hit || !other || n != count+1 ||
                e->value != ESP_HF_CONNECTION_STATE_SLC_CONNECTED) {
                change(ERROR_PAGE, "PAIR FAIL");
            } else {
                memcpy(peers[slot], candidate, 6);
                known |= 1u << slot;
                call.link[slot] = SLC;
                count = n;
                action = 0;
                change(MENU, "PAIRED");
            }
        }
        return true;
    }
    if (page == REMOVING && e->kind == REMOVE && same(peers[slot], e->addr)) {
        esp_bd_addr_t list[2];
        int n = registered(list);
        if (e->value != ESP_BT_STATUS_SUCCESS || n != count-1 ||
            (n == 1 && !same(list[0], peers[1-slot]))) change(ERROR_PAGE, "BOND ERROR");
        else {
            memset(peers[slot], 0, 6);
            known &= ~(1u << slot);
            count = n;
            action = 0;
            change(MENU, "REMOVED");
        }
        return true;
    }
    return false;
}

static void lab_key(int key)
{
    if (page == VERIFY || page == FORGET) {
        if (key == NEXT) { change(MENU, NULL); return; }
        if (key != OK) return;
        if (page == FORGET) {
            change(REMOVING, NULL);
            if (esp_bt_gap_remove_bond_device(peers[slot]) != ESP_OK) change(ERROR_PAGE, "DEL ERROR");
        } else {
            authenticated = false;
            change(PAIRING, NULL);
            pair_window(candidate);
            if (esp_hf_ag_slc_connect(candidate) != ESP_OK) change(ERROR_PAGE, "PAIR FAIL");
        }
        return;
    }
    if (page != MENU || key != OK) return;
    if (count != identified()) { notice = "CHECK HF"; return; }
    if (action == ADD_A || action == ADD_B) {
        slot = action - ADD_A;
        if (known & (1u << slot)) { notice = "ALREADY"; return; }
        matches = 0;
        change(SCANNING, NULL);
        if (esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY, 8, 0) != ESP_OK)
            change(MENU, "SCAN FAIL");
    } else if (action == DEL_A || action == DEL_B) {
        slot = action - DEL_A;
        if (!(known & (1u << slot))) { notice = "NO BOND"; return; }
        if (call.link[slot] != DOWN) { notice = "OFF FIRST"; return; }
        change(FORGET, slot ? "DELETE B" : "DELETE A");
    }
}
#endif

void ic_debug(int tag, int a, int b, int c, int d)
{
#ifdef CONFIG_INTERCOM_PROBE
    printf("EV %d %d %d %d %d\n", tag, a, b, c, d);
#endif
}

static void handle(const Event *e, uint32_t now)
{
    ic_debug(7, e->kind, side_of(e->addr), e->value, e->handle);
    if (page == ERROR_PAGE) return;
    if (e->kind == STOP) { change(ERROR_PAGE, "QUEUE FULL"); return; }
    if (page == INIT && e->kind == PROFILE) {
        if (e->value == ESP_HF_INIT_SUCCESS) identify(false);
        else change(ERROR_PAGE, "AG ERROR");
        return;
    }
    if (page == LOOKUP && checking && e->kind == CONTROL && cursor < count && same(e->addr, bonds[cursor])) {
        if (e->value == ESP_HF_CONNECTION_STATE_SLC_CONNECTED) {
            attached = true;
            if (esp_bt_gap_read_remote_name(bonds[cursor]) != ESP_OK) change(ERROR_PAGE, "NAME ERROR");
        } else {
            cursor++;
            lookup();
        }
        return;
    }
    if (page == LOOKUP && e->kind == NAME && cursor < count && same(e->addr, bonds[cursor])) {
        if (e->value >= 0) {
            if (known & (1u << e->value)) { change(ERROR_PAGE, "AMBIGUOUS"); return; }
            memcpy(peers[e->value], e->addr, 6);
            known |= 1u << e->value;
            if (attached) {
                call.link[e->value] = SLC;
                if (e->value == 0) fresh_a = true;
            }
        } else if (attached) {
            esp_hf_ag_slc_disconnect(bonds[cursor]);
        }
        cursor++;
        lookup();
        return;
    }
#ifdef CONFIG_INTERCOM_LAB
    if (lab_event(e)) return;
#endif
    int i = side_of(e->addr);
    esp_bd_addr_t addr;
    memcpy(addr, e->addr, 6);
    if (e->kind == CONTROL) {
        bool up = e->value == ESP_HF_CONNECTION_STATE_SLC_CONNECTED;
        if (up && (i < 0 || call.link[i] != DIALING)) {
            esp_hf_ag_slc_disconnect(addr);
            return;
        }
        if (i >= 0) control_link(&call, i, up, now);
        if (i == 0) fresh_a = up;
    } else if (e->kind == SYNC_FULL && i >= 0 && call.phase == PREPARING && call.link[i] == OPENING) {
        // The failed synchronous link never opened. Keep B and let the next
        // retry establish A afresh after its audio has closed.
        call.link[i] = SLC;
        call.release_first = i == 1 && call.link[0] == WIDE;
        finish(&call, i, "SYNC FULL", now);
    } else if (e->kind == AUDIO_EVENT) {
        bool closed = e->value == ESP_HF_AUDIO_STATE_DISCONNECTED;
        bool wide = e->value == ESP_HF_AUDIO_STATE_CONNECTED_MSBC;
        if (i < 0 || call.link[i] == DOWN) {
            if (!closed) esp_hf_ag_audio_disconnect(addr);
            return;
        }
        if (wide && call.phase == PREPARING && call.link[i] == OPENING &&
            !audio_open(i, e->handle, now)) {
            finish(&call, i, "BAD HANDLE", now);
        }
        audio_link(&call, i, wide, closed, now);
    } else if (e->kind == AUTH && i >= 0 && e->value != ESP_BT_STATUS_SUCCESS) {
        finish(&call, i, "AUTH FAIL", now);
    }
    if (call.phase == ENDING) audio_stop();
}

static void start_radio(bool automatic)
{
    want_call = automatic;
    retry = false;
    change(INIT, NULL);
    display("STARTING", "", "", "WAIT", "", false);
    esp_err_t err = radio_start();
    if (err != ESP_OK) {
        printf("INIT_ERROR %d\n", (int)err);
        change(ERROR_PAGE, "INIT ERROR");
    }
}

static void start_mode(Mode mode, uint32_t now)
{
    if (begin(&call, mode, known, now)) {
        notice = NULL;
        retry = false;
        want_call = mode == CALL;
        audio_begin(mode, peers);
    } else notice = "CHECK HF";
}

static void input(int key, uint32_t now)
{
    if (key == POWER && page != OFF) {
        want_call = retry = false;
        pair_window(NULL);
        audio_stop();
        display("STOPPING", "", "", "RADIO OFF", "", false);
        for (int i = 0; i < SIDES; i++)
            if (call.link[i] >= SLC) esp_hf_ag_slc_disconnect(peers[i]);
        vTaskDelay(pdMS_TO_TICKS(700));
        esp_restart();
    }
    if (page == OFF && key == OK) {
#ifdef CONFIG_INTERCOM_LAB
        start_radio(false);
#else
        start_radio(true);
#endif
        return;
    }
    if (want_call && (page == INIT || page == LOOKUP ||
                      (page == MENU && call.phase != PREPARING && call.phase != ACTIVE))) {
        if (key == OK) {
            want_call = retry = false;
            notice = NULL;
        }
        return;
    }
    if (page == MENU) {
        if (call.phase != IDLE) {
            if (key == OK && (call.phase == ACTIVE || call.phase == PREPARING)) {
                want_call = retry = false;
                audio_stop();
                finish(&call, -1, NULL, now);
            }
        } else if (key == NEXT) {
            notice = call.reason = NULL;
            action = next_action();
        } else if (key == OK && action < REFRESH) {
            start_mode((Mode)action, now);
        } else if (key == OK && action == REFRESH) {
            call.reason = NULL;
            identify(true);
            return;
        }
    }
#ifdef CONFIG_INTERCOM_LAB
    if (call.phase == IDLE && action > REFRESH) lab_key(key);
#endif
}

static void progress(uint32_t now, Snapshot *s)
{
    if (page != MENU) {
        if (page != OFF && page != ERROR_PAGE && now - since > (page == LOOKUP ? 45000u : 30000u))
            change(ERROR_PAGE, "TIMEOUT");
        return;
    }
    // Retry only after every outstanding close has been acknowledged.
    if (want_call && call.phase == IDLE) {
        if (retry && now - since < RETRY_MS) return;
        if (known != 3) {
            identify(true);
            return;
        }
        action = CALL;
        start_mode(CALL, now);
    }
    if (s->mismatch && (call.phase == PREPARING || call.phase == ACTIVE))
        finish(&call, -1, "PATH ERROR", now);
    bool ready = (call.mode == CALL || call.mode == TEST_PATH) ? s->live :
        (targets(call.mode) & ((unsigned)s->ready[0] | ((unsigned)s->ready[1]<<1))) == targets(call.mode);
    if (call.phase == PREPARING && targets(call.mode) == 3 &&
        call.link[0] == WIDE && call.link[1] == SLC) {
        if (!s->ready[0]) {
            if (now - call.since < 5000) return;
            finish(&call, 0, "NO DATA", now);
        } else if (fresh_a) {
            // A slow first BTR5 audio session after control reconnection can
            // be inaudible despite TX completions. Reopen once, before B
            // opens and before the microphone gate can pass either voice.
            fresh_a = false;
            if (call.mode == CALL && s->c[0].startup_ms >= SLOW_A_MS) {
                ic_debug(19, 0, s->c[0].startup_ms, SLOW_A_MS, 0);
                finish(&call, 0, "REOPEN", now);
            }
        }
    }
    Command cmd = advance(&call, ready, now);
    if (call.phase == IDLE && want_call) {
        since = now;
        retry = true;
        ic_debug(18, call.culprit, known, RETRY_MS, 0);
    }
    if (call.phase == ENDING || call.phase == FAULT) {
        if (call.reason && !strcmp(call.reason, "NO DATA") && s->ready[0] != s->ready[1])
            call.culprit = s->ready[0] ? 1 : 0;
        audio_stop();
    }
    if (cmd.op == WAIT) return;
    ic_debug(8, cmd.op, cmd.side, call.phase, call.mode);
    uint8_t *peer = peers[cmd.side];
    esp_err_t result = ESP_FAIL;
    switch (cmd.op) {
    case CONNECT: result = esp_hf_ag_slc_connect(peer); break;
    case AUDIO: result = esp_hf_ag_audio_connect(peer); break;
    case HANGUP: result = esp_hf_ag_audio_disconnect(peer); break;
    case DROP: result = esp_hf_ag_slc_disconnect(peer); break;
    default: break;
    }
    if (result != ESP_OK) {
        if (cmd.op == CONNECT) call.link[cmd.side] = DOWN;
        if (cmd.op == AUDIO) call.link[cmd.side] = SLC;
        finish(&call, cmd.side, "CMD ERROR", now);
        audio_stop();
    }
}

static const char *status(int i, Snapshot *s)
{
    if (page == OFF || page == INIT) return "OFF";
    if (call.reason && call.culprit == i) return call.reason;
    if (!(known & (1u << i))) return count > identified() ? "UNKNOWN" : "UNPAIRED";
    switch (call.link[i]) {
    case DOWN: return "PAIRED";
    case DIALING: return "CONNECTING";
    case SLC: return "CONTROL";
    case OPENING: return "AUDIO WAIT";
    case WIDE: return s->ready[i] ? "MSBC OK" : "MSBC WAIT";
    case CLOSING: return "CLOSING";
    }
    return "ERROR";
}

static void render(Snapshot *s)
{
    const char *title = notice, *label = "WAIT", *keys = "";
    switch (page) {
    case OFF: title = "RADIO OFF"; label = "START"; keys = "35 OK"; break;
    case INIT: title = "STARTING"; break;
    case LOOKUP: title = "IDENTIFY"; break;
    case SCANNING: title = "SCANNING"; break;
    case VERIFY: case FORGET: label = "CONFIRM"; keys = "0 NO 35 YES"; break;
    case PAIRING: title = "PAIRING"; break;
    case REMOVING: title = "REMOVING"; break;
    case ERROR_PAGE: label = "HOLD 35"; break;
    case MENU:
        if (call.phase == IDLE) {
            if (!title) title = call.reason ? call.reason : known == 3 ? "CAN START" : "NO CALL";
            label = actions[action];
            keys = next_action() == action ? "35 OK" : "0 NXT 35 OK";
        } else if (call.phase == ENDING) title = "ENDING";
        else if (call.phase == FAULT) { title = call.reason; label = "HOLD 35"; }
        else {
            title = call.phase == PREPARING ? "PREPARING" : call.mode == CALL ? "TALKING" : "TEST ONLY";
            if (call.mode == CALL) {
                label = call.phase == ACTIVE ? "END CALL" : "CANCEL";
                keys = "35 OK";
            } else {
                label = call.mode == TEST_PATH ? "PATH TEST" : actions[call.mode];
                keys = "35 END";
            }
        }
        break;
    }
    if (want_call && call.phase != ACTIVE) {
        if (page == MENU && call.phase == IDLE) title = "RETRY SOON";
        label = "CANCEL";
        keys = "35 OK";
    }
    display(title, status(0, s), status(1, s), label, keys, call.phase == ACTIVE && call.mode == CALL);
}

// Each line is one coherent two-link snapshot. Counters are cumulative, never addresses.
static void report(uint32_t now, const Snapshot *s)
{
    if (now - last_report < 1000 || page == OFF) return;
    last_report = now;
    char line[512];
    int n = snprintf(line, sizeof line, "IC2 %08x %lu %lu %s %u %u %lu %lu %lu %u %u %u %u",
        boot, (unsigned long)now, (unsigned long)s->epoch, modes[call.mode], call.phase, s->live,
        (unsigned long)esp_get_free_heap_size(), (unsigned long)esp_get_minimum_free_heap_size(),
        (unsigned long)s->work_us, panel_us, known, page, s->mismatch);
    for (int i = 0; i < SIDES; ++i) {
        const Counts *c = &s->c[i];
#ifdef CONFIG_INTERCOM_PROBE
        if (c->rx) ic_debug(14, i, c->status_bad, c->length_bad, c->bad - c->status_bad - c->length_bad);
        if (call.mode == CALL && c->valid)
            ic_debug(20, i, c->rx_scale_zero, c->rx_scale_high, c->tx_scale_high);
        if (c->header_bad || c->prefix_bad || c->crc_bad) {
            ic_debug(16, i, c->header_bad, c->prefix_bad, c->crc_bad);
            ic_debug(17, i, c->uniform, c->shifted, c->shift_offset);
        }
#endif
        if (n < 0 || n >= (int)sizeof line) return;
        n += snprintf(line+n, sizeof line-n,
            " %u %u %d %u %u %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %u",
            call.link[i], s->handle[i], c->role, c->size, s->ready[i],
            (unsigned long)c->rx, (unsigned long)c->bad, (unsigned long)c->valid,
            (unsigned long)c->relay, (unsigned long)c->tx, (unsigned long)c->fail,
            (unsigned long)c->done, (unsigned long)c->drop, (unsigned long)c->empty,
            (unsigned long)c->gap_ms, (unsigned long)c->max_age,
            (unsigned long)c->startup_ms, (unsigned long)c->bad_ms, s->queued[i]);
    }
    if (n > 0 && n < (int)sizeof line) puts(line);
}

#ifdef CONFIG_INTERCOM_PROBE
// No registration or human audio command is accepted on the wire.
static void probe(uint32_t now)
{
    static char buf[4];
    static unsigned used;
    char ch;
    while (read(STDIN_FILENO, &ch, 1) == 1) {
        if (ch == '\n') {
            if (used == 3 && buf[0] == 'I' && buf[1] == 'C') {
                char cmd = buf[2];
                if (cmd == '?') printf("PROBE %u %u %u %u %d\n", page, known, call.phase, action, count);
                if (cmd == 'O' && page == OFF) start_radio(false);
                if (cmd == 'X' && page != OFF) input(POWER, now);
                if (cmd == 'E' && (want_call || (page == MENU && call.phase != IDLE))) input(OK, now);
                if (page == MENU && call.phase == IDLE && !want_call && cmd == 'S' &&
                    begin(&call, TEST_PATH, known, now)) {
                    notice = NULL;
                    action = TEST_AB;
                    audio_begin(TEST_PATH, peers);
                }
                if (page == MENU && (cmd == 'L' || cmd == 'M') &&
                    (call.phase == IDLE || (call.phase == ACTIVE &&
                     (call.mode == TEST_PATH || call.mode == CALL)))) {
                    int i = cmd == 'M';
                    if (call.link[i] == SLC || call.link[i] == WIDE)
                        esp_hf_ag_slc_disconnect(peers[i]);
                }
                if (page == MENU && call.phase == IDLE && !want_call &&
                    (cmd == 'A' || cmd == 'B' || cmd == 'D' || cmd == 'R')) {
                    action = cmd == 'A' ? TEST_A : cmd == 'B' ? TEST_B : cmd == 'D' ? TEST_AB : REFRESH;
                    if (selectable(action)) input(OK, now);
                    else change(MENU, known == 3 ? NULL : "CHECK HF");
                }
            }
            used = 0;
        } else if (used < sizeof buf) buf[used++] = ch;
    }
}
#endif

static void boot_radio(int reason)
{
#ifdef CONFIG_INTERCOM_LAB
    bool automatic = false;
#else
    // GPIO35 power-off deliberately restarts in software and must stay off.
    bool automatic = reason == ESP_RST_POWERON;
#endif
    printf("INTERCOM 0.2.10 %s reset=%d\n", automatic ? "AUTO" : "OFF", reason);
    if (automatic) start_radio(true);
}

void app_main(void)
{
    panel_init();
    boot = esp_random();
    boot_radio(esp_reset_reason());
    for (;;) {
        Event event;
        while (radio_next(&event)) handle(&event, clock_ms());
        uint32_t now = clock_ms();
#ifdef CONFIG_INTERCOM_PROBE
        probe(now);
        now = clock_ms();
#endif
        int key = button(now);
        if (key) input(key, now);
        Snapshot s;
        audio_snapshot(&s);
        now = clock_ms();
        progress(now, &s);
        int64_t start = esp_timer_get_time();
        render(&s);
        panel_us += (unsigned)(esp_timer_get_time() - start);
        report(now, &s);
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
