#include "radio.h"
#include "audio.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_gap_bt_api.h"
#include "esp_hf_ag_api.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include <string.h>
#include <stdatomic.h>

static QueueHandle_t events;
static atomic_bool overflow;
static portMUX_TYPE guard = portMUX_INITIALIZER_UNLOCKED;
static esp_bd_addr_t selected;
static bool pairing;
static uint32_t opened;

void pair_window(const uint8_t *addr)
{
    portENTER_CRITICAL(&guard);
    pairing = addr != NULL;
    if (pairing) memcpy(selected, addr, sizeof selected);
    else memset(selected, 0, sizeof selected);
    opened = clock_ms();
    portEXIT_CRITICAL(&guard);
}

int ic_pair_allowed(const uint8_t *addr)
{
    portENTER_CRITICAL(&guard);
    bool ok = pairing && clock_ms() - opened < 30000 && !memcmp(selected, addr, sizeof selected);
    portEXIT_CRITICAL(&guard);
    return ok;
}

static void enqueue(const Event *e)
{
    if (!xQueueSend(events, e, 0)) {
        atomic_store(&overflow, true);
        audio_stop();
        pair_window(NULL);
    }
}

static void post(Kind kind, const uint8_t *addr, int value, uint16_t handle)
{
    Event e = {.kind = kind, .value = value, .handle = handle};
    if (addr) memcpy(e.addr, addr, sizeof e.addr);
    enqueue(&e);
}

void ic_bond_error(void)
{
    post(BOND_ERROR, NULL, 0, 0);
}

void ic_sync_full(const uint8_t *addr)
{
    post(SYNC_FULL, addr, 0, 0);
}

bool radio_next(Event *e)
{
    if (!events) return false;
    if (atomic_exchange(&overflow, false)) {
        *e = (Event){.kind=STOP};
        return true;
    }
    return xQueueReceive(events, e, 0);
}

static void display_name(char *out, const uint8_t *name, int len)
{
    int n = 0;
    for (int j = 0; j < len && name[j] && n < NAME_LEN; ++j) {
        unsigned c = name[j];
        if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
        if ((c & 0xc0) == 0x80) continue; // UTF-8 continuation byte
        if (c == ' ' && !n) continue;
        out[n++] = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                   strchr(" -+/:.?=[]", c) ? (char)c : '?';
    }
    while (n && out[n-1] == ' ') --n;
    out[n] = 0;
}

static void discovered(const esp_bt_gap_cb_param_t *p)
{
    // Inquiry and remote-name updates for the same address can be separate.
    Event e = {.kind = FOUND, .value = 127};
    memcpy(e.addr, p->disc_res.bda, sizeof e.addr);
    for (int i = 0; i < p->disc_res.num_prop; ++i) {
        const esp_bt_gap_dev_prop_t *prop = &p->disc_res.prop[i];
        const uint8_t *b = prop->val;
        int len = prop->len;
        if (prop->type == ESP_BT_GAP_DEV_PROP_BDNAME)
            display_name(e.name, b, len);
        if (prop->type == ESP_BT_GAP_DEV_PROP_RSSI && len == 1)
            e.value = (int8_t)b[0];
        if (prop->type != ESP_BT_GAP_DEV_PROP_EIR) continue;
        for (int j = 0; j < len && b[j] && j + b[j] < len; j += b[j] + 1) {
            int type = b[j+1], size = b[j] - 1;
            const uint8_t *data = b + j + 2;
            if (type == ESP_BT_EIR_TYPE_CMPL_LOCAL_NAME ||
                (type == ESP_BT_EIR_TYPE_SHORT_LOCAL_NAME && !e.name[0]))
                display_name(e.name, data, size);
            if (type == ESP_BT_EIR_TYPE_CMPL_16BITS_UUID ||
                type == ESP_BT_EIR_TYPE_INCMPL_16BITS_UUID)
                for (int k = 0; k+1 < size; k += 2)
                    if (data[k] == 0x1e && data[k+1] == 0x11) e.hfp = true;
        }
    }
    enqueue(&e);
}

static void gap(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *p)
{
    switch (event) {
#ifdef CONFIG_INTERCOM_PROBE
    // Only EV 7 consumes these. Control and audio use the HFP events below.
    case ESP_BT_GAP_ACL_CONN_CMPL_STAT_EVT:
        post(ACL_UP, p->acl_conn_cmpl_stat.bda, p->acl_conn_cmpl_stat.stat, 0);
        break;
    case ESP_BT_GAP_ACL_DISCONN_CMPL_STAT_EVT:
        post(ACL_DOWN, p->acl_disconn_cmpl_stat.bda, p->acl_disconn_cmpl_stat.reason, 0);
        break;
#endif
    case ESP_BT_GAP_PIN_REQ_EVT: {
        esp_bt_pin_code_t unused = {0};
        esp_bt_gap_pin_reply(p->pin_req.bda, false, 0, unused);
        break;
    }
    case ESP_BT_GAP_KEY_REQ_EVT:
        esp_bt_gap_ssp_passkey_reply(p->key_req.bda, false, 0);
        break;
    case ESP_BT_GAP_CFM_REQ_EVT:
        esp_bt_gap_ssp_confirm_reply(p->cfm_req.bda, ic_pair_allowed(p->cfm_req.bda));
        break;
    case ESP_BT_GAP_AUTH_CMPL_EVT:
        post(AUTH, p->auth_cmpl.bda, p->auth_cmpl.stat, 0);
        break;
    case ESP_BT_GAP_DISC_RES_EVT:
        discovered(p);
        break;
    case ESP_BT_GAP_DISC_STATE_CHANGED_EVT:
        if (p->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STOPPED) post(SCAN_END, NULL, 0, 0);
        break;
    case ESP_BT_GAP_REMOVE_BOND_DEV_COMPLETE_EVT:
        post(REMOVE, p->remove_bond_dev_cmpl.bda, p->remove_bond_dev_cmpl.status, 0);
        break;
    default: break;
    }
}

