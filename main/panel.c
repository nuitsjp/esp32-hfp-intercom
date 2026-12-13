#include "panel.h"
#include <stdio.h>
#include <string.h>

static bool empty(const uint8_t addr[6])
{
    static const uint8_t zero[6];
    return memcmp(addr, zero, 6) == 0;
}

static void finish(panel_t *p, const char *message, bool error)
{
    p->busy = READY;
    p->message = message;
    p->alert = error;
}

static void connect_peer(int side, const uint8_t a[6])
{
    char cmd[32];
    snprintf(cmd, sizeof(cmd), "connect %c %02x:%02x:%02x:%02x:%02x:%02x",
             'A'+side, a[0], a[1], a[2], a[3], a[4], a[5]);
    gateway_command(cmd);
}

// Bluedroid opens a single new control or audio link at a time.
// Advance only after the previous side has reported success.
static void advance(panel_t *p, uint32_t now)
{
    p->since = now;
    p->page = HOME;
    p->message = NULL;
    p->alert = false;
    if (p->busy == LINKING) {
        for (int i = 0; i < 2; ++i) {
            if (gateway_state(i) == IDLE && empty(p->saved[i])) {
                p->item = i;
                p->page = SETUP;
                finish(p, i ? "NEED B" : "NEED A", false);
                return;
            }
        }
    }
    for (int i = 0; i < 2; ++i) {
        enum link_state state = gateway_state(i);
        p->side = i;
        if (p->busy == LINKING && state == IDLE) {
            // Paging a missing device timed out with the other eSCO active.
            // Keep its HFP connection and wait for audio to close first.
            if (gateway_state(1-i) == AUDIO) {
                p->busy = CLOSE_FOR_LINK;
                p->side = 1-i;
                gateway_command(i ? "stop A" : "stop B");
                return;
            }
            connect_peer(i, p->saved[i]);
            return;
        }
        if (p->busy == TALK && state == HFP) {
            gateway_command(i ? "start B" : "start A");
            return;
        }
        if (p->busy == END_CALL && state == AUDIO) {
            gateway_command(i ? "stop B" : "stop A");
            return;
        }
    }
    finish(p, NULL, false);
}

void panel_power(panel_t *p, uint32_t now, bool setup, bool link)
{
    if (p->online) return;
    if (!board_start(p->saved)) {
        finish(p, "START FAIL", true);
        return;
    }
    p->online = true;
    p->page = setup ? SETUP : HOME;
    p->busy = BOOT;
    p->link_on_ready = link;
    p->since = now;
}

void panel_save(panel_t *p, int side)
{
    const uint8_t *addr = p->connected[side];
    if (gateway_state(side) == IDLE || empty(addr) || !memcmp(addr, p->saved[1-side], 6) ||
        (!empty(p->saved[side]) && memcmp(p->saved[side], addr, 6))) {
        finish(p, "SLOT BUSY", true);
    } else if (!board_assign(side, addr)) {
        finish(p, "SAVE FAILED", true);
    } else {
        memcpy(p->saved[side], addr, 6);
        finish(p, side ? "B SAVED" : "A SAVED", false);
    }
}

static void candidate(panel_t *p, const gateway_notice_t *event)
{
    int i = 0;
    while (i < p->count && memcmp(p->candidates[i].address, event->address, 6)) ++i;
    if (i == sizeof(p->candidates) / sizeof(p->candidates[0])) return;
    candidate_t *c = &p->candidates[i];
    if (i == p->count) {
        ++p->count;
        memcpy(c->address, event->address, 6);
        memset(c->name, 0, sizeof(c->name));
    }
    if (event->name[0]) memcpy(c->name, event->name, sizeof(c->name));
}

