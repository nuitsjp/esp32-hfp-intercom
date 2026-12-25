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

enum { RETRY_MS = 2000, SLOW_A_MS = 1000, VOLUME_MS = 3000, SLEEP_MS = 15000,
       MAX_FOUND = 24, CLOSE_MS = 30000 };
enum Action { MAKE_CALL, PAIR_A, PAIR_B, RESET_ALL };
static const char *const actions[] = {"CALL", "PAIR A", "PAIR B", "RESET ALL"};
static const char *const talking[] = {"VOL A", "VOL B", "END CALL"};
static const char *const modes[] = {"CALL", "A", "B", "AB", "PATH"};
static const char *const tests[] = {"", "P1 A", "P1 B", "P2 AB", "PATH TEST"};

// Firmware identity checked against the ELF by the application-only updater.
#ifdef CONFIG_INTERCOM_LAB
#define BUILD_NAME ic_build_lab
#elif defined(CONFIG_INTERCOM_PROBE)
#define BUILD_NAME ic_build_probe
#else
#define BUILD_NAME ic_build_device
#endif
const char BUILD_NAME[] = "INTERCOM 0.3.0";

static Page page;
static Control call;
static Settings settings;
static unsigned known, action, slot, boot, last_report, panel_us;
static uint32_t activity, retry_at;
static bool asleep, confirm, want_call, retry, fresh_a, draining, announced;
static const char *notice;

// Only one GAP operation may be outstanding. A cancelled operation can
// return to MENU before the SDK acknowledges its last disconnect.
typedef enum { NONE, STARTING, FREE_SLOT, INQUIRY, CANCEL_SCAN, AUTHENTICATING,
               CHECK_MSBC, CHECK_DATA, ABORT_PAIR, RESET_LINKS, REMOVING } Job;
static Job job;
static uint32_t job_since;
typedef struct {
    esp_bd_addr_t addr;
    char name[NAME_LEN+1];
    int8_t rssi;
    bool hfp;
} Candidate;
static Candidate candidates[MAX_FOUND];
static unsigned found, pick;
static bool authenticated, attached;
static esp_bd_addr_t bonds[CONFIG_BT_SMP_MAX_BONDS], removing;
static int count;

static int side_of(const uint8_t *addr)
{
    for (int i = 0; i < SIDES; ++i)
        if ((known & (1u << i)) && same(settings.addr[i], addr)) return i;
    return -1;
}

static void wait_for(Job next)
{
    job = next;
    job_since = clock_ms();
}

static void change(Page next, const char *msg)
{
    page = next;
    activity = clock_ms();
    asleep = false;
    notice = msg;
    action = next == MENU && known != 3 ? PAIR_A : 0;
    confirm = false;
    if (next != PAIRING) pair_window(NULL);
    if (next == ERROR_PAGE) {
        want_call = retry = draining = false;
        audio_stop();
    }
    printf("STATE %u %s\n", next, msg ? msg : "OK");
}

static bool save(const Settings *s)
{
    if (settings_save(s) != ESP_OK) {
        change(ERROR_PAGE, "NVS ERROR");
        return false;
    }
    settings = *s;
    return true;
}

static bool read_bonds(void)
{
    int n = esp_bt_gap_get_bond_device_num();
    count = n;
    if (n < 0 || n > CONFIG_BT_SMP_MAX_BONDS ||
        (n && (esp_bt_gap_get_bond_device_list(&count, bonds) != ESP_OK || count != n))) {
        change(ERROR_PAGE, "BOND ERROR");
        return false;
    }
    return true;
}

static bool bonded(const uint8_t *addr)
{
    for (int i = 0; i < count; ++i)
        if (same(bonds[i], addr)) return true;
    return false;
}

