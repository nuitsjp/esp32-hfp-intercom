#include "common/bt_target.h"
#include "sbc_encoder.h"
#include "oi_codec_sbc.h"
#include "silence.h"
#include "relay.h"
#include <math.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static SBC_ENC_PARAMS enc;
static OI_CODEC_SBC_DECODER_CONTEXT dec;
static OI_UINT32 work[CODEC_DATA_WORDS(1, SBC_CODEC_FAST_FILTER_BUFFERS)];
static unsigned char buf[128];

static void reset_encoder(void)
{
    memset(&enc, 0, sizeof enc);
    enc.sbc_mode = SBC_MODE_MSBC;
    enc.pu8Packet = buf;
    SBC_Encoder_Init(&enc);
}

static void make(int pos, int level)
{
    reset_encoder();
    enc.as16PcmBuffer[pos] = level;
    SBC_Encoder(&enc);
    assert(enc.u16PacketLength == sizeof silence);
}

enum { LENGTH = 57, SET = 16, TOTAL = 2 * SET };
static unsigned char patterns[TOTAL + 1][LENGTH];

static void reset_decoder(void)
{
    assert(OI_SUCCESS(OI_CODEC_SBC_DecoderReset(&dec, work, sizeof work, 1, 1, FALSE, TRUE)));
}

static void decode(const unsigned char *p, OI_INT16 pcm[120])
{
    OI_UINT32 input = LENGTH, output = 120 * sizeof *pcm;
    assert(OI_SUCCESS(OI_CODEC_SBC_DecodeFrame(&dec, &p, &input, pcm, &output)));
    assert(input == 0 && output == 120 * sizeof *pcm);
}

static void decode_zero(const unsigned char *p)
{
    OI_INT16 pcm[120];
    decode(p, pcm);
    for (int j = 0; j < 120; j++) assert(pcm[j] == 0);
}

// PC only. These nonzero test frames are never put in vectors.h or sent to a radio.
enum { BLOCK = 8000, STEPS = 3 * BLOCK, PERIOD = 80 };
// Keep two transition frames, then one full period (2 * 120 samples).
// The SDK encoder has shared filter state, so encode one side at a time.
static uint8_t source[2][3][4][BODY];
static double wave[2][PERIOD], quadrature[2][PERIOD];

static uint8_t *tone_body(int side, int n)
{
    int pos = n % BLOCK;
    return source[side][n / BLOCK][pos < 2 ? pos : 2 + pos % 2];
}

static void encode_tone(int side)
{
    reset_encoder();
    for (int j = 0; j < PERIOD; ++j) {
        double angle = 2.0 * acos(-1.0) * (side ? 1400 : 800) * j / 16000;
        wave[side][j] = sin(angle);
        quadrature[side][j] = cos(angle);
    }
    for (int n = 0; n < STEPS; ++n) {
        // First A alone, then both, then B alone.
        bool active = n / BLOCK != (side ? 0 : 2);
        for (int j = 0; j < 120; ++j)
            enc.as16PcmBuffer[j] = active ? (int)(6000 * wave[side][(120*n+j) % PERIOD]) : 0;
        SBC_Encoder(&enc);
        assert(enc.u16PacketLength == BODY && valid_body(buf));
        if (n % BLOCK < 4) memcpy(tone_body(side, n), buf, BODY);
        else assert(!memcmp(tone_body(side, n), buf, BODY));
    }
}

static void clock_packet(Relay *relay, int side, unsigned tick, const uint8_t *body, uint8_t *out)
{
    const uint8_t seq[] = {8, 0x38, 0xc8, 0xf8};
    uint8_t frame[FRAME] = {1, seq[(tick / 2 + side) % 4]};
    unsigned now = tick * 15 / 4;
    memcpy(frame + 2, body, BODY);
    assert(relay_packet(relay, side, 31+side, 0, FRAME, frame, FRAME, false, now, out) == FRAME);
    relay_sent(relay, 31+side, true);
    relay_completed(relay, 31+side, 1, now);
    assert(out[0] == 1 && out[1] == seq[tick / 2 % 4] && !out[FRAME-1]);
}

static void check_output(int side)
{
    reset_decoder();
    for (int segment = 0; segment < 3; ++segment) {
        double x[2] = {0}, y[2] = {0};
        int peak = 0;
        for (int n = 0; n < BLOCK; ++n) {
            int pos = segment*BLOCK + n;
            OI_INT16 pcm[120];
            // The relay output was compared byte-for-byte before reusing out.
            decode(tone_body(1-side, pos), pcm);
            if (n < 8) continue;  // Skip 60 ms of filter settling for the level check only.
            for (int j = 0; j < 120; ++j) {
                int t = (120*n+j) % PERIOD;
                if (abs(pcm[j]) > peak) peak = abs(pcm[j]);
                for (int k = 0; k < 2; ++k) {
                    x[k] += wave[k][t] * pcm[j];
                    y[k] += quadrature[k][t] * pcm[j];
                }
            }
        }
        double level[2];
        for (int k = 0; k < 2; ++k)
            level[k] = 2 * hypot(x[k], y[k]) / ((BLOCK-8)*120);
        printf("PC at %c segment %d: 800Hz %.2f 1400Hz %.2f peak %d\n",
               'A'+side, segment+1, level[0], level[1], peak);
        if (segment == (side ? 2 : 0)) assert(!peak);
        else assert(level[1-side] > 1000 && level[side] < level[1-side]/20);
    }
}

