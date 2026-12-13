// ESP-IDF 5.5.6 Bluedroid adapter. The stock AG switches a single current
// SCO between peers. Keep SDP/RFCOMM/AT and own the two outgoing audio links.
#include <stdio.h>
#include <string.h>
#include "bta_ag_int.h"
#include "bta_dm_int.h"
#include "btm_int.h"
#include "device/controller.h"
#include "stack/btu.h"
#include "stack/btm_api.h"
#include "stack/hcidefs.h"
#include "stack/l2c_api.h"
#include "osi/allocator.h"
#include "esp_bt_main.h"
#include "esp_gap_bt_api.h"
#include "esp_timer.h"
#include "esp_mac.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gateway.h"
#include "diagnostic.h"
#include "relay.h"

_Static_assert(BTA_AG_NUM_SCB == 2 && BTM_MAX_SCO_LINKS == 2, "Two HFP AG links required");
_Static_assert(FRAME_MAX <= BTM_SCO_DATA_SIZE_MAX, "PCM frame too large");

enum { SECURITY = BTA_SEC_AUTHENTICATE | BTA_SEC_ENCRYPT };
typedef struct {
    uint16_t ag, index, handle;
    BD_ADDR addr;
    bool connecting;
    _Atomic bool slc, audio;
    unsigned frame, tone;
    unsigned rx, tx, done, bad, failed, signal, purged;
    unsigned no_data, initial_bad, bad_run, longest_bad, tone_samples;
    unsigned bursts, long_bursts;
    uint32_t last, max_gap;
} link_t;

// Link state and audio queues are confined to Bluedroid's BTU task.
static link_t links[2];
static relay_t relay;
static _Atomic bool discovering;
static bool use_s4 = true;
static gateway_notify_t listener;

static void notify(enum gateway_event event, int side, const uint8_t *address)
{
    if (!listener) return;
    gateway_notice_t msg = {.event = event, .side = side};
    if (address) memcpy(msg.address, address, 6);
    listener(&msg);
}

enum link_state gateway_state(int side)
{
    if (!links[side].slc) return IDLE;
    return links[side].audio ? AUDIO : HFP;
}

static int owner(uint16_t index)
{
    for (int i = 0; i < 2; i++)
        if (links[i].index == index) return i;
    return -1;
}

static uint8_t role(link_t *l)
{
    uint8_t value;
    return BTM_GetRole(l->addr, &value) == BTM_SUCCESS ? value : 0xff;
}

static void call_indicator(link_t *l, bool active)
{
    tBTA_AG_RES_DATA res = { .ind = { BTA_AG_IND_CALL, active } };
    BTA_AgResult(l->ag, BTA_AG_IND_RES, &res);
}

// Bluedroid has a separate per-link transmit queue behind the PCM relay.
// Only packets still waiting on the host can be removed.
static unsigned queued(const link_t *l)
{
    return fixed_queue_length(btm_cb.sco_cb.sco_db[l->index].xmit_data_q);
}

static void discard_waiting(link_t *l)
{
    if (!l->audio) return;
    l->purged += queued(l);
    btm_sco_flush_sco_data(l->index);
}

static void reset_bridge(void)
{
    memset(&relay, 0, sizeof(relay));
    discard_waiting(&links[0]);
    discard_waiting(&links[1]);
}

static void audio_down(uint16_t index)
{
    int i = owner(index);
    if (i < 0) return;
    link_t *l = &links[i];
    printf("AUDIO %c down index=%u rx=%u tx=%u done=%u bad=%u failed=%u purged=%u "
           "no_data=%u initial_bad=%u longest_bad=%u tone_samples=%u\n",
           'A'+i, index, l->rx, l->tx, l->done, l->bad, l->failed, l->purged,
           l->no_data, l->initial_bad, l->longest_bad, l->tone_samples);
    l->index = BTM_INVALID_SCO_INDEX;
    l->handle = BTM_INVALID_HCI_HANDLE;
    l->audio = false;
    l->tone = 0;
    reset_bridge();
    if (l->slc) call_indicator(l, false);
    notify(GW_STOPPED, i, l->addr);
}