// An interrupted replacement has at most one unassigned key to remove.
// Only the explicit RESET ALL operation removes every Classic bond.
static void cleanup(void)
{
    if (!read_bonds()) return;
    if ((settings.resetting && count) || (present(settings.pending) && bonded(settings.pending))) {
        memcpy(removing, settings.resetting ? bonds[0] : settings.pending, sizeof removing);
        wait_for(REMOVING);
        if (esp_bt_gap_remove_bond_device(removing) != ESP_OK)
            change(ERROR_PAGE, "BOND ERROR");
        return;
    }
    if (settings.resetting || present(settings.pending)) {
        Settings done = settings;
        memset(done.pending, 0, sizeof done.pending);
        done.resetting = 0;
        if (settings.resetting) notice = "CLEARED";
        if (!save(&done)) return;
    }
    wait_for(NONE);
}

static void profile_ready(void)
{
    if (!read_bonds()) return;
    known = 0;
    for (int i = 0; i < SIDES; ++i)
        if (present(settings.addr[i]) && bonded(settings.addr[i])) known |= 1u << i;
    want_call &= known == 3;
    wait_for(NONE);
    change(want_call ? CONNECTING : MENU, known == 3 ? NULL : "PAIR BOTH");
    if (settings.resetting || present(settings.pending)) cleanup();
}

static void scan(void)
{
    found = pick = 0;
    wait_for(INQUIRY);
    if (esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY, 8, 0) != ESP_OK) {
        wait_for(NONE);
        change(MENU, "SCAN FAIL");
    }
}

static void start_scan(void)
{
    change(SCANNING, NULL);
    // Leave the other SLC alone, but make room for a replacement ACL.
    if (call.link[slot] == SLC) {
        wait_for(FREE_SLOT);
        if (esp_hf_ag_slc_disconnect(settings.addr[slot]) != ESP_OK)
            change(ERROR_PAGE, "CTRL ERROR");
    } else scan();
}

static void discovered_peer(const Event *e)
{
    if (!present(e->addr) || same(e->addr, settings.addr[1-slot])) return;
    unsigned i = 0;
    while (i < found && !same(candidates[i].addr, e->addr)) ++i;
    if (i == MAX_FOUND) return;
    Candidate *c = &candidates[i];
    if (i == found) {
        memcpy(c->addr, e->addr, sizeof c->addr);
        memcpy(c->name, e->name, sizeof c->name);
        c->rssi = e->value;
        c->hfp = e->hfp;
        if (!c->name[0]) strcpy(c->name, "UNNAMED");
        ++found;
    } else {
        if (e->name[0]) memcpy(c->name, e->name, sizeof c->name);
        if (e->value != 127) c->rssi = e->value;
        c->hfp |= e->hfp;
    }
}

static void cancel_pair(const char *reason, bool disconnect)
{
    pair_window(NULL);
    audio_stop();
    change(MENU, reason);
    if (disconnect) {
        wait_for(ABORT_PAIR);
        esp_hf_ag_slc_disconnect(candidates[pick].addr);
    } else cleanup();
}

static void start_pair(void)
{
    if (!read_bonds()) return;
    Candidate *c = &candidates[pick];
    // A bonded device may reuse its key when opening the authenticated SLC.
    authenticated = bonded(c->addr);
    attached = false;
    if (!authenticated) {
        if (count == CONFIG_BT_SMP_MAX_BONDS) { change(MENU, "BONDS FULL"); return; }
        Settings pending = settings;
        // Re-registering a slot whose link key is already gone must leave a
        // loadable record even if power fails while the new key is in flight.
        if (same(c->addr, pending.addr[slot])) {
            memset(pending.addr[slot], 0, sizeof pending.addr[slot]);
            memset(pending.name[slot], 0, sizeof pending.name[slot]);
            pending.volume[slot] = DEFAULT_VOLUME;
            known &= ~(1u << slot);
        }
        memcpy(pending.pending, c->addr, sizeof pending.pending);
        if (!save(&pending)) return;
    }
    change(PAIRING, NULL);
    wait_for(AUTHENTICATING);
    pair_window(c->addr);
    if (esp_hf_ag_slc_connect(c->addr) != ESP_OK)
        cancel_pair("PAIR FAIL", false);
}

