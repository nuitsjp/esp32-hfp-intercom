// Exercise the installed SDK's actual queue-drain loop with two independent clocks.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define BTM_SCO_HCI_DEBUG 0
#define BTM_MAX_SCO_LINKS 2
typedef uint16_t UINT16;
typedef struct { unsigned offset; } BT_HDR;
#define BD_ADDR_LEN 6
#define BTM_INVALID_HCI_HANDLE 65535
#define FALSE 0
#define SCO_ST_UNUSED 0
typedef uint8_t BD_ADDR[BD_ADDR_LEN];
typedef struct {
    int sent_not_acked;
    int *xmit_data_q;
    int state, rem_bd_known;
    UINT16 hci_handle;
    void (*p_disc_cb)(UINT16);
    struct { struct { BD_ADDR bd_addr; } data; void *p_esco_cback; } esco;
} tSCO_CONN;
typedef struct {
    tSCO_CONN sco_db[2];
    uint32_t xmit_window_size;
    UINT16 num_lm_sco_bufs;
} tSCO_CB;
static struct { tSCO_CB sco_cb; } btm_cb;
static BT_HDR packet = {1};
static int waiting[2];
static unsigned dispatched;

static BT_HDR *fixed_queue_dequeue(int *n, unsigned timeout)
{
    assert(timeout == 0);
    if (!*n) return NULL;
    --*n;
    return &packet;
}

static void hci_sco_data_to_lower(BT_HDR *p)
{
    assert(p == &packet);
    dispatched++;
}

#include "credits.inc"

#define ic_debug(...) ((void)0)
static void btm_sco_flush_sco_data(UINT16 i) { waiting[i] = 0; }
#include "acl.inc"

static void offer(int i)
{
    assert(waiting[i] < 2);
    ++waiting[i];
    btm_sco_check_send_pkts(i);
}

static void complete(int i)
{
    tSCO_CB *cb = &btm_cb.sco_cb;
    assert(cb->sco_db[i].sent_not_acked > 0);
    --cb->sco_db[i].sent_not_acked;
    ++cb->xmit_window_size;
    btm_sco_check_send_pkts(i);
}

int main(void)
{
    for (int a = 0; a < 2; ++a) {
        int b = 1-a;
        tSCO_CB *cb = &btm_cb.sco_cb;
        *cb = (tSCO_CB){.num_lm_sco_bufs=4, .xmit_window_size=4};
        for (int i=0; i<2; ++i) cb->sco_db[i].xmit_data_q = waiting+i;
        dispatched = 0;
        offer(a);
        offer(a);
        offer(a);
        offer(b);
        offer(b);
        assert(cb->sco_db[a].sent_not_acked == 2 && cb->sco_db[b].sent_not_acked == 2);
        assert(waiting[a] == 1 && !waiting[b] && !cb->xmit_window_size);
        for (int i=0; i<2000; ++i) {
            complete(a);
            offer(a);
            offer(b);
            complete(b);
            assert(!cb->xmit_window_size && waiting[a] == 1 && !waiting[b]);
        }
        complete(a);
        for (int i=0; i<2; ++i) { complete(a); complete(b); }
        assert(cb->xmit_window_size == 4 && !waiting[a] && !waiting[b]);
        assert(dispatched == 4005);
    }
    tSCO_CB *cb = &btm_cb.sco_cb;
    BD_ADDR peer = {2};
    for (int i=0; i<2; ++i) {
        tSCO_CONN *link = &cb->sco_db[i];
        link->state = link->rem_bd_known = 1;
        link->hci_handle = 20 + i;
        link->esco.data.bd_addr[0] = 1+i;
        offer(i);
        offer(i);
        offer(i);
    }
    assert(!cb->xmit_window_size && waiting[0] == 1 && waiting[1] == 1);
    btm_sco_acl_removed(peer);
    assert(cb->xmit_window_size == 2 && !cb->sco_db[1].sent_not_acked);
    assert(!waiting[1] && waiting[0] == 1 && cb->sco_db[0].sent_not_acked == 2);
    assert(cb->sco_db[1].hci_handle == BTM_INVALID_HCI_HANDLE);
    btm_sco_acl_removed(peer);
    assert(cb->xmit_window_size == 2);
    btm_sco_acl_removed(NULL);
    assert(cb->xmit_window_size == 4 && !waiting[0]);
    puts("PASS SDK send window: both slot orders, no starvation, ACL loss returns four buffers");
}