static void audio_up(uint16_t index)
{
    int i = owner(index);
    if (i < 0) return;
    link_t *l = &links[i];
    tBTM_ESCO_DATA p = {0};
    uint8_t r = role(l);
    uint8_t rc = BTM_ReadEScoLinkParms(index, &p);
    l->handle = BTM_ReadScoHandle(index);
    l->frame = 2u * p.tx_pkt_len;
    printf("LINK %c index=%u handle=%04x role=%u type=%u air=%u interval=%u rx=%u tx=%u rc=%u window=%u\n",
           'A'+i, index, l->handle, r, p.link_type, p.air_mode, p.tx_interval,
           p.rx_pkt_len, p.tx_pkt_len, rc, p.retrans_window);
    if (rc != BTM_SUCCESS || !l->slc || memcmp(l->addr, p.bd_addr, 6) ||
        r != BTM_ROLE_MASTER || p.link_type != BTM_LINK_TYPE_ESCO ||
        p.air_mode != BTM_SCO_AIR_MODE_CVSD || p.tx_pkt_len != p.rx_pkt_len ||
        !l->frame || l->frame > FRAME_MAX || l->handle == links[1-i].handle) {
        puts("REJECT need central, eSCO, CVSD, symmetric frames and distinct handles");
        BTM_RemoveSco(index);
        return;
    }
    reset_bridge();
    links[1-i].tone = 0;
    l->audio = true;
    printf("AUDIO %c up central eSCO CVSD pcm=%u\n", 'A'+i, l->frame);
    notify(GW_AUDIO, i, l->addr);
}

// Observe controller rejections (including Command Status with no address).
void __real_btm_sco_connected(UINT8, BD_ADDR, UINT16, tBTM_ESCO_DATA *);
void __wrap_btm_sco_connected(UINT8 status, BD_ADDR addr, UINT16 h, tBTM_ESCO_DATA *p)
{
    printf("HCI sync status=0x%02x handle=%04x\n", status, h);
    __real_btm_sco_connected(status, addr, h, p);
}

// Count controller completions by handle, separately from host enqueue success.
void __real_btm_sco_process_num_completed_pkts(uint8_t *p, uint8_t len);
void __wrap_btm_sco_process_num_completed_pkts(uint8_t *p, uint8_t len)
{
    uint32_t now = esp_timer_get_time() / 1000;
    for (int i = 0; i < 2; i++)
        if (links[i].audio && now - links[i].last >= EXPIRE_MS) discard_waiting(&links[i]);
    if (len && 1 + 4 * p[0] <= len) {
        for (int j = 1; j < 1 + 4 * p[0]; j += 4) {
            uint16_t handle = p[j] | (p[j+1] << 8);
            for (int i = 0; i < 2; ++i)
                if (links[i].audio && links[i].handle == handle)
                    links[i].done += p[j+2] | (p[j+3] << 8);
        }
    }
    __real_btm_sco_process_num_completed_pkts(p, len);
}