static bool speaker(esp_bd_addr_t addr, unsigned volume)
{
    return esp_hf_ag_volume_control(addr, ESP_HF_VOLUME_CONTROL_TARGET_SPK, volume) == ESP_OK;
}

static void pair_event(const Event *e, uint32_t now)
{
    Candidate *c = &candidates[pick];
    if (e->kind == CONTROL) {
        attached = e->value == ESP_HF_CONNECTION_STATE_SLC_CONNECTED;
        if (!attached) {
            cancel_pair(job == AUTHENTICATING ? "PAIR FAIL" : "NO MSBC", false);
            return;
        }
    } else if (e->kind == AUTH) {
        if (e->value != ESP_BT_STATUS_SUCCESS) { cancel_pair("AUTH FAIL", true); return; }
        authenticated = true;
        pair_window(NULL);
    } else if (e->kind == SYNC_FULL) {
        cancel_pair("SYNC FULL", true);
        return;
    } else if (e->kind == AUDIO_EVENT) {
        if (job != CHECK_MSBC || e->value != ESP_HF_AUDIO_STATE_CONNECTED_MSBC ||
            !audio_open(slot, e->handle, now)) {
            cancel_pair("NO MSBC", true);
        } else wait_for(CHECK_DATA);
        return;
    }
    if (job != AUTHENTICATING || !authenticated || !attached) return;
    pair_window(NULL);
    if (!read_bonds()) return;
    if (!bonded(c->addr)) { cancel_pair("PAIR FAIL", true); return; }
    if ((known & (1u << (1-slot))) && !bonded(settings.addr[1-slot])) {
        change(ERROR_PAGE, "BOND ERROR");
        return;
    }
    esp_bd_addr_t addr[2] = {0};
    memcpy(addr[slot], c->addr, sizeof c->addr);
    audio_begin(slot ? TEST_B : TEST_A, addr); // Single link, no microphone bridge.
    wait_for(CHECK_MSBC);
    if (!speaker(c->addr, DEFAULT_VOLUME) || esp_hf_ag_audio_connect(c->addr) != ESP_OK)
        cancel_pair("PAIR FAIL", true);
}

static void paired(uint32_t now)
{
    Candidate *c = &candidates[pick];
    Settings next = settings;
    memset(next.pending, 0, sizeof next.pending);
    if (!same(c->addr, settings.addr[slot]))
        memcpy(next.pending, settings.addr[slot], sizeof next.pending);
    memcpy(next.addr[slot], c->addr, sizeof c->addr);
    memcpy(next.name[slot], c->name, sizeof c->name);
    next.volume[slot] = DEFAULT_VOLUME;
    if (!save(&next)) return;
    known |= 1u << slot;
    wait_for(NONE);
    call.link[slot] = WIDE;
    finish(&call, -1, NULL, now);
    audio_notify(1u << slot, TONE_PAIRED, 0);
    draining = true;
    change(MENU, "PAIRED OK");
}

static void reset_all(void)
{
    change(MENU, "CLEARING");
    wait_for(RESET_LINKS);
    for (int i = 0; i < SIDES; ++i)
        if (call.link[i] == SLC && esp_hf_ag_slc_disconnect(settings.addr[i]) != ESP_OK)
            change(ERROR_PAGE, "CTRL ERROR");
}

void ic_debug(int tag, int a, int b, int c, int d)
{
#ifdef CONFIG_INTERCOM_PROBE
    printf("EV %d %d %d %d %d\n", tag, a, b, c, d);
#endif
}

static void set_volume(unsigned i, int value, bool local)
{
    if ((unsigned)value > MAX_VOLUME || settings.volume[i] == value) return;
    if (local && !speaker(settings.addr[i], value)) {
        notice = "VGS ERROR";
        return;
    }
    Settings updated = settings;
    updated.volume[i] = value;
    if (!save(&updated)) return;
    if (page == TALKING || page == VOLUME) {
        notice = NULL;
        audio_notify(1u << i, TONE_LEVEL, value);
    }
}