void panel_event(panel_t *p, const gateway_notice_t *event, uint32_t now)
{
    const int i = event->side;
    switch (event->event) {
    case GW_READY:
        if (p->busy == BOOT) {
            finish(p, NULL, false);
            if (p->link_on_ready) {
                p->busy = LINKING;
                advance(p, now);
            }
        }
        break;
    case GW_FOUND:
        if (p->busy == SCANNING) candidate(p, event);
        break;
    case GW_SCANNED:
        if (p->busy == SCANNING) {
            p->cursor = 0;
            p->page = p->count ? PICK : SETUP;
            finish(p, p->count ? NULL : "NOT FOUND", !p->count);
        }
        break;
    case GW_LINK:
        memcpy(p->connected[i], event->address, 6);
        if (p->busy == PAIRING && p->side == i) {
            p->page = HOME;
            if (memcmp(p->candidates[p->cursor].address, event->address, 6)) {
                finish(p, "PAIR ERROR", true);
                break;
            }
            panel_save(p, i);
            if (!p->alert && empty(p->saved[1-i])) {
                p->page = SETUP;
                p->item = 1-i;
            }
        } else if (p->busy == LINKING && p->side == i) advance(p, now);
        else if (p->busy == READY) finish(p, NULL, false);
        break;
    case GW_LOST:
        memset(p->connected[i], 0, 6);
        // Do not abandon an in-flight request on the other slot.
        if (p->busy == LINKING && p->side != i) break;
        if (p->page == HOME || (p->busy == PAIRING && p->side == i)) {
            p->page = HOME;
            finish(p, i ? "B LOST" : "A LOST", true);
        }
        break;
    case GW_AUDIO:
        if (p->busy == TALK && p->side == i) advance(p, now);
        else if (p->busy == READY) finish(p, NULL, false);
        break;
    case GW_STOPPED:
        if (p->busy == CLOSE_FOR_LINK && p->side == i) {
            p->busy = LINKING;
            advance(p, now);
        } else if (p->busy == END_CALL && p->side == i) advance(p, now);
        else if (p->busy == TALK) finish(p, "AUDIO FAIL", true);
        else if (p->busy == READY && p->page == HOME && gateway_state(i) == HFP)
            finish(p, i ? "B ENDED" : "A ENDED", true);
        break;
    case GW_REMOVED:
    case GW_REMOVE_FAILED:
        if (p->busy == REMOVING && !memcmp(event->address, p->saved[p->side], 6)) {
            p->page = SETUP;
            if (event->event == GW_REMOVED && board_assign(p->side, NULL)) {
                memset(p->saved[p->side], 0, 6);
                finish(p, "REMOVED", false);
            } else finish(p, "ERASE FAIL", true);
        }
        break;
    case GW_ERROR:
        if (p->busy == PAIRING) p->page = HOME;
        finish(p, "LINK ERROR", true);
        break;
    }
}

void panel_timeout(panel_t *p, uint32_t now)
{
    if (p->busy == READY || now - p->since < 20000) return;
    if (p->busy == LINKING || p->busy == PAIRING)
        gateway_command(p->side ? "disconnect B" : "disconnect A");
    p->page = HOME;
    finish(p, "TIMEOUT", true);
}

void panel_key(panel_t *p, enum button key, uint32_t now)
{
    if (!p->online) {
        if (key == HOLD_LEFT || key == HOLD_RIGHT)
            panel_power(p, now, key == HOLD_RIGHT, key == HOLD_LEFT);
        return;
    }
    if (p->busy != READY) return;
    p->message = NULL;
    p->alert = false;
    p->since = now;
    switch (p->page) {
    case HOME:
        if (key == HOLD_RIGHT) {
            board_reset();
        } else if (key == KEY_RIGHT && gateway_state(0) == IDLE && gateway_state(1) == IDLE) {
            p->page = SETUP;
            p->item = 0;
        } else if (key == KEY_LEFT) {
            enum link_state a = gateway_state(0), b = gateway_state(1);
            if (a == IDLE || b == IDLE) p->busy = LINKING;
            else if (a == AUDIO && b == AUDIO) p->busy = END_CALL;
            else p->busy = TALK;
            advance(p, now);
        }
        break;
    case SETUP:
        if (key == KEY_LEFT) p->item = (p->item + 1) % 3;
        if (key != KEY_RIGHT) break;
        if (p->item == 2) {
            p->page = HOME;
            break;
        }
        p->side = p->item;
        if (gateway_state(p->side) != IDLE) finish(p, "IN USE", true);
        else if (!empty(p->saved[p->side])) p->page = FORGET;
        else {
            p->count = 0;
            p->busy = SCANNING;
            gateway_command("scan");
        }
        break;
    case PICK:
        if (key == KEY_LEFT) p->cursor = (p->cursor + 1) % (p->count + 1);
        if (key == KEY_RIGHT) {
            if (p->cursor == p->count) p->page = SETUP;
            else if (!memcmp(p->candidates[p->cursor].address, p->saved[1-p->side], 6))
                finish(p, "DUPLICATE", true);
            else p->page = CONFIRM;
        }
        break;
    case CONFIRM:
        if (key == KEY_LEFT) p->page = PICK;
        if (key == HOLD_RIGHT) {
            p->busy = PAIRING;
            connect_peer(p->side, p->candidates[p->cursor].address);
        }
        break;
    case FORGET:
        if (key == KEY_LEFT) p->page = SETUP;
        if (key == HOLD_RIGHT) {
            if (board_remove(p->saved[p->side])) p->busy = REMOVING;
            else finish(p, "ERASE FAIL", true);
        }
        break;
    }
}