static void test_tones(void)
{
    Relay r = {0};
    relay_reset(&r, true);
    for (int i = 0; i < 2; ++i) {
        encode_tone(i);
        assert(relay_open(&r, i, 31+i, 0));
    }
    uint8_t out[FRAME];
    unsigned tick = 0;
    for (; tick < 3; ++tick) {
        clock_packet(&r, tick % 2, tick, silence, out);
        assert(!memcmp(out+2, silence, BODY));
    }
    assert(r.live);
    for (int n = 0; n < STEPS; ++n) {
        clock_packet(&r, 1, tick++, tone_body(1, n), out);
        if (n) assert(!memcmp(out+2, tone_body(0, n-1), BODY));
        else assert(!memcmp(out+2, silence, BODY));
        clock_packet(&r, 0, tick++, tone_body(0, n), out);
        assert(!memcmp(out+2, tone_body(1, n), BODY));
    }
    clock_packet(&r, 1, tick, silence, out);
    assert(!memcmp(out+2, tone_body(0, STEPS-1), BODY));
    for (int i = 0; i < 2; ++i) {
        const Counts *c = &r.side[i].c;
        assert(r.live && c->relay == STEPS && !c->bad && !c->drop && !c->fail);
        check_output(i);
    }
    printf("PASS PC tones: %d correct opposite bodies per side, single and simultaneous\n", STEPS);
}

// Match the simulator pitches. Round note lengths to 7.5 ms frames and
// append two quiet frames for the decoder and controller to drain.
static void clip(FILE *f, unsigned frames, int first, int second)
{
    reset_encoder();
    reset_decoder();
    fputs("{\n", f);
    for (int part = 0; part < (second ? 2 : 1); ++part) {
        int hz = part ? second : first;
        int rest = !part && second ? 4 : 2;
        double x = 0, y = 0;
        for (unsigned n = 0; n < frames + rest; ++n) {
            for (int j = 0; j < 120; ++j) {
                int t = 120 * n + j;
                double angle = 2 * acos(-1.0) * hz * t / 16000;
                double fade = exp(-4.38 * t / (120 * frames));
                enc.as16PcmBuffer[j] = n < frames ? (int)(2600 * fade * sin(angle)) : 0;
            }
            SBC_Encoder(&enc);
            assert(enc.u16PacketLength == BODY && valid_body(buf));
            fputc('{', f);
            for (int j = 0; j < BODY; ++j) fprintf(f, "%d,", buf[j]);
            fputs("},\n", f);
            OI_INT16 pcm[120];
            decode(buf, pcm);
            for (int j = 0; j < 120; ++j) {
                double angle = 2 * acos(-1.0) * hz * (120*n+j) / 16000;
                x += pcm[j] * sin(angle);
                y += pcm[j] * cos(angle);
                assert(abs(pcm[j]) < 3200);
            }
        }
        assert(2 * hypot(x, y) / (120 * frames) > 400);
    }
    fputc('}', f);
}

static void notifications(void)
{
    FILE *f = fopen("tones.h", "w");
    assert(f);
    fputs("/* Generated locally by tools/vectors.py. */\n", f);
    fputs("static const uint8_t tone_start[][BODY] = ", f);
    clip(f, 11, 660, 880);
    fputs(";\nstatic const uint8_t tone_lost[][BODY] = ", f);
    clip(f, 13, 440, 330);
    fputs(";\nstatic const uint8_t tone_end[][BODY] = ", f);
    clip(f, 13, 520, 0);
    fputs(";\nstatic const uint8_t tone_paired[][BODY] = ", f);
    clip(f, 8, 780, 980);
    fputs(";\nstatic const uint8_t tone_level[16][8][BODY] = {\n", f);
    for (int v = 0; v < 16; ++v) {
        clip(f, 6, 600 + 25*v, 0);
        fputs(",\n", f);
    }
    fputs("};\n", f);
    assert(fclose(f) == 0);
    puts("PASS notifications: SDK decode, pitch and peak of 4 cues and 16 levels");
}

int main(void)
{
    _Static_assert(sizeof(SINT32) == 4, "SDK encoder requires 32-bit long");
    make(0, 0);
    assert(!memcmp(buf, silence, LENGTH));
    memcpy(patterns[TOTAL], silence, LENGTH);
    int n = 0;
    for (int pos = 0; pos < 120 && n < TOTAL; pos++) {
        // A single 2/32768 impulse at a different sample of each 120-sample input.
        make(pos, 2);
        if (!memcmp(buf, silence, LENGTH)) continue;
        int j = 0;
        while (j < n && memcmp(buf, patterns[j], LENGTH)) ++j;
        if (j == n) memcpy(patterns[n++], buf, LENGTH);
    }
    assert(n == TOTAL);
    for (int i = 0; i <= TOTAL; i++) {
        for (int j = 0; j <= TOTAL; j++) {
            reset_decoder();
            decode_zero(patterns[i]);
            decode_zero(patterns[j]);
            decode_zero(silence);
        }
    }
    reset_decoder();
    for (int i = 0; i < 65536; i++) decode_zero(patterns[(i*17 + i/32) % (TOTAL+1)]);
    test_tones();
    notifications();
    FILE *f = fopen("vectors.h", "w");
    assert(f);
    fputs("/* Generated locally with the ESP-IDF mSBC encoder. Test only. */\n", f);
    fprintf(f, "static const unsigned char vectors[%d][%d] = {\n", TOTAL, LENGTH);
    for (int i = 0; i < TOTAL; i++) {
        fputc('{', f);
        for (int j = 0; j < LENGTH; j++) fprintf(f, "%d,", patterns[i][j]);
        fputs("},\n", f);
    }
    fputs("};\n", f);
    assert(fclose(f) == 0);
    printf("PASS SDK mSBC: %d distinct bodies, %d transitions and 65536 frames decoded to zero PCM\n",
           TOTAL, (TOTAL+1)*(TOTAL+1));
}
