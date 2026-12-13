#include "relay.h"
#include <string.h>

static void expire(pcm_queue_t *q, uint32_t now)
{
    if (now - q->last_ms >= EXPIRE_MS) {
        q->dropped += q->size;
        q->size = 0;
        q->last_sample = 0;
        q->was_bad = false;
    }
}

void relay_frame(relay_t *r, unsigned side, uint32_t now, const uint8_t *in,
                 unsigned len, bool bad, uint8_t *out)
{
    pcm_queue_t *src = &r->from[side];
    pcm_queue_t *peer = &r->from[1 - side];
    expire(src, now);
    expire(peer, now);
    src->last_ms = now;

    // Keep the newest audio. A bad frame still occupies its normal time.
    if (src->size + len > QUEUE_BYTES) {
        unsigned drop = src->size + len - QUEUE_BYTES;
        src->dropped += drop;
        src->head = (src->head + drop) % QUEUE_BYTES;
        src->size -= drop;
    }
    // A hard cut to/from zero can click. Ramp for at most 2 ms at the
    // boundary without replaying a speech frame, adding delay or reading
    // a damaged payload. Consecutive missing frames remain silent.
    unsigned fade = len / 2 < FADE_SAMPLES ? len / 2 : FADE_SAMPLES;
    for (unsigned i = 0; i < len; i += 2) {
        int16_t sample = 0;
        if (!bad) memcpy(&sample, in+i, sizeof(sample));
        if (i/2 < fade && bad != src->was_bad) {
            int n = (int)(i/2) + 1;
            sample = bad ? src->last_sample * ((int)fade - n) / (int)fade
                         : sample * n / (int)fade;
        }
        unsigned pos = (src->head + src->size + i) % QUEUE_BYTES;
        memcpy(src->pcm + pos, &sample, sizeof(sample));
    }
    src->was_bad = bad;
    if (!bad) memcpy(&src->last_sample, in+len-2, sizeof(src->last_sample));
    else src->last_sample = 0;
    src->size += len;
    if (src->size > src->peak) src->peak = src->size;

    unsigned take = peer->size < len ? peer->size : len;
    for (unsigned i = 0; i < take; ++i) {
        out[i] = peer->pcm[(peer->head + i) % QUEUE_BYTES];
    }
    memset(out + take, 0, len - take);
    peer->head = (peer->head + take) % QUEUE_BYTES;
    peer->size -= take;
    peer->missing += len - take;
}

bool relay_selftest(void)
{
    relay_t r = {0};
    uint8_t a[120], b[120], out[120], silence[120] = {0};
    memset(a, 0x1a, sizeof(a));
    memset(b, 0xb2, sizeof(b));
    for (unsigned i = 0; i < 1000; ++i) {
        relay_frame(&r, 0, i * 8, a, sizeof(a), false, out);
        if (memcmp(out, i ? b : silence, sizeof(out))) return false;
        relay_frame(&r, 1, i * 8, b, sizeof(b), false, out);
        if (memcmp(out, a, sizeof(out))) return false;
    }
    relay_frame(&r, 0, 8100, a, sizeof(a), true, out);
    if (memcmp(out, silence, sizeof(out))) return false;
    relay_frame(&r, 1, 8101, b, sizeof(b), false, out);
    return memcmp(out, silence, sizeof(out)) == 0;
}