static const char *label(const panel_t *p, int side)
{
    switch (gateway_state(side)) {
    case AUDIO: return "AUDIO";
    case HFP: return "HFP";
    default: return empty(p->saved[side]) ? "IDLE" : "SAVED";
    }
}

static void address_lines(screen_t *s, const uint8_t a[6])
{
    snprintf(s->detail, sizeof(s->detail), "%02X:%02X:%02X", a[0], a[1], a[2]);
    snprintf(s->hint, sizeof(s->hint), "%02X:%02X:%02X", a[3], a[4], a[5]);
}

void panel_screen(const panel_t *p, screen_t *s)
{
    memset(s, 0, sizeof(*s));
    int side = p->side;
    enum link_state a = gateway_state(0), b = gateway_state(1);
    s->alert = p->alert;
    strcpy(s->title, "INTERCOM");
    strcpy(s->info, p->online ? "RADIO ON" : "RADIO OFF");
    snprintf(s->upper, sizeof(s->upper), "A %s", label(p, 0));
    snprintf(s->lower, sizeof(s->lower), "B %s", label(p, 1));
    if (p->busy != READY) {
        static const char *const work[] = {
            "", "BOOT", "CONNECT", "OPEN", "CLOSE", "SEARCH", "PAIR", "REMOVE", "CLOSE"
        };
        if (p->busy == BOOT) strcpy(s->detail, "STARTING");
        else snprintf(s->detail, sizeof(s->detail), "%s %c", work[p->busy], 'A'+side);
        strcpy(s->hint, "PLEASE WAIT");
    } else if (!p->online) {
        strcpy(s->detail, p->message ? p->message : "TEST OK");
        strcpy(s->hint, "HOLD 2 SEC");
        strcpy(s->left, "LINK");
        strcpy(s->right, "SET");
    } else if (p->page == HOME) {
        bool linked = a != IDLE && b != IDLE;
        s->live = a == AUDIO && b == AUDIO;
        const char *state = s->live ? "TALKING" : linked ? "READY" : "NEED LINK";
        strcpy(s->detail, p->message ? p->message : state);
        strcpy(s->left, s->live ? "END" : linked ? "TALK" : "LINK");
        if (a == IDLE && b == IDLE) {
            strcpy(s->right, "SET");
            strcpy(s->hint, "HOLD R OFF");
        } else {
            strcpy(s->right, "OFF");
            strcpy(s->hint, "HOLD R 2S");
        }
    } else if (p->page == SETUP) {
        strcpy(s->title, "SETUP");
        strcpy(s->left, "NEXT");
        if (p->item == 2) {
            strcpy(s->detail, "BACK");
            strcpy(s->right, "OK");
        } else {
            bool add = empty(p->saved[p->item]);
            snprintf(s->detail, sizeof(s->detail), "SLOT %c", 'A'+p->item);
            strcpy(s->right, add ? "SCAN" : "CLEAR");
        }
        if (p->message) strcpy(s->hint, p->message);
    } else if (p->page == FORGET) {
        snprintf(s->title, sizeof(s->title), "REMOVE %c?", 'A'+side);
        strcpy(s->info, p->message ? p->message : "HOLD R 2S");
        strcpy(s->upper, "CLEAR");
        strcpy(s->lower, "PAIRING");
        address_lines(s, p->saved[side]);
        strcpy(s->left, "BACK");
        strcpy(s->right, "CLEAR");
        s->alert = true;
    } else {
        bool confirm = p->page == CONFIRM;
        snprintf(s->title, sizeof(s->title), "%s %c", confirm ? "PAIR" : "SELECT", 'A'+side);
        strcpy(s->left, confirm ? "BACK" : "NEXT");
        strcpy(s->right, confirm ? "PAIR" : "OK");
        if (p->cursor == p->count) {
            strcpy(s->detail, "BACK");
            return;
        }
        const candidate_t *c = &p->candidates[p->cursor];
        if (confirm) strcpy(s->info, "HOLD R 2S");
        else if (p->message) strcpy(s->info, p->message);
        else snprintf(s->info, sizeof(s->info), "%u OF %u", (uint8_t)(p->cursor+1), (uint8_t)p->count);
        snprintf(s->upper, sizeof(s->upper), "%.11s", c->name[0] ? c->name : "NO NAME");
        snprintf(s->lower, sizeof(s->lower), "%.11s", c->name+11);
        address_lines(s, c->address);
    }
}