static void on_pcm(uint16_t index, BT_HDR *packet, tBTM_SCO_DATA_FLAG flag)
{
    int i = owner(index);
    if (i < 0 || !links[i].audio || !links[i].slc) {
        osi_free(packet);
        return;
    }
    link_t *l = &links[i];
    uint32_t now = esp_timer_get_time() / 1000;
    if (now - l->last >= EXPIRE_MS || (queued(l) + 1) * l->frame > QUEUE_BYTES)
        discard_waiting(l);
    if (l->rx && now - l->last > l->max_gap) l->max_gap = now - l->last;
    l->last = now;
    l->rx++;
    const uint8_t *hci = packet->data + packet->offset;
    bool bad = flag != 0 || packet->len != 3 + l->frame || hci[2] != l->frame;
    if (bad) {
        if (!l->bad) printf("BAD %c flag=%u hci_len=%u expected=%u\n", 'A'+i, flag, packet->len, 3+l->frame);
        l->bad++;
        if (flag == BTM_SCO_DATA_NONE) l->no_data++;
        // Separate initial controller silence from bursts after valid PCM has arrived.
        if (l->bad == l->rx) l->initial_bad++;
        else {
            if (!l->bad_run++) l->bursts++;
            if (l->bad_run > l->longest_bad) l->longest_bad = l->bad_run;
            // A 100 ms gap is at least 1600 bytes of PCM16 at 8 kHz.
            if (l->bad_run == (1600 + l->frame - 1) / l->frame) l->long_bursts++;
        }
    } else {
        l->bad_run = 0;
        for (unsigned j = 0; j < l->frame; j += 2) {
            int16_t sample = (int16_t)(hci[3+j] | (hci[4+j] << 8));
            if (sample > 64 || sample < -64) {
                l->signal++;
                break;
            }
        }
    }
    // BTM_WriteScoData consumes the buffer. Reserve 1 byte for H4 and 3 for SCO.
    BT_HDR *tx = osi_calloc(sizeof(BT_HDR) + 4 + l->frame);
    if (!tx) {
        l->failed++;
        osi_free(packet);
        return;
    }
    tx->offset = 4;
    tx->len = l->frame;
    uint8_t *out = tx->data + 4;
    unsigned tone_before = l->tone;
    if (links[1-i].slc && links[1-i].audio) {
        relay_frame(&relay, i, now, hci + 3, l->frame, bad, out);
    } else if (l->tone) {
        // Explicit single-headset test, 500 Hz at 8 kHz, 0.5 s, about -36 dBFS.
        static const int16_t wave[] = {0,196,362,473,512,473,362,196,0,-196,-362,-473,-512,-473,-362,-196};
        for (unsigned j = 0; j < l->frame && l->tone; j += 2) {
            int16_t sample = wave[(4000 - l->tone--) % 16];
            memcpy(out + j, &sample, 2);
        }
    }
    osi_free(packet);
    uint8_t rc = BTM_WriteScoData(index, tx);
    // In IDF 5.5.6 NO_RESOURCES signals the high watermark after enqueue.
    if (rc == BTM_SUCCESS || rc == BTM_NO_RESOURCES) {
        l->tx++;
        l->tone_samples += tone_before - l->tone;
    } else l->failed++;
}

// Only the AG initiates audio. No unassigned listener may consume an SCO slot.
void __wrap_bta_ag_sco_listen(tBTA_AG_SCB *scb, tBTA_AG_DATA *unused) {}

void __wrap_bta_ag_sco_open(tBTA_AG_SCB *scb, tBTA_AG_DATA *unused)
{
    int i = scb->app_id;
    link_t *l = &links[i];
    if (!l->slc || l->index != BTM_INVALID_SCO_INDEX) return;
    if (role(l) != BTM_ROLE_MASTER) {
        printf("REJECT %c not central\n", 'A'+i);
        notify(GW_ERROR, i, l->addr);
        return;
    }
    l->rx = l->tx = l->done = l->bad = l->failed = l->signal = l->max_gap = l->purged = 0;
    l->no_data = l->initial_bad = l->bad_run = l->longest_bad = l->tone_samples = 0;
    l->bursts = l->long_bursts = 0;
    // BTM_CreateSco copies this per-connection selection on the BTU task.
    // S4 uses 2-EV3 and prioritizes retransmissions. Never request legacy SCO.
    bool s4 = use_s4 && (scb->peer_features & BTA_AG_PEER_FEAT_ESCO_S4);
    tBTM_ESCO_PARAMS params = {
        .tx_bw = BTM_64KBITS_RATE, .rx_bw = BTM_64KBITS_RATE,
        .max_latency = s4 ? 12 : 10, .voice_contfmt = BTM_VOICE_SETTING_CVSD,
        .packet_types = (s4 ? 0 : BTM_SCO_PKT_TYPES_MASK_EV3) | BTM_SCO_PKT_TYPES_MASK_NO_2_EV5 |
                        BTM_SCO_PKT_TYPES_MASK_NO_3_EV3 | BTM_SCO_PKT_TYPES_MASK_NO_3_EV5,
        .retrans_effort = s4 ? BTM_ESCO_RETRANS_QUALITY : BTM_ESCO_RETRANS_POWER,
    };
    if (BTM_SetEScoMode(BTM_LINK_TYPE_ESCO, &params) != BTM_SUCCESS) {
        notify(GW_ERROR, i, l->addr);
        return;
    }
    printf("ESCO %c s4=%u latency=%u effort=%u\n", 'A'+i, s4, params.max_latency, params.retrans_effort);
    call_indicator(l, true);
    uint8_t rc = BTM_CreateSco(l->addr, TRUE, BTM_IGNORE_SCO_PKT_TYPE,
                               &l->index, audio_up, audio_down);
    printf("START %c index=%u rc=%u\n", 'A'+i, l->index, rc);
    if (rc != BTM_CMD_STARTED) {
        l->index = BTM_INVALID_SCO_INDEX;
        call_indicator(l, false);
        notify(GW_ERROR, i, l->addr);
    }
}

