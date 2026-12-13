// Test-only image. Exercise the same private AG callbacks as the radio image
// and the real Bluedroid BTM queues. No controller, NVS or RF initialization.
#include "../main/gateway.c"
#include "stack/hcimsgs.h"
#include "osi/list.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define CHECK(cond) do { if (!(cond)) { \
    printf("SYNTH FAIL line=%d %s\n", __LINE__, #cond); abort(); \
} } while (0)

static tACL_CONN acl[2];
static tBTM_PM_MCB power[2];
static tBTA_AG_SCB *scb;
static char response[2][384];
static unsigned setups, sent, wanted_handle, wanted_len, wanted_byte;
static uint8_t wanted_call;
static int confirmation;
static bool disconnect_requested;
static bool check_fade;

void __wrap_BTM_SetDefaultLinkPolicy(UINT16 policy) { CHECK(policy == 0); }
BOOLEAN __wrap_BTM_BothEndsSupportSecureConnections(BD_ADDR addr) { return FALSE; }
void __wrap_bta_sys_conn_open(UINT8 id, UINT8 app, BD_ADDR addr) {}
void __wrap_bta_dm_disable_pm(void) {}
void __wrap_bta_sys_start_timer(TIMER_LIST_ENT *timer, UINT16 type, INT32 ms) {}
void __wrap_bta_sys_stop_timer(TIMER_LIST_ENT *timer) {}

esp_err_t __wrap_esp_bt_gap_ssp_confirm_reply(esp_bd_addr_t addr, bool accept)
{
    confirmation = accept;
    return ESP_OK;
}

static void check_confirmation(uint8_t peer, bool expected)
{
    uint8_t *addr = calloc(6, 1);
    CHECK(addr);
    addr[5] = peer;
    confirmation = -1;
    confirm_peer(addr);
    CHECK(confirmation == expected);
}

BOOLEAN __wrap_btsnd_hcic_disconnect(UINT16 handle, UINT8 reason)
{
    CHECK(handle == 0x128 && reason == HCI_ERR_PEER_USER);
    disconnect_requested = true;
    return TRUE;
}

int __wrap_PORT_WriteData(UINT16 port, char *data, UINT16 size, UINT16 *written)
{
    CHECK(port == 1 || port == 2);
    char *buf = response[port - 1];
    size_t used = strlen(buf);
    CHECK(used + size < sizeof(response[0]));
    memcpy(buf + used, data, size);
    buf[used + size] = 0;
    *written = size;
    return 0;
}

static void at(int side, const char *command, const char *expect)
{
    char buf[64];
    strcpy(buf, command);
    response[side][0] = 0;
    bta_ag_at_parse(&scb[side].at_cb, buf, strlen(buf));
    bool ok = strstr(response[side], "OK") != NULL;
    bool expect_ok = strcmp(expect, "ERROR") != 0;
    if (!strstr(response[side], expect) || ok != expect_ok) {
        printf("AT %d command=%s reply=%s\n", side, command, response[side]);
        CHECK(false);
    }
}

static void check_calls(bool a, bool b)
{
    at(0, "AT+CIND?\r", a ? "1,0,1,5,0,5,0" : "0,0,1,5,0,5,0");
    at(1, "AT+CIND?\r", b ? "1,0,1,5,0,5,0" : "0,0,1,5,0,5,0");
}

void __wrap_BTA_AgRegister(tBTA_SERVICE_MASK mask, tBTA_SEC sec, tBTA_AG_FEAT feat,
                           char *names[], UINT8 id)
{
    CHECK(id < 2 && mask == BTA_HFP_SERVICE_MASK && sec == SECURITY);
    scb[id].features = feat;
    scb[id].in_use = true;
    scb[id].conn_service = BTA_AG_HFP;
    scb[id].conn_handle = id + 1;
    scb[id].app_id = id;
    tBTA_AG ev = { .hdr = { .app_id = id, .handle = id + 1, .status = BTA_AG_SUCCESS } };
    ag_event(BTA_AG_REGISTER_EVT, &ev);
}

void __wrap_BTA_AgResult(UINT16 ag, tBTA_AG_RES result, tBTA_AG_RES_DATA *data)
{
    CHECK(ag == 1 || ag == 2);
    tBTA_AG_DATA msg = {.api_result = {.result = result, .data = *data}};
    if (result == BTA_AG_IND_RES) {
        CHECK(data->ind.type == BTA_AG_IND_CALL && data->ind.value == wanted_call);
        response[ag-1][0] = 0;
    }
    bta_ag_result(&scb[ag-1], &msg);
    if (result == BTA_AG_IND_RES)
        CHECK(strstr(response[ag-1], wanted_call ? "1,1" : "1,0"));
}

