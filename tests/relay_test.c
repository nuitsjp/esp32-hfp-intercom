#include "relay.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void check(const uint8_t *p, unsigned n, uint8_t value)
{
    for (unsigned i = 0; i < n; i++) assert(p[i] == value);
}

// Nonzero samples encode their source and position. Silence is unambiguous.
static uint16_t marker(unsigned side, unsigned index)
{
    return (side << 15) | (index % 32767 + 1);
}

static void independent_clocks(int ppm)
{
    relay_t r = {0};
    const int samples[2] = {60, 30};
    const int period_ppm[2] = {ppm, -ppm};
    int64_t base[2] = {1000000, 1700000}, next[2] = {1000000, 1700000};
    unsigned produced[2] = {0}, delivered[2] = {0}, silent[2] = {0}, longest[2] = {0};
    uint32_t rng = 42;
    uint16_t in[60], out[60];
    for (;;) {
        int side = next[1] < next[0], peer = 1 - side;
        if (next[side] >= 3600LL * 1000000000) break;
        int count = samples[side];
        for (int j = 0; j < count; j++) in[j] = marker(side, produced[side]++);
        relay_frame(&r, side, next[side] / 1000000, (uint8_t *)in, 2 * count, false, (uint8_t *)out);
        for (int j = 0; j < count; ++j) {
            if (!out[j]) {
                if (++silent[peer] > longest[peer]) longest[peer] = silent[peer];
            } else {
                assert(out[j] == marker(peer, delivered[peer] + r.from[peer].dropped / 2));
                delivered[peer]++;
                silent[peer] = 0;
            }
        }
        // 8 kHz PCM. Vary arrival time by +/-0.9 ms around the drifting clocks.
        base[side] += (int64_t)count * (1000000 + period_ppm[side]) / 8;
        rng = rng * 1664525u + 1013904223u;
        next[side] = base[side] + rng % 1800001 - 900000;
    }
    for (int i = 0; i < 2; ++i) {
        pcm_queue_t *q = &r.from[i];
        assert(q->peak <= QUEUE_BYTES && longest[i] < 800);
        assert(2 * produced[i] == 2 * delivered[i] + q->dropped + q->size);
        assert(2 * produced[1-i] == 2 * delivered[i] + q->missing);
        printf("PASS 1h simulated %c->%c period_ppm=%+d peak_bytes=%u drop_samples=%u "
               "silence_samples=%u longest_silence_samples=%u\n",
               'A'+i, 'B'-i, period_ppm[i], q->peak, q->dropped/2, q->missing/2, longest[i]);
    }
    int fast = ppm > 0;
    assert(r.from[fast].dropped && r.from[1-fast].missing);
}

static void loss_edges(void)
{
    for (int sign = -1; sign <= 1; sign += 2) {
        relay_t r = {0};
        int16_t in[60], out[60];
        for (int j=0; j<60; ++j) in[j] = sign * 16000;
        for (int i=0; i<5; ++i) {
            bool lost = i == 1 || i == 2;
            relay_frame(&r, 0, i*8, lost ? NULL : (uint8_t *)in, 120, lost, (uint8_t *)out);
            for (int j=0; j<60; ++j) assert(!out[j]);
            relay_frame(&r, 1, i*8, NULL, 120, true, (uint8_t *)out);
            for (int j=0; j<60; ++j) {
                int expected = sign*16000;
                if (i==1) expected = j<16 ? sign*1000*(15-j) : 0;
                if (i==2) expected = 0;
                if (i==3 && j<16) expected = sign*1000*(j+1);
                assert(out[j] == expected);
            }
        }
        assert(!r.from[0].size && !r.from[0].missing && !r.from[0].dropped);
        relay_frame(&r, 0, 100, NULL, 120, true, (uint8_t *)out);
        relay_frame(&r, 1, 100, NULL, 120, true, (uint8_t *)out);
        for (int j=0; j<60; ++j) assert(!out[j]);
    }
    puts("PASS loss: 2ms ramp, +/-16000 step limited to 1000, no stale samples or added frames");
}

int main(void)
{
    assert(relay_selftest());
    loss_edges();
    relay_t r = {0};
    uint8_t in[120], out[120];
    // Different packet sizes on the two links, sequence and byte order matter.
    for (uint32_t t = 0; t < 480000; t++) {
        uint8_t a = (t % 100) + 1, b = a + 100;
        memset(in, a, 120);
        relay_frame(&r, 0, t*15/2, in, 120, false, out);
        check(out, 60, t ? 101 + (t-1)%100 : 0);
        check(out+60, 60, t ? 102 + (t-1)%100 : 0);
        for (int j = 0; j < 2; ++j) {
            memset(in, b + j, 60);
            relay_frame(&r, 1, t*15/2+j*3, in, 60, false, out);
            check(out, 60, a);
        }
    }
    assert(r.from[0].peak == 120 && r.from[1].peak == 120);
    assert(!r.from[0].dropped && !r.from[1].dropped);
    assert(!r.from[0].missing && r.from[1].missing == 120);
    puts("PASS 480000 synthetic periods, A=120 B=60+60, 1 h simulated, no self-return");

    r = (relay_t){0};
    for (int n = 1; n <= 7; n++) {
        memset(in, n, 120);
        relay_frame(&r, 1, n, in, 120, false, out);
        check(out, 120, 0);
    }
    assert(r.from[1].size == QUEUE_BYTES && r.from[1].dropped == 360);
    for (int n = 4; n <= 7; ++n) {
        relay_frame(&r, 0, 8, in, 120, false, out);
        check(out, 120, n);
    }
    relay_frame(&r, 1, 8 + EXPIRE_MS, in, 60, true, out);
    check(out, 60, 0);
    relay_frame(&r, 0, 39, in, 120, false, out);
    check(out, 120, 0);
    puts("PASS overflow keeps newest, expiry, bad frames and underruns output silence");

    r = (relay_t){0};
    for (int i = 0; i < 120; i++) in[i] = i;
    relay_frame(&r, 0, UINT32_MAX-2, in, 120, false, out);
    relay_frame(&r, 1, 1, in, 120, false, out);
    assert(!memcmp(out, in, 120));
    r = (relay_t){0};
    relay_frame(&r, 0, 2, in, 120, false, out);
    check(out, 120, 0);
    puts("PASS timestamp wrap, byte order, reset isolation");
    independent_clocks(100);
    independent_clocks(-100);
}