void __wrap_bta_ag_sco_close(tBTA_AG_SCB *scb, tBTA_AG_DATA *unused)
{
    link_t *l = &links[scb->app_id];
    if (l->index != BTM_INVALID_SCO_INDEX) {
        uint8_t rc = BTM_RemoveSco(l->index);
        printf("STOP %c rc=%u\n", 'A'+scb->app_id, rc);
    }
}

void __wrap_bta_ag_sco_shutdown(tBTA_AG_SCB *scb, tBTA_AG_DATA *data)
{
    __wrap_bta_ag_sco_close(scb, data);
}

static void ag_event(tBTA_AG_EVT event, tBTA_AG *data)
{
    if (event == BTA_AG_ENABLE_EVT) {
        // The AG idle timer requests Sniff after 7197 ms even during SCO.
        // Keep both ACLs active during this USB-powered dual-audio PoC.
        bta_dm_disable_pm();
        BTM_SetDefaultLinkPolicy(0);
        if (BTM_ConfigScoPath(BTM_SCO_ROUTE_HCI, on_pcm, NULL, TRUE) != BTM_SUCCESS) {
            puts("ERROR eSCO setup");
            notify(GW_ERROR, -1, NULL);
            return;
        }
        char *names[] = {NULL, "Intercom"};
        for (int i = 0; i < 2; ++i) {
            links[i].index = BTM_INVALID_SCO_INDEX;
            links[i].handle = BTM_INVALID_HCI_HANDLE;
            BTA_AgRegister(BTA_HFP_SERVICE_MASK, SECURITY, BTA_AG_FEAT_NOSCO | BTA_AG_FEAT_ESCO_S4, names, i);
        }
        return;
    }
    if (!data || data->hdr.app_id > 1) return;
    int i = data->hdr.app_id;
    link_t *l = &links[i];
    tBTA_AG_RES_DATA res = {.ok_flag = BTA_AG_OK_DONE};
    switch (event) {
    case BTA_AG_REGISTER_EVT:
        printf("AG %c handle=%u rc=%u\n", 'A'+i, data->hdr.handle, data->hdr.status);
        if (data->hdr.status == BTA_AG_SUCCESS) l->ag = data->hdr.handle;
        else notify(GW_ERROR, i, NULL);
        if (links[0].ag && links[1].ag) notify(GW_READY, -1, NULL);
        break;
    case BTA_AG_OPEN_EVT:
        printf("RFCOMM %c rc=%u\n", 'A'+i, data->hdr.status);
        if (data->hdr.status != BTA_AG_SUCCESS) {
            l->connecting = false;
            notify(GW_LOST, i, l->addr);
        }
        else if (!l->connecting || memcmp(l->addr, data->open.bd_addr, 6)) BTA_AgClose(l->ag);
        break;
    case BTA_AG_CONN_EVT:
        if (!l->connecting || memcmp(l->addr, data->conn.bd_addr, 6)) {
            BTA_AgClose(l->ag);
            break;
        }
        l->connecting = false;
        l->slc = true;
        printf("SLC %c up ag=%u role=%u features=%lx\n", 'A'+i, l->ag,
               role(l), (unsigned long)data->conn.peer_feat);
        notify(GW_LINK, i, l->addr);
        break;
    case BTA_AG_CLOSE_EVT:
        l->slc = l->connecting = false;
        reset_bridge();
        printf("SLC %c down\n", 'A'+i);
        notify(GW_LOST, i, l->addr);
        break;
    case BTA_AG_AT_CIND_EVT:
        snprintf(res.str, sizeof(res.str), "%d,0,1,5,0,5,0", l->audio);
        BTA_AgResult(l->ag, BTA_AG_CIND_RES, &res);
        break;
    case BTA_AG_AT_COPS_EVT:
        strcpy(res.str, "0,0,\"Intercom\"");
        BTA_AgResult(l->ag, BTA_AG_COPS_RES, &res);
        break;
    case BTA_AG_AT_CNUM_EVT:
        BTA_AgResult(l->ag, BTA_AG_CNUM_RES, &res);
        break;
    case BTA_AG_AT_CLCC_EVT:
        if (l->audio) {
            tBTA_AG_RES_DATA active = {.str = "1,0,0,0,0", .ok_flag = BTA_AG_OK_CONTINUE};
            BTA_AgResult(l->ag, BTA_AG_CLCC_RES, &active);
        }
        BTA_AgResult(l->ag, BTA_AG_CLCC_RES, &res);
        break;
    case BTA_AG_AT_CHUP_EVT:
        BTA_AgAudioClose(l->ag);
        break;
    case BTA_AG_AT_D_EVT:
    case BTA_AG_AT_BLDN_EVT:
    case BTA_AG_AT_UNAT_EVT:
        res.ok_flag = BTA_AG_OK_ERROR;
        res.errcode = BTA_AG_ERR_OP_NOT_SUPPORTED;
        BTA_AgResult(l->ag, BTA_AG_UNAT_RES, &res);
        break;
    default:
        break;
    }
}