static void hf(esp_hf_cb_event_t event, esp_hf_cb_param_t *p)
{
    switch (event) {
    case ESP_HF_PROF_STATE_EVT:
        post(PROFILE, NULL, p->prof_stat.state, 0);
        break;
    case ESP_HF_CONNECTION_STATE_EVT:
        if (p->conn_stat.state == ESP_HF_CONNECTION_STATE_DISCONNECTED ||
            p->conn_stat.state == ESP_HF_CONNECTION_STATE_SLC_CONNECTED)
            post(CONTROL, p->conn_stat.remote_bda, p->conn_stat.state, 0);
        break;
    case ESP_HF_AUDIO_STATE_EVT:
        if (p->audio_stat.state != ESP_HF_AUDIO_STATE_CONNECTING)
            post(AUDIO_EVENT, p->audio_stat.remote_addr, p->audio_stat.state,
                 p->audio_stat.sync_conn_handle);
        break;
    case ESP_HF_VOLUME_CONTROL_EVT:
        if (p->volume_control.type == ESP_HF_VOLUME_TYPE_SPK &&
            (unsigned)p->volume_control.volume <= MAX_VOLUME)
            post(SPEAKER, p->volume_control.remote_addr, p->volume_control.volume, 0);
        break;
    case ESP_HF_CIND_RESPONSE_EVT:
        esp_hf_ag_cind_response(p->cind_rep.remote_addr, ESP_HF_CALL_STATUS_NO_CALLS,
            ESP_HF_CALL_SETUP_STATUS_IDLE, ESP_HF_NETWORK_STATE_NOT_AVAILABLE, 0,
            ESP_HF_ROAMING_STATUS_INACTIVE, 5, ESP_HF_CALL_HELD_STATUS_NONE);
        break;
    case ESP_HF_COPS_RESPONSE_EVT:
        esp_hf_ag_cops_response(p->cops_rep.remote_addr, "Intercom");
        break;
    case ESP_HF_CLCC_RESPONSE_EVT:
        esp_hf_ag_clcc_response(p->clcc_rep.remote_addr, 0, ESP_HF_CURRENT_CALL_DIRECTION_OUTGOING,
            ESP_HF_CURRENT_CALL_STATUS_ACTIVE, ESP_HF_CURRENT_CALL_MODE_VOICE,
            ESP_HF_CURRENT_CALL_MPTY_TYPE_SINGLE, "", ESP_HF_CALL_ADDR_TYPE_UNKNOWN);
        break;
    case ESP_HF_CNUM_RESPONSE_EVT:
        esp_hf_ag_cnum_response(p->cnum_rep.remote_addr, "", ESP_HF_CALL_ADDR_TYPE_UNKNOWN, 0);
        break;
    case ESP_HF_UNAT_RESPONSE_EVT:
        esp_hf_ag_unknown_at_send(p->unat_rep.remote_addr, NULL);
        break;
    default: break;
    }
}

#define CHECK(expr) do { esp_err_t err = (expr); if (err != ESP_OK) return err; } while (0)

esp_err_t radio_start(void)
{
    events = xQueueCreate(24, sizeof(Event));
    if (!events) return ESP_ERR_NO_MEM;
    esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    CHECK(esp_bt_controller_init(&cfg));
    CHECK(esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT));
    esp_bluedroid_config_t host = BT_BLUEDROID_INIT_CONFIG_DEFAULT();
    CHECK(esp_bluedroid_init_with_cfg(&host));
    CHECK(esp_bluedroid_enable());
    CHECK(esp_bt_gap_register_callback(gap));
    uint8_t capability = ESP_BT_IO_CAP_NONE;
    CHECK(esp_bt_gap_set_security_param(ESP_BT_SP_IOCAP_MODE, &capability, sizeof capability));
    CHECK(esp_bt_gap_set_scan_mode(ESP_BT_NON_CONNECTABLE, ESP_BT_NON_DISCOVERABLE));
    CHECK(esp_bt_gap_set_page_timeout(0x4000));
    CHECK(esp_hf_ag_register_callback(hf));
    return esp_hf_ag_init();
}
