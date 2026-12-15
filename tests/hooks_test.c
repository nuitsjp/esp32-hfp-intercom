#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int64_t ticks;
static int64_t esp_timer_get_time(void) { return ticks; }
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(x) assert(++*(x)==1)
#define portEXIT_CRITICAL(x) assert(--*(x)==0)
#include "../main/audio.c"
#include "silence.h"
#include "vectors.h"

// Two independent SDK slots in the reverse order of application sides.
enum { BTA_AG_NUM_SCB = 2, BTM_MAX_SCO_LINKS = 2, BTA_AG_HFP = 1, BTM_LINK_TYPE_ESCO = 2,
       BTM_SCO_AIR_MODE_TRANSPNT = 3, BTA_AG_CODEC_MSBC = 2, HCI_SCO_PREAMBLE_SIZE = 3,
       BTM_ROLE_MASTER = 0, BTM_ROLE_SLAVE = 1, BTM_SCO_DATA_CORRECT = 0, BTM_MSBC_FRAME_SIZE = 60,
       BTA_AG_BUFF_OFFSET_MIN = 12, BTM_SUCCESS = 0, BTM_NO_RESOURCES = 1 };
typedef uint16_t UINT16;
typedef int tBTM_STATUS;
typedef struct {
    unsigned in_use, svc_conn, conn_service, link_type, air_mode, inuse_codec, negotiated_codec;
    unsigned sco_idx, in_pkt_len, out_pkt_len;
    uint8_t peer_addr[6];
} tBTA_AG_SCB;
typedef struct { unsigned offset, len; uint8_t data[]; } BT_HDR;
static struct { tBTA_AG_SCB scb[2]; } bta_ag_cb;
static uint8_t peers[2][6] = {{1}, {2}};
static uint8_t sent[2][FRAME];
static int writes[2], status_code, reject_alloc;
static int handles[] = {37, 23};
static bool bta_ag_sco_is_open(tBTA_AG_SCB *s) { return s->in_use; }
static uint16_t BTM_ReadScoHandle(unsigned i) { return handles[i]; }
static int BTM_GetRole(uint8_t *a, uint8_t *role) { *role = a[0]-1; return 0; }
static void osi_free(void *p) { free(p); }
static void *osi_calloc(size_t n) { return reject_alloc ? NULL : calloc(1, n); }
static tBTM_STATUS BTM_WriteScoData(unsigned i, BT_HDR *frame)
{
    assert(i < 2 && frame->len == FRAME && frame->offset == BTA_AG_BUFF_OFFSET_MIN);
    memcpy(sent[1-i], frame->data + frame->offset, FRAME);
    writes[1-i]++;
    free(frame);
    return status_code;
}
#include "hooks.inc"

static void inject(int side, int bad, int size)
{
    ticks += 3750;
    BT_HDR *packet = calloc(1, sizeof(BT_HDR) + 9 + FRAME);
    packet->offset = 6;
    packet->len = 3 + size;
    uint8_t *data = packet->data + 9;
    data[-1] = size;
    data[0] = 1;
    data[1] = 8;
    memcpy(data+2, vectors[side*16], BODY);
    int before = writes[side];
    receive(1-side, packet, bad);
    if (!status_code && writes[side] != before) ic_completed(handles[1-side], 1);
}

int main(void)
{
    audio_begin(CALL, peers);
    for (int i = 0; i < 2; i++) {
        tBTA_AG_SCB *s = &bta_ag_cb.scb[i];
        *s = (tBTA_AG_SCB){.in_use=1, .svc_conn=1, .conn_service=BTA_AG_HFP,
            .link_type=BTM_LINK_TYPE_ESCO, .air_mode=BTM_SCO_AIR_MODE_TRANSPNT,
            .inuse_codec=2, .negotiated_codec=2, .sco_idx=1-i, .in_pkt_len=60, .out_pkt_len=60};
        memcpy(s->peer_addr, peers[i], 6);
        assert(ic_owner(1-i) == s);
        assert(audio_open(i, handles[1-i], 0));
    }
    assert(!ic_owner(3));
    for (int i = 0; i < 20; i++) {
        int side = i%2;
        inject(side, 0, FRAME);
        assert(!memcmp(sent[side]+2, i < 4 ? silence : vectors[(1-side)*16], BODY));
    }
    Snapshot snap;
    audio_snapshot(&snap);
    assert(snap.live && snap.c[0].role == 0 && snap.c[1].role == 1);
    assert(snap.c[0].done == 10 && snap.c[1].done == 10);
    inject(0, 1, FRAME);
    inject(1, 0, FRAME);
    assert(!memcmp(sent[1]+2, silence, BODY));
    inject(0, 0, FRAME-1);
    inject(1, 0, FRAME);
    assert(!memcmp(sent[1]+2, silence, BODY));
    int n = writes[0];
    tBTA_AG_SCB *a = &bta_ag_cb.scb[0];
    tBTA_AG_SCB original = *a;
    a->peer_addr[0] = 3; inject(0, 0, FRAME); *a = original;
    a->negotiated_codec = 1; inject(0, 0, FRAME); *a = original;
    a->air_mode = 1; inject(0, 0, FRAME); *a = original;
    a->svc_conn = 0; inject(0, 0, FRAME); *a = original;
    handles[1] = 73; inject(0, 0, FRAME); handles[1] = 23;
    assert(writes[0] == n);
    reject_alloc = 1; inject(0, 0, FRAME); reject_alloc = 0;
    status_code = 2; inject(0, 0, FRAME); status_code = 0;
    audio_snapshot(&snap);
    assert(snap.c[0].fail == 2 && snap.c[0].bad == 2);
    ic_lost(peers[0]);
    inject(1, 0, FRAME);
    assert(!memcmp(sent[1]+2, silence, BODY));
    audio_snapshot(&snap);
    assert(!snap.live && !snap.queued[0] && !snap.queued[1]);
    audio_stop();
    n = writes[1];
    inject(1, 0, FRAME);
    assert(writes[1] == n && !lock);
    puts("PASS BTU hooks: reverse slots, gating, wrong identity, codec, partial input, send error, loss");

    audio_begin(TEST_A, peers);
    assert(audio_open(0, handles[1], clock_ms()));
    audio_notify(1, TONE_PAIRED, 0);
    uint8_t in[FRAME] = {1,8}, out[FRAME];
    memcpy(in+2, silence, BODY);
    const unsigned frames = sizeof tone_paired / BODY;
    for (unsigned j = 0; j < frames; ++j) {
        for (unsigned pos = 0; pos < FRAME; pos += HALF) {
            ticks += 3750;
            assert(ic_packet(peers[0], handles[1], 0, HALF, HALF, in+pos, HALF, 0, out+pos) == HALF);
            audio_snapshot(&snap);
            assert(snap.playing && !snap.live);
            ic_sent(handles[1], 1);
            ic_completed(handles[1], 1);
            audio_snapshot(&snap);
            assert(snap.playing == (pos == 0 || j+1 < frames));
        }
        assert(!memcmp(out+2, tone_paired[j], BODY));
    }
    audio_stop();
    puts("PASS split cue: wait for the last half of the final frame before hangup");
}