static void confirm_peer(void *ctx)
{
    uint8_t *addr = ctx;
    bool selected = false;
    for (int i = 0; i < 2; i++)
        if (links[i].connecting && !memcmp(links[i].addr, addr, 6)) selected = true;
    esp_bt_gap_ssp_confirm_reply(addr, selected);
    free(addr);
}

static void gap_event(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *p)
{
    switch (event) {
    case ESP_BT_GAP_DISC_RES_EVT: {
        const uint8_t *name = (const uint8_t *)"";
        int len = 0;
        for (int i = 0; i < p->disc_res.num_prop; i++) {
            esp_bt_gap_dev_prop_t *prop = &p->disc_res.prop[i];
            if (prop->type == ESP_BT_GAP_DEV_PROP_BDNAME) {
                name = prop->val;
                len = prop->len;
            } else if (prop->type == ESP_BT_GAP_DEV_PROP_EIR) {
                uint8_t n;
                uint8_t *s = esp_bt_gap_resolve_eir_data(prop->val, ESP_BT_EIR_TYPE_CMPL_LOCAL_NAME, &n);
                if (s) { name = s; len = n; }
            }
        }
        gateway_notice_t msg = {.event = GW_FOUND, .side = -1};
        memcpy(msg.address, p->disc_res.bda, 6);
        // Names come from nearby devices. Do not let them add console lines or glyph indices.
        for (int j = 0; j < len && j < sizeof(msg.name) - 1 && name[j]; ++j)
            msg.name[j] = name[j] >= 32 && name[j] <= 126 ? (char)name[j] : '?';
        printf("FOUND " MACSTR " %s\n", MAC2STR(msg.address), msg.name);
        if (listener) listener(&msg);
        break;
    }
    case ESP_BT_GAP_DISC_STATE_CHANGED_EVT:
        discovering = p->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STARTED;
        printf("SCAN %s\n", discovering ? "active" : "done");
        if (!discovering) notify(GW_SCANNED, -1, NULL);
        break;
    case ESP_BT_GAP_REMOVE_BOND_DEV_COMPLETE_EVT:
        notify(p->remove_bond_dev_cmpl.status == ESP_BT_STATUS_SUCCESS ? GW_REMOVED : GW_REMOVE_FAILED,
               -1, p->remove_bond_dev_cmpl.bda);
        break;
    case ESP_BT_GAP_CFM_REQ_EVT: {
        uint8_t *addr = malloc(6);
        if (addr) memcpy(addr, p->cfm_req.bda, 6);
        if (!addr || !osi_thread_post(btu_get_current_thread(), confirm_peer, addr, 0, 0)) {
            free(addr);
            esp_bt_gap_ssp_confirm_reply(p->cfm_req.bda, false);
        }
        break;
    }
    case ESP_BT_GAP_PIN_REQ_EVT:
        esp_bt_gap_pin_reply(p->pin_req.bda, false, 0, NULL);
        puts("REJECT legacy PIN");
        break;
    case ESP_BT_GAP_AUTH_CMPL_EVT:
        printf("AUTH " MACSTR " rc=%d\n", MAC2STR(p->auth_cmpl.bda), p->auth_cmpl.stat);
        break;
    case ESP_BT_GAP_READ_RSSI_DELTA_EVT:
        printf("RSSI " MACSTR " rc=%d delta=%d\n", MAC2STR(p->read_rssi_delta.bda),
               p->read_rssi_delta.stat, p->read_rssi_delta.rssi_delta);
        break;
    case ESP_BT_GAP_ACL_CONN_CMPL_STAT_EVT:
        printf("ACL " MACSTR " handle=%04x rc=%d\n", MAC2STR(p->acl_conn_cmpl_stat.bda),
               p->acl_conn_cmpl_stat.handle, p->acl_conn_cmpl_stat.stat);
        break;
    case ESP_BT_GAP_ACL_DISCONN_CMPL_STAT_EVT:
        printf("ACL down handle=%04x reason=%d\n", p->acl_disconn_cmpl_stat.handle,
               p->acl_disconn_cmpl_stat.reason);
        break;
    default:
        break;
    }
}