static void handle(const Event *e, uint32_t now)
{
    int i = side_of(e->addr);
    ic_debug(7, e->kind, i, e->value, e->handle);
    if (page == ERROR_PAGE || page == OFF) return;
    if (e->kind == STOP) { change(ERROR_PAGE, "QUEUE FULL"); return; }
    if (e->kind == BOND_ERROR) { change(ERROR_PAGE, "NVS ERROR"); return; }
    if (e->kind == PROFILE && job == STARTING) {
        if (e->value == ESP_HF_INIT_SUCCESS) profile_ready();
        else change(ERROR_PAGE, "AG ERROR");
        return;
    }
    if (e->kind == FOUND) {
        if (job == INQUIRY) discovered_peer(e);
        return;
    }
    if (e->kind == SCAN_END) {
        if (job == INQUIRY) change(PICK, found ? NULL : "NOT FOUND");
        if (job == INQUIRY || job == CANCEL_SCAN) wait_for(NONE);
        return;
    }
    if (e->kind == REMOVE && job == REMOVING && same(e->addr, removing)) {
        if (e->value != ESP_BT_STATUS_SUCCESS || !read_bonds() || bonded(removing))
            change(ERROR_PAGE, "BOND ERROR");
        else cleanup();
        return;
    }
    if (page == PAIRING && same(e->addr, candidates[pick].addr)) {
        pair_event(e, now);
        return;
    }
    esp_bd_addr_t addr;
    memcpy(addr, e->addr, sizeof addr);
    if (job == ABORT_PAIR && same(addr, candidates[pick].addr)) {
        if (e->kind == CONTROL) {
            if (e->value == ESP_HF_CONNECTION_STATE_SLC_CONNECTED) esp_hf_ag_slc_disconnect(addr);
            else cleanup();
        }
        if (e->kind == AUDIO_EVENT && e->value != ESP_HF_AUDIO_STATE_DISCONNECTED)
            esp_hf_ag_audio_disconnect(addr);
        return;
    }
    if (e->kind == SPEAKER) {
        if (i >= 0 && call.link[i] >= SLC && call.link[i] != CLOSING && job != RESET_LINKS)
            set_volume(i, e->value, false);
        return;
    }

    if (e->kind == CONTROL) {
        bool up = e->value == ESP_HF_CONNECTION_STATE_SLC_CONNECTED;
        if (up && (i < 0 || call.link[i] != DIALING)) {
            esp_hf_ag_slc_disconnect(addr);
            return;
        }
        if (i < 0) return;
        control_link(&call, i, up, now);
        if (i == 0) fresh_a = up;
        if (!up && job == FREE_SLOT && i == (int)slot) {
            if (page == SCANNING) scan();
            else wait_for(NONE);
        }
    } else if (e->kind == SYNC_FULL && i >= 0 && call.phase == PREPARING && call.link[i] == OPENING) {
        call.link[i] = SLC;
        call.release_first = i == 1 && call.link[0] == WIDE;
        finish(&call, i, "SYNC FULL", now);
    } else if (e->kind == AUDIO_EVENT) {
        bool closed = e->value == ESP_HF_AUDIO_STATE_DISCONNECTED;
        bool wide = e->value == ESP_HF_AUDIO_STATE_CONNECTED_MSBC;
        if (i < 0 || call.link[i] == DOWN || call.link[i] == SLC) {
            if (!closed) esp_hf_ag_audio_disconnect(addr);
            return;
        }
        if (wide && call.phase == PREPARING && call.link[i] == OPENING &&
            !audio_open(i, e->handle, now)) finish(&call, i, "BAD HANDLE", now);
        audio_link(&call, i, wide, closed, now);
    } else if (e->kind == AUTH && i >= 0 && e->value != ESP_BT_STATUS_SUCCESS &&
               (call.phase == PREPARING || call.phase == ACTIVE)) {
        finish(&call, i, "AUTH FAIL", now);
    }
    if (call.phase == ENDING && announced && i >= 0) {
        announced = false;
        audio_notify(1u << (1-i), TONE_LOST, 0);
        draining = true;
        change(CONNECTING, "LINK LOST");
    }
    if (call.phase == ENDING && !draining) audio_stop();
}