BOOLEAN __wrap_btsnd_hcic_setup_esco_conn(UINT16 h, UINT32 tx, UINT32 rx, UINT16 latency,
                                         UINT16 voice, UINT8 effort, UINT16 packets)
{
    CHECK(h == 0x20 || h == 0x21);
    bool s4 = h == 0x21 && use_s4;
    CHECK(tx == 8000 && rx == 8000 && latency == (s4 ? 12 : 10) && voice == BTM_VOICE_SETTING_CVSD);
    CHECK(effort == (s4 ? BTM_ESCO_RETRANS_QUALITY : BTM_ESCO_RETRANS_POWER));
    CHECK(!(packets & (BTM_SCO_LINK_ONLY_MASK | BTM_SCO_PKT_TYPES_MASK_NO_2_EV3)));
    CHECK(!!(packets & BTM_SCO_PKT_TYPES_MASK_EV3) == !s4);
    setups++;
    return TRUE;
}

void __wrap_bte_main_hci_send(BT_HDR *msg, UINT16 event)
{
    const uint8_t *h = msg->data + msg->offset;
    CHECK(msg->offset >= 1 && msg->len == wanted_len + 3);
    CHECK((h[0] | (h[1] << 8)) == wanted_handle && h[2] == wanted_len);
    for (unsigned i = 0; i < wanted_len; i++) {
        uint8_t expected = wanted_byte;
        if (check_fade && i < 32) {
            int value = 0x1a1a * (15 - (int)i/2) / 16;
            expected = value >> (8 * (i%2));
        }
        CHECK(h[i + 3] == expected);
    }
    sent++;
    osi_free(msg);
}

static void open_link(int id, uint16_t handle, uint16_t bytes)
{
    link_t *l = &links[id];
    wanted_call = 1;
    __wrap_bta_ag_sco_open(&scb[id], NULL);
    CHECK(l->index < 2 && !l->audio);
    tBTM_ESCO_DATA p = { .link_type = BTM_LINK_TYPE_ESCO, .air_mode = BTM_SCO_AIR_MODE_CVSD,
                        .tx_interval = bytes / 10, .tx_pkt_len = bytes/2, .rx_pkt_len = bytes/2 };
    memcpy(p.bd_addr, l->addr, 6);
    btm_sco_connected(0, p.bd_addr, handle, &p);
    CHECK(l->audio && l->handle == handle);
}

static void receive(int id, uint8_t flag, uint8_t value, uint8_t expected)
{
    link_t *l = &links[id];
    wanted_handle = l->handle;
    wanted_len = l->frame;
    wanted_byte = expected;
    BT_HDR *packet = osi_calloc(sizeof(BT_HDR) + 3 + wanted_len);
    CHECK(packet);
    packet->len = 3 + wanted_len;
    packet->data[0] = wanted_handle;
    packet->data[1] = (wanted_handle >> 8) | (flag << 4);
    packet->data[2] = wanted_len;
    memset(packet->data + 3, value, wanted_len);
    btm_route_sco_data(packet);
}

static void complete(int id, uint8_t count)
{
    link_t *l = &links[id];
    uint8_t done[] = {1, l->handle, l->handle >> 8, count, 0};
    btm_sco_process_num_completed_pkts(done, sizeof(done));
    CHECK(l->done + l->purged == l->tx);
}

static void inject(int id, uint8_t flag, uint8_t value, uint8_t expected)
{
    unsigned before = sent;
    receive(id, flag, value, expected);
    CHECK(sent == before + 1);
    complete(id, 1);
}

static void drop_link(int i)
{
    wanted_call = 0;
    CHECK(btm_sco_removed(links[i].handle, 0x13));
    CHECK(!links[i].audio && links[i].index == BTM_INVALID_SCO_INDEX);
}

static void reject_params(uint8_t type, uint8_t air, uint16_t rx_len)
{
    wanted_call = 1;
    disconnect_requested = false;
    __wrap_bta_ag_sco_open(&scb[0], NULL);
    tBTM_ESCO_DATA p = { .link_type = type, .air_mode = air, .tx_interval = 12,
                        .tx_pkt_len = 60, .rx_pkt_len = rx_len };
    memcpy(p.bd_addr, links[0].addr, 6);
    btm_sco_connected(0, p.bd_addr, 0x128, &p);
    CHECK(disconnect_requested && !links[0].audio && links[1].audio);
    drop_link(0);
    check_calls(false, true);
}