bool gateway_start(gateway_notify_t notify_fn)
{
    listener = notify_fn;
    ESP_ERROR_CHECK(esp_bluedroid_init());
    ESP_ERROR_CHECK(esp_bluedroid_enable());
#if !CONFIG_BT_CONTROLLER_DISABLED
    // Cached HCI Read Local Supported Features and Read Buffer Size replies.
    // Buffer counts are flow-control credits, not concurrent link limits.
    const controller_t *ctrl = controller_get_interface();
    const uint8_t *features = ctrl->get_features_classic(0)->as_array;
    printf("HCI caps cvsd=%d ev3=%d edr_esco_2m=%d sco_bytes=%u sco_buffers=%u acl_bytes=%u acl_buffers=%u\n",
           !!HCI_LMP_CVSD_SUPPORTED(features), !!HCI_ESCO_EV3_SUPPORTED(features),
           !!HCI_EDR_ESCO_2MPS_SUPPORTED(features), ctrl->get_sco_data_size(),
           ctrl->get_sco_buffer_count(), ctrl->get_acl_data_size_classic(), ctrl->get_acl_buffer_count_classic());
#endif
    ESP_ERROR_CHECK(esp_bt_gap_register_callback(gap_event));
    ESP_ERROR_CHECK(esp_bt_gap_set_device_name("Intercom PoC"));
    ESP_ERROR_CHECK(esp_bt_gap_set_scan_mode(ESP_BT_NON_CONNECTABLE, ESP_BT_NON_DISCOVERABLE));
    esp_bt_io_cap_t cap = ESP_BT_IO_CAP_NONE;
    ESP_ERROR_CHECK(esp_bt_gap_set_security_param(ESP_BT_SP_IOCAP_MODE, &cap, sizeof(cap)));
    ESP_ERROR_CHECK(BTA_AgEnable(BTA_AG_PARSE, ag_event));
    return true;
}

void gateway_stop(void)
{
    // Keep GAP callbacks registered until the controller has ended inquiry.
    if (discovering) {
        ESP_ERROR_CHECK(esp_bt_gap_cancel_discovery());
        const int64_t deadline = esp_timer_get_time() + 2000000;
        while (discovering && esp_timer_get_time() < deadline) vTaskDelay(1);
        if (discovering) puts("ERROR scan cancellation timed out");
    }
    ESP_ERROR_CHECK(esp_bluedroid_disable());
}