static void start_radio(bool automatic)
{
    want_call = automatic;
    retry = false;
    change(CONNECTING, NULL);
    wait_for(STARTING);
    esp_err_t err = radio_start();
    if (err != ESP_OK) {
        printf("INIT_ERROR %d\n", (int)err);
        change(ERROR_PAGE, "INIT ERROR");
    }
}

static void start_mode(Mode mode, uint32_t now)
{
    if (!begin(&call, mode, known, now)) return;
    notice = NULL;
    retry = false;
    want_call = mode == CALL;
    audio_begin(mode, settings.addr);
}

static void stop_call(uint32_t now)
{
    want_call = retry = announced = false;
    if (call.phase == ACTIVE || call.phase == PREPARING) {
        if (page == TALKING || page == VOLUME) {
            audio_notify(3, TONE_END, 0);
            draining = true;
        } else audio_stop();
        finish(&call, -1, NULL, now);
    }
    change(MENU, NULL);
}

static void power_off(void)
{
    want_call = retry = false;
    pair_window(NULL);
    audio_stop();
    if (job == INQUIRY) esp_bt_gap_cancel_discovery();
    if (page == PAIRING) esp_hf_ag_slc_disconnect(candidates[pick].addr);
    for (int i = 0; i < SIDES; ++i)
        if (call.link[i] != DOWN) esp_hf_ag_slc_disconnect(settings.addr[i]);
    vTaskDelay(pdMS_TO_TICKS(700));
    esp_restart();
}

static void input(int key, uint32_t now)
{
    activity = now;
    if (asleep) { asleep = false; return; }
    if (key == POWER) {
        if (page != OFF) power_off();
        return;
    }
    switch (page) {
    case OFF:
        if (key == OK) start_radio(true);
        break;
    case CONNECTING:
        if (key == OK) stop_call(now);
        break;
    case TALKING:
        if (key == NEXT) action = (action + 1) % 3;
        else if (action < 2) {
            slot = action;
            change(VOLUME, NULL);
        } else stop_call(now);
        break;
    case VOLUME:
        set_volume(slot, settings.volume[slot] + (key == NEXT ? -1 : 1), true);
        break;
    case MENU:
        if (job != NONE) break;
        if (call.phase == ACTIVE || call.phase == PREPARING) {
            if (key == OK) stop_call(now); // Wired measurements.
            break;
        }
        if (key == NEXT) {
            if (++action > RESET_ALL || (action == RESET_ALL && !count &&
                !present(settings.addr[0]) && !present(settings.addr[1])))
                action = known == 3 ? MAKE_CALL : PAIR_A;
        } else if (action == MAKE_CALL) {
            // A quick CALL after END CALL waits for the two close callbacks.
            want_call = true;
            change(CONNECTING, NULL);
        } else if (call.phase == IDLE) {
            if (action == RESET_ALL) change(CONFIRM_RESET, NULL);
            else {
                slot = action - PAIR_A;
                start_scan();
            }
        }
        break;
    case SCANNING:
        if (key == OK) {
            change(MENU, NULL);
            if (job == INQUIRY) {
                wait_for(CANCEL_SCAN);
                esp_bt_gap_cancel_discovery();
            }
        }
        break;
    case PICK:
        if (key == NEXT) pick = (pick + 1) % (found + 2);
        else if (pick < found) start_pair();
        else if (pick == found) start_scan();
        else change(MENU, NULL);
        break;
    case PAIRING:
        if (key == OK) cancel_pair(NULL, true);
        break;
    case CONFIRM_RESET:
        if (key == NEXT) confirm = !confirm;
        else if (confirm) reset_all();
        else change(MENU, NULL);
        break;
    case ERROR_PAGE: break;
    }
}

