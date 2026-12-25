#include "relay.h"
#include "silence.h"
#include "tones.h"
#ifdef CONFIG_INTERCOM_PROBE
#include "vectors.h"
#endif
#include <assert.h>
#include <stdio.h>
#include <string.h>

static Relay r;
static uint8_t in[2][FRAME], out[FRAME];
static unsigned now;
static int h[2] = {17, 4};

static void start(bool bridge)
{
    relay_reset(&r, bridge);
    for (int i = 0; i < SIDES; i++) {
        assert(relay_open(&r, i, h[i], now));
        in[i][0] = 1;
        in[i][1] = 8;
        memcpy(in[i]+2, silence, BODY);
        in[i][24] = 0x40 + i;
    }
}

static void step(int i, unsigned n, bool bad, bool accept)
{
    for (unsigned pos = 0; pos < FRAME; pos += n) {
        assert(relay_packet(&r, i, h[i], i, n, in[i]+pos, n, bad, now, out+pos) == (int)n);
        relay_sent(&r, h[i], accept);
        if (accept) relay_completed(&r, h[i], 1, now);
    }
}

static void quiet(void)
{
    assert(!memcmp(out+2, silence, BODY));
}

static void peer(int i)
{
    assert(!memcmp(out+2, in[1-i]+2, BODY));
    assert(memcmp(out+2, in[i]+2, BODY));
    assert(out[0] == 1 && out[59] == 0);
}

static void paths(int a, int b)
{
    start(true);
    step(0, a, false, true); quiet();
    step(1, b, false, true); quiet();
    assert(!r.live);
    step(0, a, false, true); quiet();
    assert(r.live);
    step(1, b, false, true); quiet();
    step(0, a, false, true); peer(0);
    step(1, b, false, true); peer(1);
    assert(r.side[0].c.relay == 1 && r.side[1].c.relay == 1);
    step(0, a, true, true); peer(0);
    step(1, b, false, true); quiet();
    assert(r.side[0].c.bad == (unsigned)(FRAME/a));
    step(0, a, false, false);
    assert(r.side[0].c.fail == (unsigned)(FRAME/a));
    assert(r.side[0].c.relay == 2);
    now += AGE_MS;
    step(1, b, false, true); quiet();
    assert(r.side[0].c.drop == 1);
    relay_close(&r, 1);
    assert(!r.live && r.side[0].used == 0);
    assert(!relay_open(&r, 1, h[0], now));
    assert(relay_open(&r, 1, h[1], now));
    step(0, a, false, true); quiet();
    step(1, b, false, true); quiet();
    assert(!r.live);
}

static void notifications(int a, int b)
{
    start(true);
    step(0, a, false, true);
    step(1, b, false, true);
    step(0, a, false, true);
    step(1, b, false, true);
    assert(r.live && r.side[1].used == 1);

    // Replace only B->A. Each A->B body is still delivered unchanged.
    Stream *dst = &r.side[0];
    dst->tone = tone_level[15];
    unsigned count = dst->remaining = sizeof tone_level[15] / BODY;
    for (unsigned k = 0; k < count; ++k) {
        now += 8;
        in[0][25] = k;
        step(0, a, false, true);
        assert(out[0] == 1 && !out[59] && !memcmp(out+2, tone_level[15][k], BODY));
        assert(!dst->forwarded && !dst->c.relay && !r.side[1].used);
        in[1][25] = k + 1;
        step(1, b, false, true); peer(1);
    }
    assert(!dst->remaining && r.side[1].c.drop == count && r.side[1].c.relay == count);
    step(0, a, false, true); peer(0);
    assert(dst->c.relay == 1 && out[25] == count);

    // Only the final cue is allowed after END, even with fresh input.
    relay_mute(&r);
    assert(!r.live && !r.bridge && !dst->used && !r.side[1].used);
    dst->tone = tone_end;
    dst->remaining = sizeof tone_end / BODY;
    step(0, a, false, true); assert(!memcmp(out+2, tone_end[0], BODY));
    step(1, b, false, true); quiet();
    relay_close(&r, 1);
    assert(!dst->remaining);
    step(0, a, false, true); quiet();
}

static void lost_half(void)
{
    start(true);
    step(0, HALF, false, true);
    step(1, FRAME, false, true);
    step(0, HALF, false, true);
    step(1, FRAME, false, true);
    assert(r.live && r.side[1].used == 1);
    uint32_t before = r.side[0].c.valid;
    // The next header arrives instead of the second half. Never splice the two.
    for (int n = 0; n < 2; n++) {
        now += 4;
        assert(relay_packet(&r, 0, h[0], 0, HALF, in[0], HALF, false, now, out+n*HALF) == HALF);
        relay_sent(&r, h[0], true);
        relay_completed(&r, h[0], 1, now);
    }
    peer(0);
    assert(r.side[0].used == 0 && r.side[0].c.valid == before);
    assert(r.side[0].c.drop == 1);
    now += 4;
    assert(relay_packet(&r, 0, h[0], 0, HALF, in[0]+HALF, HALF, false, now, out) == HALF);
    relay_sent(&r, h[0], true);
    step(1, FRAME, false, true);
    peer(1);
}