void app_main(void)
{
    puts("SYNTH begin radio=off mock=ACL,RFCOMM,controller real=Bluedroid-AT,BTM,relay");
#if BTA_DYNAMIC_MEMORY
    bta_ag_cb_ptr = osi_calloc(sizeof(tBTA_AG_CB));
    CHECK(bta_ag_cb_ptr);
#endif
    scb = bta_ag_cb.scb;
    bta_ag_cb.p_cback = ag_event;
#if BTM_DYNAMIC_MEMORY
    btm_cb_ptr = osi_calloc(sizeof(tBTM_CB));
    CHECK(btm_cb_ptr);
#endif
    btm_acl_init();
    btm_sco_init();
    btm_cb.sco_cb.esco_supported = TRUE;
    btm_cb.btm_sco_pkt_types_supported = BTM_SCO_SUPPORTED_PKTS_MASK;
    btm_sco_process_num_bufs(4);
    ag_event(BTA_AG_ENABLE_EVT, NULL);
    for (int i = 0; i < 2; i++) {
        acl[i].in_use = TRUE;
        acl[i].p_pm_mode_db = &power[i];
        acl[i].remote_addr[5] = i + 1;
        acl[i].hci_handle = 0x20 + i;
        acl[i].link_role = BTM_ROLE_MASTER;
        acl[i].peer_lmp_features[0][HCI_FEATURE_EDR_ESCO_2MPS_OFF] |= HCI_FEATURE_EDR_ESCO_2MPS_MASK;
        CHECK(list_append(btm_cb.p_acl_db_list, &acl[i]));
        link_t *l = &links[i];
        l->connecting = true;
        memcpy(l->addr, acl[i].remote_addr, 6);
        check_confirmation(3, false);
        check_confirmation(i+1, true);
        memcpy(scb[i].peer_addr, l->addr, 6);
        bta_ag_rfc_open(&scb[i], NULL);
        at(i, i ? "AT+BRSF=640\r" : "AT+BRSF=0\r", "+BRSF:");
        at(i, "AT+CIND=?\r", "+CIND:");
        at(i, "AT+CIND?\r", "0,0,1,5,0,5,0");
        CHECK(!l->slc);
        at(i, "AT+CMER=3,0,0,1\r", "OK");
        CHECK(l->slc && scb[i].svc_conn);
        check_confirmation(i+1, false);
        at(i, "AT+COPS=3,0\r", "OK");
        at(i, "AT+COPS?\r", "0,0,\"Intercom\"");
        // No telephone or enhanced call status advertised.
        at(i, "AT+BLDN\r", "ERROR");
        at(i, "AT+CLCC\r", "ERROR");
    }
    CHECK(links[0].slc && links[1].slc && links[0].ag != links[1].ag);
    puts("SYNTH confirm PASS selected=pending_only unknown=rejected");
    puts("SYNTH AT PASS BRSF CIND CMER SLC=A+B");
    // B first, to make connection index and logical side different.
    open_link(1, 0x143, 60);
    check_calls(false, true);
    inject(1, 0, 0x12, 0);
    // Controller rejects the second synchronous link. The first must survive.
    __wrap_bta_ag_sco_open(&scb[0], NULL);
    wanted_call = 0;
    btm_sco_connected(0x0a, NULL, 0, NULL);
    CHECK(!links[0].audio && links[0].index == BTM_INVALID_SCO_INDEX && links[1].audio);
    check_calls(false, true);
    inject(1, 0, 0x12, 0);
    puts("SYNTH rejection=0x0a first_link=retained");
    reject_params(BTM_LINK_TYPE_SCO, BTM_SCO_AIR_MODE_CVSD, 60);
    reject_params(BTM_LINK_TYPE_ESCO, BTM_SCO_AIR_MODE_TRANSPNT, 60);
    reject_params(BTM_LINK_TYPE_ESCO, BTM_SCO_AIR_MODE_CVSD, 30);
    puts("SYNTH reject PASS legacy_SCO transparent asymmetric first_link=retained");
    open_link(0, 0x127, 120);
    CHECK(links[1].index == 0 && links[0].index == 1);
    check_calls(true, true);
    uint32_t heap = esp_get_free_heap_size();
    for (unsigned n = 0; n < 10000; ++n) {
        inject(0, 0, 0x1a, n ? 0xb2 : 0);
        inject(1, 0, 0xb2, 0x1a);
        inject(1, 0, 0xb2, 0x1a);
        if ((n % 250) == 0) vTaskDelay(1);
    }
    printf("SYNTH duplex tx=%u heap_start=%lu heap_end=%lu\n", sent,
           (unsigned long)heap, (unsigned long)esp_get_free_heap_size());
    CHECK(links[0].tx == 10000 && links[1].tx == 20002);
    inject(0, 1, 0xff, 0xb2);
    check_fade = true;
    inject(1, 0, 0x12, 0);
    check_fade = false;
    CHECK(links[0].bad == 1);
    for (unsigned i = 0; i < 20; i++) {
        int side = i % 2;
        drop_link(side);
        inject(1-side, 0, 0x77, 0);
        open_link(side, 0x150+i, side ? 60 : 120);
        inject(side, 0, 0x33, 0);
    }
    CHECK(setups == 26 && sent == 30044);
    puts("SYNTH routing PASS packets=30044 reconnect_A=10 reconnect_B=10");

    // Consume all four controller credits. No more completions for 22 frames.
    // A is left with only the latest two, both invalidated when B goes away.
    link_t *a = &links[0];
    inject(1, 0, 0x33, 0);
    for (unsigned i = 0; i < 4; ++i) receive(0, 0, 0x6c, i ? 0 : 0x33);
    CHECK(sent == 30049 && !btm_cb.sco_cb.xmit_window_size);
    for (unsigned i = 0; i < 22; ++i) {
        receive(0, 0, 0x6c, 0);
        CHECK(queued(a) <= 4);
    }
    CHECK(queued(a) == 2 && a->purged == 20 && !a->failed);
    drop_link(1);
    check_calls(true, false);
    CHECK(!queued(a) && a->purged == 22 && a->audio);
    complete(0, 4);
    CHECK(sent == 30049);

    // A delayed credit must not replay an expired single-headset test tone.
    for (unsigned i = 0; i < 4; ++i) receive(0, 0, 0x6c, 0);
    a->tone = 60;
    receive(0, 0, 0x6c, 0);
    CHECK(queued(a) == 1 && !a->tone && a->tone_samples == 60);
    vTaskDelay(pdMS_TO_TICKS(EXPIRE_MS) + 2);
    complete(0, 4);
    CHECK(sent == 30053 && !queued(a) && a->purged == 23 && !a->failed);
    inject(0, 0, 0x6c, 0);
    CHECK(sent == 30054);
    puts("SYNTH backpressure PASS peak=4 purged=23 expired_tone=discarded");
    drop_link(0);
    open_link(0, 0x180, 120);
    CHECK(!a->tone_samples && !a->initial_bad && !a->longest_bad && !a->no_data);
    inject(0, BTM_SCO_DATA_NONE, 0, 0);
    inject(0, BTM_SCO_DATA_NONE, 0, 0);
    inject(0, BTM_SCO_DATA_CORRECT, 0, 0);
    inject(0, BTM_SCO_DATA_PAR_ERR, 0, 0);
    inject(0, BTM_SCO_DATA_NONE, 0, 0);
    inject(0, BTM_SCO_DATA_PAR_LOST, 0, 0);
    inject(0, BTM_SCO_DATA_CORRECT, 0, 0);
    inject(0, BTM_SCO_DATA_NONE, 0, 0);
    CHECK(a->bad == 6 && a->initial_bad == 2 && a->longest_bad == 3 && a->no_data == 4);
    CHECK(a->bad_run == 1 && sent == 30062);
    CHECK(a->bursts == 2 && a->long_bursts == 0);
    for (int n = 0; n < 14; ++n) inject(0, BTM_SCO_DATA_NONE, 0, 0);
    CHECK(a->bad_run == 15 && a->long_bursts == 1 && a->bursts == 2);
    do_command("esco base");
    CHECK(use_s4);
    puts("SYNTH loss PASS initial_bad=2 longest_bad=3 no_data=4");
    drop_link(0);
    do_command("esco base");
    CHECK(!use_s4);
    open_link(1, 0x143, 120);
    drop_link(1);
    do_command("esco auto");
    CHECK(use_s4 && sent == 30076);
    puts("SYNTH S4 PASS selection, diagnostic override, 100ms burst");
    check_calls(false, false);
    puts("SYNTH call state PASS CIND=all_four COPS=Intercom BLDN=ERROR CLCC=ERROR");
    puts("SYNTH PASS packets=30076 reconnect_A=10 reconnect_B=10 radio=off");
}