static void progress(uint32_t now, const Snapshot *s)
{
    if (page == OFF || page == ERROR_PAGE) return;
    if (page == VOLUME && now - activity >= VOLUME_MS) change(TALKING, NULL);
    else if ((page == TALKING || page == MENU) && now - activity >= SLEEP_MS) asleep = true;

    if (job != NONE) {
        uint32_t elapsed = now - job_since;
        if (job == RESET_LINKS && call.link[0] == DOWN && call.link[1] == DOWN) {
            Settings empty = EMPTY_SETTINGS;
            empty.resetting = 1;
            if (!save(&empty)) return;
            known = 0;
            action = PAIR_A;
            cleanup();
        } else if (job == CHECK_DATA && s->ready[slot]) {
            paired(now);
        } else if (page == PAIRING) {
            if (job == AUTHENTICATING && elapsed >= 30000) cancel_pair("AUTH TIME", true);
            if (job == CHECK_MSBC && elapsed >= 15000) cancel_pair("NO MSBC", true);
            if (job == CHECK_DATA && elapsed >= 5000) cancel_pair("NO DATA", true);
        } else if (elapsed >= CLOSE_MS) {
            change(ERROR_PAGE, job == STARTING ? "INIT TIME" : "STOP TIME");
        }
        return;
    }

    if (draining) {
        // A lost radio must not keep a stop waiting forever for tone packets.
        if (s->playing && now - call.since < 400) return;
        draining = false;
        audio_stop();
    }
    if (call.phase == IDLE) {
        if (!want_call || (retry && now - retry_at < RETRY_MS)) return;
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
            // Retain the one silent reopen for a slow first A session.
            fresh_a = false;
            if (call.mode == CALL && s->c[0].startup_ms >= SLOW_A_MS) {
                ic_debug(19, 0, s->c[0].startup_ms, SLOW_A_MS, 0);
                finish(&call, 0, "REOPEN", now);
            }
        }
    }
    if (announced && call.phase == PREPARING && !ready && now - call.since >= 5000) {
        int lost = s->ready[0] == s->ready[1] ? -1 : s->ready[0] ? 1 : 0;
        finish(&call, lost, "NO DATA", now);
        audio_notify(lost < 0 ? 3 : 1u << (1-lost), TONE_LOST, 0);
        announced = false;
        draining = true;
        return;
    }
    Command cmd = advance(&call, ready, now);
    if (call.phase == FAULT) { change(ERROR_PAGE, call.reason); return; }
    if (call.phase == IDLE && present(settings.pending)) { cleanup(); return; }
    if (call.phase == ACTIVE && call.mode == CALL && page == CONNECTING) {
        change(TALKING, NULL);
        announced = true;
        audio_notify(3, TONE_START, 0);
    } else if (call.phase == PREPARING && (page == TALKING || page == VOLUME)) {
        change(CONNECTING, "LINK LOST");
    } else if (call.phase == IDLE && want_call && call.reason) {
        retry_at = now;
        retry = true;
        notice = "RETRY SOON";
        ic_debug(18, call.culprit, known, RETRY_MS, 0);
    }
    if (call.phase == ENDING) {
        if (call.reason && !strcmp(call.reason, "NO DATA") && s->ready[0] != s->ready[1])
            call.culprit = s->ready[0] ? 1 : 0;
        audio_stop();
    }
    if (cmd.op == WAIT) return;
    ic_debug(8, cmd.op, cmd.side, call.phase, call.mode);
    uint8_t *peer = settings.addr[cmd.side];
    esp_err_t result = ESP_FAIL;
    switch (cmd.op) {
    case CONNECT: result = esp_hf_ag_slc_connect(peer); break;
    case AUDIO:
        if (call.mode != CALL || speaker(peer, settings.volume[cmd.side]))
            result = esp_hf_ag_audio_connect(peer);
        break;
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

static const char *status(int i, const Snapshot *s)
{
    if (page == CONNECTING && call.reason && call.culprit == i) return call.reason;
    switch (call.link[i]) {
    case DOWN: return "DOWN";
    case DIALING: return "DIALING";
    case SLC: return "SLC";
    case OPENING: return "MSBC WAIT";
    case WIDE: return s->ready[i] ? "MSBC OK" : "MSBC WAIT";
    case CLOSING: return "CLOSING";
    }
    return "ERROR";
}

static void render(const Snapshot *s, uint32_t now)
{
    Panel p = {.page = page, .notice = notice, .asleep = asleep, .confirm = confirm,
               .action = page == TALKING ? talking[action] : actions[action],
               .slot = slot, .found = found, .pick = pick};
    for (int i = 0; i < SIDES; ++i) {
        if (known & (1u << i)) memcpy(p.name[i], settings.name[i], sizeof p.name[i]);
        p.status[i] = status(i, s);
        p.volume[i] = settings.volume[i];
    }
    if (page == VOLUME) p.seconds = (VOLUME_MS - (now - activity) + 999) / 1000;
    if (page == MENU && call.mode != CALL && (call.phase == ACTIVE || call.phase == PREPARING)) {
        p.checking = true;
        p.action = tests[call.mode];
    }
    if ((page == PICK || page == PAIRING) && pick < found) {
        memcpy(p.candidate, candidates[pick].name, sizeof p.candidate);
        p.rssi = candidates[pick].rssi;
        p.hfp = candidates[pick].hfp;
        p.checking = job == CHECK_MSBC || job == CHECK_DATA;
    }
    // Names are snapshots. Only immutable labels are compared by address.
    static Panel previous;
    if (!memcmp(&previous, &p, sizeof p)) return;
    memcpy(&previous, &p, sizeof p);
    display(&p);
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
// No registration or human audio start command is accepted on the wire.
static void probe(uint32_t now)
{
    static char buf[4];
    static unsigned used;
    char ch;
    while (read(STDIN_FILENO, &ch, 1) == 1) {
        if (ch != '\n') {
            if (used < sizeof buf) buf[used++] = ch;
            continue;
        }
        bool valid = used == 3 && buf[0] == 'I' && buf[1] == 'C';
        used = 0;
        if (!valid) continue;
        char cmd = buf[2];
        if (cmd == '?') {
            unsigned item = action;
            if (call.phase != IDLE && call.mode != CALL)
                item = call.mode == TEST_PATH ? TEST_AB : call.mode;
            printf("PROBE %u %u %u %u %d\n", page, known, call.phase, item, count);
        }
        if (cmd == 'O' && page == OFF) start_radio(false);
        if (cmd == 'X' && page != OFF) power_off();
        if (cmd == 'E' && (want_call || (page == MENU && call.phase != IDLE))) stop_call(now);
        if (job != NONE) continue;
        if ((cmd == 'L' || cmd == 'M') && ((page == MENU && call.phase == IDLE) ||
            (call.phase == ACTIVE && (call.mode == TEST_PATH || call.mode == CALL)))) {
            int i = cmd == 'M';
            if (call.link[i] == SLC || call.link[i] == WIDE)
                esp_hf_ag_slc_disconnect(settings.addr[i]);
        }
        if (page == MENU && call.phase == IDLE && !want_call) {
            if (cmd == 'A') start_mode(TEST_A, now);
            if (cmd == 'B') start_mode(TEST_B, now);
            if (cmd == 'D') start_mode(TEST_AB, now);
            if (cmd == 'S') start_mode(TEST_PATH, now);
        }
    }
}
#endif

static void boot_radio(int reason)
{
#ifdef CONFIG_INTERCOM_LAB
    bool automatic = false;
#else
    // A software restart or fault must never resume microphone forwarding.
    bool automatic = reason == ESP_RST_POWERON;
#endif
    printf("%s %s reset=%d\n", BUILD_NAME, automatic ? "AUTO" : "OFF", reason);
    if (settings_load(&settings) != ESP_OK) {
        change(ERROR_PAGE, "NVS ERROR");
        return;
    }
    for (int i = 0; i < SIDES; ++i)
        if (present(settings.addr[i])) known |= 1u << i;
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
        render(&s, now);
        panel_us += (unsigned)(esp_timer_get_time() - start);
        report(now, &s);
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