#ifdef CONFIG_INTERCOM_PROBE
static void scale_counts(void)
{
    for (int j = 0; j < 8; ++j) {
        start(true);
        // Each of the eight SDK scale fields can carry the high bit.
        uint8_t *body = in[1]+2;
        body[4+j/2] = j%2 ? 0x08 : 0x80;
        for (int k = 0; k < 256; k++) {
            body[3] = k;
            if (valid_body(body)) break;
        }
        assert(valid_body(body));
        unsigned size = j%2 ? HALF : FRAME;
        step(0, size, false, true);
        step(1, size, false, true);
        step(0, size, false, true);
        assert(r.live && !r.side[1].c.rx_scale_high);
        step(1, size, false, true);
        step(0, size, false, true); peer(0);
        assert(r.side[0].c.rx_scale_zero == 1 && !r.side[0].c.rx_scale_high);
        assert(r.side[1].c.rx_scale_high == 1 && !r.side[1].c.tx_scale_high);
        assert(r.side[0].c.tx_scale_high == 1 && !r.side[1].c.rx_scale_zero);
        step(1, size, true, true);
        step(0, size, false, true); quiet();
        assert(r.side[1].c.rx_scale_high == 1 && r.side[0].c.tx_scale_high == 1);
        step(1, size, false, true);
        step(0, size, false, false);
        assert(r.side[1].c.rx_scale_high == 2 && r.side[0].c.tx_scale_high == 1);
    }
    puts("PASS probe scale counts: all eight fields, valid gated input and accepted opposite output only");
}

static void diagnose_rejected_frames(void)
{
    start(true);
    const Counts *c = &r.side[0].c;
    step(0, FRAME, true, true);
    assert(relay_packet(&r, 0, h[0], 0, FRAME, NULL, 0, false, now, out) == FRAME);
    assert(c->status_bad == 1 && c->length_bad == 1 && !c->header_bad);
    in[0][5] ^= 1;
    step(0, FRAME, false, true);
    assert(c->crc_bad == 1);
    in[0][2] = 0;
    step(0, FRAME, false, true);
    assert(c->prefix_bad == 1);
    memset(in[0], 0, FRAME);
    step(0, FRAME, false, true);
    assert(c->header_bad == 1 && c->uniform == 1 && !c->shifted);
    for (int offset = 1; offset <= FRAME-10; ++offset) {
        memset(in[0], 0, FRAME);
        memcpy(in[0]+offset, in[1], 10);
        step(0, FRAME, false, true);
        quiet();
        assert(c->shifted == (unsigned)offset && c->shift_offset == (unsigned)offset);
    }
    memset(in[0], 0, FRAME);
    memcpy(in[0]+FRAME-9, in[1], 9);
    step(0, FRAME, false, true);
    assert(c->shifted == FRAME-10 && c->uniform == 1);
    assert(c->bad == c->status_bad + c->length_bad + c->header_bad + c->prefix_bad + c->crc_bad);
    assert(!c->valid && !r.side[0].used && !r.live);
    start(true);
    step(0, FRAME, false, true);
    assert(c->valid == 1 && !c->bad && !c->shifted && !c->uniform && !c->shift_offset);
    puts("PASS probe: count rejected headers, prefixes, CRC and shifted markers without forwarding");
}

static void test_path(unsigned a, unsigned b)
{
    start(true);
    r.test_path = true;
    for (int n = 0; n < 1800; ++n) {
        int i = n % 2;
        bool bad = n % 31 == 7;
        if (n % 101 == 1) continue;
        step(i, i ? b : a, bad, true);
        assert(!r.mismatch);
        if (r.side[i].forwarded) {
            assert(memcmp(out+2, in[i]+2, BODY));
            assert(memcmp(out+2, in[1-i]+2, BODY));
            int hit = -1;
            for (int j = 0; j < 32; j++)
                if (!memcmp(out+2, vectors[j], BODY)) hit = j;
            assert(hit >= 0 && hit/16 == 1-i);
        } else quiet();
        now += 4;
    }
    assert(r.live && r.side[0].c.relay > 800 && r.side[1].c.relay > 800);
    int i = r.side[1].used ? 1 : 0;
    assert(r.side[i].used);
    r.side[i].q[r.side[i].head].body[35] ^= 1;
    int j = 1-i;
    assert(!relay_packet(&r, j, h[j], j, j ? b : a, in[j], j ? b : a, false, now, out));
    assert(r.mismatch && !r.live && !r.side[j].up);
}
#endif

