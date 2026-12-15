#include "relay.h"
#include "silence.h"
#ifdef CONFIG_INTERCOM_PROBE
#include "vectors.h"
_Static_assert(sizeof vectors == 32 * BODY, "generated path test bodies");
#endif
#include <string.h>

_Static_assert(sizeof silence == BODY, "SDK zero frame");
_Static_assert(FRAME == 2 * HALF && FRAME == 2 + BODY + 1, "transport size");

static bool body_prefix(const uint8_t *b)
{
    return b[0] == 0xad && !b[1] && !b[2];
}

// Same coverage as the SDK mSBC packer. Payload integrity also needs controller status.
bool valid_body(const uint8_t *b)
{
    if (!body_prefix(b)) return false;
    uint8_t crc = 0x0f;
    for (int i = 1; i < 8; ++i) {
        if (i == 3) continue;
        crc ^= b[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = (uint8_t)((crc << 1) ^ (crc & 128 ? 0x1d : 0));
    }
    return b[3] == crc;
}

static uint8_t header(unsigned seq)
{
    return 8 | (seq & 1 ? 0x30 : 0) | (seq & 2 ? 0xc0 : 0);
}

static bool framed(const uint8_t *p)
{
    if (p[0] != 1) return false;
    for (int i = 0; i < 4; i++)
        if (p[1] == header(i)) return true;
    return false;
}

#ifdef CONFIG_INTERCOM_PROBE
// The SDK mSBC packer places eight 4-bit scales after the CRC.
// Keep aggregate counts only. These bits never control speech forwarding.
static unsigned scale_bits(const uint8_t *body)
{
    return body[4] | body[5] | body[6] | body[7];
}

// Look only at rejected 60-byte packets with good controller status and length.
// Report counts, never payload bytes. A shifted prefix is not a playable frame.
static void diagnose_frame(Counts *c, const uint8_t *p)
{
    if (!framed(p)) ++c->header_bad;
    else if (!body_prefix(p + 2)) ++c->prefix_bad;
    else ++c->crc_bad;
    if (!memcmp(p, p + 1, FRAME - 1)) ++c->uniform;
    // Two transport bytes and the eight bytes inspected by valid_body must fit.
    for (unsigned offset = 1; offset + 10 <= FRAME; ++offset) {
        if (framed(p + offset) && valid_body(p + offset + 2)) {
            ++c->shifted;
            c->shift_offset = offset;
            break;
        }
    }
}
#endif

static void flush(Relay *r)
{
    ++r->epoch;
    r->live = false;
    for (int i = 0; i < SIDES; ++i) {
        Stream *s = &r->side[i];
        s->c.drop += s->used;
        s->used = s->head = 0;
        s->tone = NULL;
        s->remaining = 0;
        s->before_gate = s->c.tx;
        s->ack = s->good = s->second = s->tx_second = s->sending = s->forwarded = false;
        memset(s->q, 0, sizeof s->q);
        memset(s->wire, 0, FRAME);
        memset(s->split, 0, HALF);
    }
}

// Keep the eSCO clocks for a final notification, never buffered speech.
void relay_mute(Relay *r)
{
    r->bridge = false;
    flush(r);
}

void relay_reset(Relay *r, bool bridge)
{
    uint32_t next = r->epoch + 1;
    *r = (Relay){.bridge = bridge, .epoch = next};
    for (int i = 0; i < SIDES; i++) {
        r->side[i].handle = NO_HANDLE;
        r->side[i].c.role = -1;
    }
}

bool relay_open(Relay *r, int side, uint16_t handle, uint32_t now)
{
    if (side < 0 || side >= SIDES || handle == NO_HANDLE ||
        r->side[side].up || r->side[1-side].handle == handle) return false;
    flush(r);
    r->side[side] = (Stream){.up = true, .handle = handle, .last_rx = now,
        .last_done = now, .last_good = now, .c.role = -1};
    return true;
}

void relay_close(Relay *r, int side)
{
    if (!r->side[side].up) return;
    flush(r);
    r->side[side].up = false;
    r->side[side].handle = NO_HANDLE;
    r->side[side].c.role = -1;
}

void relay_tick(Relay *r, uint32_t now)
{
    for (int i = 0; i < SIDES; i++) {
        Stream *s = &r->side[i];
        if (!s->up) continue;
        uint32_t gap = now - s->last_good;
        if (s->c.valid && gap > s->c.gap_ms) s->c.gap_ms = gap;
        if (s->abnormal && now - s->bad_since > s->c.bad_ms)
            s->c.bad_ms = now - s->bad_since;
        if ((s->good && gap >= STALL_MS) ||
            (s->ack && now - s->last_done >= STALL_MS) ||
            ((s->second || s->tx_second) && now - s->last_rx >= AGE_MS)) flush(r);
    }
}

static void pop(Stream *s)
{
    memset(&s->q[s->head], 0, sizeof(Frame));
    s->head = (s->head + 1) % DEPTH;
    --s->used;
}

static void enqueue(Stream *s, const uint8_t *body, uint32_t now)
{
    if (s->used == DEPTH) {
        pop(s);
        ++s->c.drop;
    }
    Frame *f = &s->q[(s->head + s->used++) % DEPTH];
    f->at = now;
    memcpy(f->body, body, BODY);
}

static void playout(Stream *dst, Stream *src, bool live, uint32_t now)
{
    while (src->used && now - src->q[src->head].at >= AGE_MS) {
        pop(src);
        ++src->c.drop;
    }
    dst->wire[0] = 1;
    dst->wire[1] = header(dst->seq++);
    dst->wire[FRAME - 1] = 0;
    dst->forwarded = live && src->used && !dst->remaining;
    if (dst->forwarded) {
        Frame *f = &src->q[src->head];
        uint32_t age = now - f->at;
        if (age > dst->c.max_age) dst->c.max_age = age;
        memcpy(dst->wire + 2, f->body, BODY);
        pop(src);
    } else {
        if (live) ++dst->c.empty;
        if (dst->remaining) {
            // A notification takes the place of these frames. Never replay
            // the displaced voice after the notification or delay the peer.
            if (src->used) {
                pop(src);
                ++src->c.drop;
            }
            memcpy(dst->wire + 2, *dst->tone++, BODY);
            --dst->remaining;
        } else {
            memcpy(dst->wire + 2, silence, BODY);
        }
    }
    dst->sending = true;
}

static void damaged(Stream *s, uint32_t now)
{
    ++s->c.bad;
    if (s->c.valid && !s->abnormal) {
        s->abnormal = true;
        s->bad_since = now;
    }
}

int relay_packet(Relay *r, int side, uint16_t handle, int role, unsigned size,
                 const uint8_t *packet, unsigned len, bool bad, uint32_t now, uint8_t *out)
{
    if (side < 0 || side >= SIDES) return 0;
    Stream *s = &r->side[side], *peer = &r->side[1-side];
    if (!s->up || s->handle != handle) return 0;
    relay_tick(r, now);
    ++s->c.rx;
    s->last_rx = now;
    s->c.role = role;
    bool wrong_size = (size != HALF && size != FRAME) || (s->c.size && s->c.size != size);
#ifdef CONFIG_INTERCOM_PROBE
    // Count the first failed check only. The remaining bad packets failed framing or body checks.
    if (bad) ++s->c.status_bad;
    else if (wrong_size || len != size || !packet) ++s->c.length_bad;
#endif
    if (wrong_size) {
        damaged(s, now);
        flush(r);
        return 0;
    }
    s->c.size = size;
    bad = bad || len != size || !packet;
    bool tail = size == HALF && s->second;
    // A lost half may have no HCI event. A new header and valid protected prefix
    // take precedence over joining two first halves. TX still owes its own tail.
    if (tail && !bad && framed(packet) && valid_body(packet + 2)) {
        ++s->c.drop;
        tail = false;
    }
    bool tx_tail = size == HALF && s->tx_second;
    if (!tx_tail) {
        playout(s, peer, r->live, now);
#ifdef CONFIG_INTERCOM_PROBE
        // Verify the opposite stream's oldest undelivered test body at the wire boundary.
        if (r->test_path) {
            unsigned ordinal = peer->c.valid - peer->used;
            const uint8_t *want = s->forwarded ?
                vectors[16 * (1-side) + ((r->epoch + ordinal) % 16)] : silence;
            if (memcmp(s->wire + 2, want, BODY)) {
                r->mismatch = true;
                relay_close(r, side);
                return 0;
            }
        }
#endif
    }
    memcpy(out, s->wire + (tx_tail ? HALF : 0), size);
    s->tx_second = size == HALF && !tx_tail;
    if (!tail) {
        s->eligible = r->live;
        s->damaged = bad || !framed(packet);
    }
    if (size == HALF) {
        s->second = !tail;
        if (!tail) {
            if (!s->damaged) memcpy(s->split, packet, HALF);
            if (s->damaged) damaged(s, now);
            return size;
        }
    }
    uint8_t frame[FRAME];
    if (tail && !bad && !s->damaged) {
        memcpy(frame, s->split, HALF);
        memcpy(frame + HALF, packet, HALF);
        packet = frame;
    }
    if (bad || s->damaged || !valid_body(packet + 2)) {
#ifdef CONFIG_INTERCOM_PROBE
        if (size == FRAME && !bad) diagnose_frame(&s->c, packet);
#endif
        if (bad || !tail || !s->damaged) damaged(s, now);
    } else {
        if (!s->c.valid) s->c.startup_ms = now - s->last_good;
        s->abnormal = false;
        ++s->c.valid;
        s->good = true;
        s->last_good = now;
        if (r->live && s->eligible) {
            const uint8_t *body = packet + 2;
#ifdef CONFIG_INTERCOM_PROBE
            if (!r->test_path) {
                unsigned bits = scale_bits(body);
                if (!bits) ++s->c.rx_scale_zero;
                if (bits & 0x88) ++s->c.rx_scale_high;
            }
            // Replace only validated test inputs. No microphone data enters the test pipe.
            if (r->test_path) body = vectors[16 * side + ((r->epoch + s->c.valid) % 16)];
#endif
            enqueue(s, body, now);
        }
    }
    if (r->bridge && s->good && peer->good && s->ack && peer->ack)
        r->live = true;
    return size;
}

void relay_sent(Relay *r, uint16_t handle, bool accepted)
{
    for (int i = 0; i < SIDES; ++i) {
        Stream *s = &r->side[i];
        if (!s->up || s->handle != handle) continue;
        if (accepted) {
            ++s->c.tx;
            if (s->sending && s->forwarded && !s->tx_second) {
                ++s->c.relay;
#ifdef CONFIG_INTERCOM_PROBE
                if (!r->test_path && (scale_bits(s->wire + 2) & 0x88)) ++s->c.tx_scale_high;
#endif
            }
        } else {
            ++s->c.fail;
            s->sending = s->tx_second = false;
        }
        // playout consumed the frame at its first byte. The stop path must
        // wait until the transport has also submitted the final 30-byte tail.
        if (s->tone && !s->remaining && !s->tx_second) s->tone = NULL;
    }
}

void relay_completed(Relay *r, uint16_t handle, unsigned count, uint32_t now)
{
    for (int i = 0; i < SIDES; ++i) {
        Stream *s = &r->side[i];
        if (s->up && s->handle == handle && count && count <= s->c.tx - s->c.done) {
            s->c.done += count;
            s->ack = s->c.done > s->before_gate &&
                     s->c.done - s->before_gate >= (s->c.size == HALF ? 2u : 1u);
            s->last_done = now;
        }
    }
}
