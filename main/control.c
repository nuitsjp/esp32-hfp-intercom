#include "control.h"
#include <string.h>

int model(const uint8_t *name, unsigned length)
{
    int found = -1;
    if (!name) return -1;
    for (unsigned i = 0; i + 4 <= length && name[i]; i++) {
        if (memcmp(name + i, "BTR", 3)) continue;
        if (i + 4 < length && name[i+4] >= '0' && name[i+4] <= '9') continue;
        int id = name[i+3] == '5' ? 0 : name[i+3] == '7' ? 1 : -1;
        if (id < 0) continue;
        if (found != -1 && id != found) return -1;
        found = id;
    }
    return found;
}

unsigned targets(Mode mode)
{
    return mode == TEST_A ? 1 : mode == TEST_B ? 2 : 3;
}

bool begin(Control *c, Mode mode, unsigned known, uint32_t now)
{
    if (c->phase != IDLE || (known & targets(mode)) != targets(mode)) return false;
    c->phase = PREPARING;
    c->mode = mode;
    c->since = now;
    c->reason = NULL;
    c->culprit = -1;
    return true;
}

void finish(Control *c, int side, const char *reason, uint32_t now)
{
    if (c->phase == ENDING || c->phase == FAULT) return;
    c->phase = ENDING;
    c->since = now;
    c->reason = reason;
    c->culprit = side;
}

void control_link(Control *c, int side, bool connected, uint32_t now)
{
    if (connected) {
        if (c->link[side] == DIALING) c->link[side] = SLC;
    } else {
        c->link[side] = DOWN;
        c->pending[side] = false;
        if ((c->phase == PREPARING || c->phase == ACTIVE) && (targets(c->mode) & (1u << side)))
            finish(c, side, "CTRL LOST", now);
    }
}

void audio_link(Control *c, int side, bool wide, bool closed, uint32_t now)
{
    if (c->link[side] == DOWN) return;
    if (closed) {
        if (c->link[side] < OPENING) return;
        const char *why = c->link[side] == OPENING ? "NO MSBC" : "LINK LOST";
        c->link[side] = SLC;
        c->pending[side] = false;
        finish(c, side, why, now);
    } else if (!wide || c->link[side] != OPENING || c->phase != PREPARING) {
        c->link[side] = WIDE;
        c->pending[side] = false;
        finish(c, side, wide ? "BAD LINK" : "NO MSBC", now);
    } else {
        c->link[side] = WIDE;
        c->since = now;
    }
}

Command advance(Control *c, bool flowing, uint32_t now)
{
    Command wait = {WAIT, -1};
    if (c->phase == ACTIVE && !flowing) {
        // A stalled stream has already discarded both queues. Recheck both live links.
        c->phase = PREPARING;
        c->since = now;
    }
    if (c->phase == PREPARING) {
        // Serial openings keep the SDK control queue and eSCO setup unambiguous.
        for (int pass = 0; pass < 2; pass++) {
            for (int i = 0; i < SIDES; i++) {
                if (!(targets(c->mode) & (1u << i))) continue;
                Link l = c->link[i];
                if (l == DIALING || l == OPENING) {
                    if (now - c->since >= (l == DIALING ? 30000u : 15000u))
                        finish(c, i, l == DIALING ? "CTRL TIME" : "MSBC TIME", now);
                    return wait;
                }
                if (l == DOWN || (pass && l == SLC)) {
                    c->link[i] = l == DOWN ? DIALING : OPENING;
                    c->since = now;
                    return (Command){l == DOWN ? CONNECT : AUDIO, i};
                }
            }
        }
        if (flowing) c->phase = ACTIVE;
        else if (now - c->since >= 5000) finish(c, -1, "NO DATA", now);
    }
    // A timeout blocks new starts, but the last SDK close may still arrive.
    if (c->phase == ENDING || c->phase == FAULT) {
        bool busy = false;
        for (int i = 0; i < SIDES; i++) {
            Link l = c->link[i];
            bool release = i == 0 && c->release_first && l == SLC;
            if (l == DOWN || (l == SLC && !release)) continue;
            busy = true;
            if (!c->pending[i]) {
                c->pending[i] = true;
                c->link[i] = CLOSING;
                if (release) c->release_first = false;
                return (Command){(l == DIALING || release) ? DROP : HANGUP, i};
            }
        }
        if (!busy) {
            c->release_first = false;
            c->phase = IDLE;
        } else if (now - c->since > 30000u) {
            // A lost peer can take the SDK's 20 s supervision interval to close.
            // Also allow any outstanding service search to complete after cancel.
            c->phase = FAULT;
            c->reason = "STOP TIME";
        }
    }
    return wait;
}