int main(void)
{
    assert(valid_body(silence));
    // Compare the optimized CRC against the bit recurrence for varied scales.
    uint8_t body[BODY] = {0xad};
    for (unsigned i = 0; i < 65536; ++i) {
        body[4] = i;
        body[5] = i >> 8;
        body[6] = i * 37;
        body[7] = (i * 53) >> 8;
        uint8_t crc = 0x0f;
        for (int j = 1; j < 8; ++j) {
            if (j == 3) continue;
            crc ^= body[j];
            for (int bit = 0; bit < 8; ++bit)
                crc = (crc << 1) ^ (crc & 128 ? 0x1d : 0);
        }
        body[3] = crc;
        assert(valid_body(body));
        body[3] ^= 1;
        assert(!valid_body(body));
    }
    lost_half();
#ifdef CONFIG_INTERCOM_PROBE
    diagnose_rejected_frames();
    scale_counts();
    for (int i = 0; i < 32; ++i) assert(valid_body(vectors[i]));
    for (int a = HALF; a <= FRAME; a += HALF)
        for (int b = HALF; b <= FRAME; b += HALF) test_path(a, b);
    puts("PASS path: all widths, opposite body, upstream loss, forced corruption blocked");
#endif
    for (int k = 0; k < 64; k++) {
        uint8_t copy[BODY];
        memcpy(copy, silence, BODY);
        copy[k/8] ^= 1u << (k%8);
        assert(!valid_body(copy));
    }
    for (int a = HALF; a <= FRAME; a += HALF)
        for (int b = HALF; b <= FRAME; b += HALF) {
            paths(a, b);
            notifications(a, b);
        }
    puts("PASS relay cues: all 30/60-byte pairs, reverse speech, displaced bodies, mute and loss");

    start(false);
    for (int i = 0; i < 100; i++) {
        step(i%2, FRAME, false, true);
        quiet();
    }
    assert(!r.live && r.side[0].c.done == 50 && r.side[1].c.done == 50);
    assert(!relay_packet(&r, 0, h[1], 0, FRAME, in[0], FRAME, false, now, out));
    assert(!relay_packet(&r, -1, h[1], 0, FRAME, in[0], FRAME, false, now, out));
    assert(!relay_packet(&r, 0, h[0], 0, 45, in[0], 45, false, now, out));
    start(true);
    for (unsigned n = 0; n < FRAME; n++) {
        assert(relay_packet(&r, 0, h[0], 0, FRAME, NULL, n, false, now, out) == FRAME);
        quiet();
    }
    assert(r.side[0].c.bad == FRAME && !r.live);
    in[0][1] = 0x18;
    step(0, FRAME, false, true);
    assert(!r.side[0].c.valid);
#ifdef CONFIG_INTERCOM_PROBE
    assert(r.side[0].c.length_bad == FRAME && r.side[0].c.status_bad == 0);
    assert(r.side[0].c.bad == FRAME + 1);
    step(0, FRAME, true, true);
    in[0][1] = 8;
    in[0][5] ^= 1;
    step(0, FRAME, false, true);
    assert(r.side[0].c.length_bad == FRAME && r.side[0].c.status_bad == 1);
    assert(r.side[0].c.bad == FRAME + 3 && !r.side[0].c.valid);
#endif
    now = UINT32_MAX - 10;
    start(true);
    for (int i = 0; i < 20; i++) {
        step(i%2, FRAME, false, true);
        now += 4;
    }
    assert(r.live);
    for (int i = 0; i < 10; i++) step(0, FRAME, false, true);
    assert(r.side[0].used == DEPTH && r.side[0].c.drop == 7);
    now += STALL_MS;
    relay_tick(&r, now);
    assert(!r.live && !r.side[0].used && r.side[0].c.gap_ms >= STALL_MS);

    // Simulate 45 minutes of unequal clocks, synthetic bodies, alternating link widths.
    now = 0;
    start(true);
    uint32_t changed = 0;
    for (unsigned t = 0; t < 2700000; t++) {
        now = t;
        if (t % 15 == 0 || t % 15 == 7) {
            in[0][25]++;
            step(0, FRAME, false, true);
            if (memcmp(out+2, silence, BODY)) { peer(0); changed++; }
        }
        if ((t % 15 == 0 || t % 15 == 8) && t % 15000 != 0) {
            step(1, HALF, false, true);
            if (memcmp(out+2, silence, BODY)) {
                assert(out[24] == in[0][24]);
                assert((uint8_t)(in[0][25] - out[25]) < DEPTH);
            }
        }
        assert(r.side[0].used <= DEPTH && r.side[1].used <= DEPTH);
    }
    assert(changed > 350000 && r.side[1].c.relay > 350000);
    assert(r.side[0].c.max_age < AGE_MS && r.side[1].c.max_age < AGE_MS);
    printf("PASS relay sim_ms=2700000 A_to_B=%u B_to_A=%u drops=%u/%u max_age=%u/%u bytes=%zu\n",
           r.side[1].c.relay, r.side[0].c.relay, r.side[0].c.drop, r.side[1].c.drop,
           r.side[1].c.max_age, r.side[0].c.max_age, sizeof r);
}