static void do_command(void *ctx)
{
    const char *line = ctx;
    char op[12], side, mac[18] = {0}, extra;
    int n = sscanf(line, "%11s %c %17s %c", op, &side, mac, &extra);
    if (!strcmp(line, "esco base") || !strcmp(line, "esco auto")) {
        if (links[0].index != BTM_INVALID_SCO_INDEX || links[1].index != BTM_INVALID_SCO_INDEX) {
            puts("REJECT stop both audio links first");
            return;
        }
        use_s4 = !strcmp(line, "esco auto");
        printf("ESCO mode=%s\n", use_s4 ? "auto" : "base");
        return;
    }
    if (!strcmp(line, "scan")) {
        esp_err_t rc = esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY, 8, 0);
        printf("SCAN rc=%d\n", rc);
        if (rc != ESP_OK) notify(GW_ERROR, -1, NULL);
        return;
    }
    if (n < 2 || (side != 'A' && side != 'B')) goto help;
    int i = side - 'A';
    link_t *l = &links[i], *peer = &links[1-i];
    if (!l->ag) { puts("AG not ready"); return; }
    if (n == 3 && !strcmp(op, "connect")) {
        BD_ADDR addr;
        int used = 0;
        if (strlen(mac) != 17 ||
            sscanf(mac, "%2hhx:%2hhx:%2hhx:%2hhx:%2hhx:%2hhx%n",
                   addr,addr+1,addr+2,addr+3,addr+4,addr+5,&used) != 6 || used != 17) goto help;
        if (l->slc || l->connecting || l->index != BTM_INVALID_SCO_INDEX ||
            peer->connecting || (peer->slc && !memcmp(peer->addr, addr, 6))) {
            puts("REJECT busy or duplicate peer");
            return;
        }
        memcpy(l->addr, addr, 6);
        l->connecting = true;
        // Bluedroid selects the Create Connection switch flag separately
        // from the controller's default link policy.
        L2CA_SetDesireRole(HCI_ROLE_MASTER);
        L2CA_SetDesireRole(L2CAP_ROLE_DISALLOW_SWITCH);
        BTA_AgOpen(l->ag, addr, SECURITY, BTA_HFP_SERVICE_MASK);
        printf("CONNECT %c " MACSTR "\n", side, MAC2STR(addr));
        return;
    }
    if (n != 2) goto help;
    if (!strcmp(op, "disconnect") && (l->connecting || l->slc)) BTA_AgClose(l->ag);
    else if (!strcmp(op, "rssi") && l->slc) {
        esp_err_t rc = esp_bt_gap_read_rssi_delta(l->addr);
        if (rc != ESP_OK) printf("ERROR rssi %c rc=%d\n", side, rc);
    }
    else if (!strcmp(op, "start") && l->slc && l->index == BTM_INVALID_SCO_INDEX &&
             (peer->index == BTM_INVALID_SCO_INDEX || peer->audio)) BTA_AgAudioOpen(l->ag);
    else if (!strcmp(op, "stop") && l->audio) BTA_AgAudioClose(l->ag);
    else if (!strcmp(op, "tone") && l->audio && !peer->audio) l->tone = 4000;
    else goto help;
    return;
help:
    puts("Check state: scan | connect A xx:xx:xx:xx:xx:xx | start|tone|stop|disconnect|rssi A|B | esco base|auto");
}

static void run_command(void *ctx)
{
    do_command(ctx);
    free(ctx);
}

void gateway_command(const char *line)
{
    char *s = strdup(line);
    if (!s || !osi_thread_post(btu_get_current_thread(), run_command, s, 0, 0)) {
        free(s);
        puts("Command queue full");
    }
}

static void report(void *ctx)
{
    for (int i = 0; i < 2; i++) {
        link_t *l = &links[i];
        pcm_queue_t *q = &relay.from[i];
        diagnostic("STAT %c slc=%d audio=%d role=%u h=%04x rx=%u tx=%u done=%u bad=%u fail=%u signal=%u gap_ms=%lu q=%u peak=%u drop=%lu missing=%lu waiting=%u purged=%u "
                   "no_data=%u initial_bad=%u longest_bad=%u tone_samples=%u bursts=%u over100=%u\r\n",
               'A'+i, l->slc, l->audio, l->slc ? role(l) : 255, l->handle, l->rx, l->tx, l->done, l->bad,
               l->failed, l->signal, (unsigned long)l->max_gap, q->size, q->peak,
               (unsigned long)q->dropped, (unsigned long)q->missing, l->audio ? queued(l) : 0, l->purged,
               l->no_data, l->initial_bad, l->longest_bad, l->tone_samples, l->bursts, l->long_bursts);
    }
}

void gateway_status(void)
{
    osi_thread_post(btu_get_current_thread(), report, NULL, 0, 0);
}
