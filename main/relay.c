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
    // Polynomial 0x1d, eight bits per step. The two verified zero bytes
    // advance the initial 0x0f to 0xa3. Byte 3 is the transmitted CRC.
    static const uint8_t step[256] = {
        0x00,0x1d,0x3a,0x27,0x74,0x69,0x4e,0x53,0xe8,0xf5,0xd2,0xcf,0x9c,0x81,0xa6,0xbb,
        0xcd,0xd0,0xf7,0xea,0xb9,0xa4,0x83,0x9e,0x25,0x38,0x1f,0x02,0x51,0x4c,0x6b,0x76,
        0x87,0x9a,0xbd,0xa0,0xf3,0xee,0xc9,0xd4,0x6f,0x72,0x55,0x48,0x1b,0x06,0x21,0x3c,
        0x4a,0x57,0x70,0x6d,0x3e,0x23,0x04,0x19,0xa2,0xbf,0x98,0x85,0xd6,0xcb,0xec,0xf1,
        0x13,0x0e,0x29,0x34,0x67,0x7a,0x5d,0x40,0xfb,0xe6,0xc1,0xdc,0x8f,0x92,0xb5,0xa8,
        0xde,0xc3,0xe4,0xf9,0xaa,0xb7,0x90,0x8d,0x36,0x2b,0x0c,0x11,0x42,0x5f,0x78,0x65,
        0x94,0x89,0xae,0xb3,0xe0,0xfd,0xda,0xc7,0x7c,0x61,0x46,0x5b,0x08,0x15,0x32,0x2f,
        0x59,0x44,0x63,0x7e,0x2d,0x30,0x17,0x0a,0xb1,0xac,0x8b,0x96,0xc5,0xd8,0xff,0xe2,
        0x26,0x3b,0x1c,0x01,0x52,0x4f,0x68,0x75,0xce,0xd3,0xf4,0xe9,0xba,0xa7,0x80,0x9d,
        0xeb,0xf6,0xd1,0xcc,0x9f,0x82,0xa5,0xb8,0x03,0x1e,0x39,0x24,0x77,0x6a,0x4d,0x50,
        0xa1,0xbc,0x9b,0x86,0xd5,0xc8,0xef,0xf2,0x49,0x54,0x73,0x6e,0x3d,0x20,0x07,0x1a,
        0x6c,0x71,0x56,0x4b,0x18,0x05,0x22,0x3f,0x84,0x99,0xbe,0xa3,0xf0,0xed,0xca,0xd7,
        0x35,0x28,0x0f,0x12,0x41,0x5c,0x7b,0x66,0xdd,0xc0,0xe7,0xfa,0xa9,0xb4,0x93,0x8e,
        0xf8,0xe5,0xc2,0xdf,0x8c,0x91,0xb6,0xab,0x10,0x0d,0x2a,0x37,0x64,0x79,0x5e,0x43,
        0xb2,0xaf,0x88,0x95,0xc6,0xdb,0xfc,0xe1,0x5a,0x47,0x60,0x7d,0x2e,0x33,0x14,0x09,
        0x7f,0x62,0x45,0x58,0x0b,0x16,0x31,0x2c,0x97,0x8a,0xad,0xb0,0xe3,0xfe,0xd9,0xc4,
    };
    uint8_t crc = 0xa3;
    for (int i = 4; i < 8; ++i) crc = step[crc ^ b[i]];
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
        s->ack = s->good = s->second = s->tx_second = s->forwarded = false;
        memset(s->q, 0, sizeof s->q);
        memset(s->tail, 0, HALF);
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

static void enqueue(Stream *s, const uint8_t *body, const uint8_t *tail, uint32_t now)
{
    if (s->used == DEPTH) {
        pop(s);
        ++s->c.drop;
    }
    Frame *f = &s->q[(s->head + s->used++) % DEPTH];
    f->at = now;
    if (tail) {
        memcpy(f->body, body, HALF-2);
        memcpy(f->body + HALF-2, tail, HALF-1);
    } else memcpy(f->body, body, BODY);
}

static void playout(Stream *dst, Stream *src, bool live, uint32_t now, uint8_t *out)
{
    while (src->used && now - src->q[src->head].at >= AGE_MS) {
        pop(src);
        ++src->c.drop;
    }
    out[0] = 1;
    out[1] = header(dst->seq++);
    const uint8_t *body;
    dst->forwarded = live && src->used && !dst->remaining;
    if (dst->forwarded) {
        Frame *f = &src->q[src->head];
        uint32_t age = now - f->at;
        if (age > dst->c.max_age) dst->c.max_age = age;
        body = f->body;
    } else {
        if (live) ++dst->c.empty;
        if (dst->remaining) {
            // A notification takes the place of these frames. Never replay
            // the displaced voice after the notification or delay the peer.
            if (src->used) {
                pop(src);
                ++src->c.drop;
            }
            body = *dst->tone++;
            --dst->remaining;
        } else {
            body = silence;
        }
    }
    if (dst->c.size == FRAME) {
        memcpy(out + 2, body, BODY);
        out[FRAME-1] = 0;
    } else {
        memcpy(out + 2, body, HALF-2);
        memcpy(dst->tail, body + HALF-2, HALF-1);
        dst->tail[HALF-1] = 0;
    }
#ifdef CONFIG_INTERCOM_PROBE
    dst->high_scale = (scale_bits(body) & 0x88) != 0;
#endif
    if (dst->forwarded) pop(src);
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
    if (tx_tail) {
        memcpy(out, s->tail, HALF);
    } else {
        playout(s, peer, r->live, now, out);
#ifdef CONFIG_INTERCOM_PROBE
        // Verify the opposite stream's oldest undelivered test body at the wire boundary.
        if (r->test_path) {
            unsigned ordinal = peer->c.valid - peer->used;
            const uint8_t *want = s->forwarded ?
                vectors[16 * (1-side) + ((r->epoch + ordinal) % 16)] : silence;
            if (size == FRAME ? memcmp(out + 2, want, BODY) :
                memcmp(out + 2, want, HALF-2) || memcmp(s->tail, want + HALF-2, HALF-1)) {
                r->mismatch = true;
                relay_close(r, side);
                return 0;
            }
        }
#endif
    }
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
    // All CRC-protected bytes fit in the first half. Join only when enqueuing.
    const uint8_t *first = tail ? s->split : packet;
    if (bad || s->damaged || !valid_body(first + 2)) {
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
            const uint8_t *body = first + 2;
            const uint8_t *rest = tail ? packet : NULL;
#ifdef CONFIG_INTERCOM_PROBE
            if (!r->test_path) {
                unsigned bits = scale_bits(body);
                if (!bits) ++s->c.rx_scale_zero;
                if (bits & 0x88) ++s->c.rx_scale_high;
            } else {
                // Replace only validated test inputs. No microphone data enters the test pipe.
                body = vectors[16 * side + ((r->epoch + s->c.valid) % 16)];
                rest = NULL;
            }
#endif
            enqueue(s, body, rest, now);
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
            if (s->forwarded && !s->tx_second) {
                ++s->c.relay;
#ifdef CONFIG_INTERCOM_PROBE
                if (!r->test_path && s->high_scale) ++s->c.tx_scale_high;
#endif
            }
        } else {
            ++s->c.fail;
            s->forwarded = s->tx_second = false;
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
