#include "radio.h"
#include "audio.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_gap_bt_api.h"
#include "esp_hf_ag_api.h"
#include "esp_partition.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include <string.h>
#include <stdatomic.h>

static QueueHandle_t events;
static atomic_bool overflow;
#ifdef CONFIG_INTERCOM_LAB
static portMUX_TYPE guard = portMUX_INITIALIZER_UNLOCKED;
static esp_bd_addr_t selected;
static bool pairing;
static uint32_t opened;
#endif

void pair_window(const uint8_t *addr)
{
#ifdef CONFIG_INTERCOM_LAB
    portENTER_CRITICAL(&guard);
    pairing = addr != NULL;
    if (pairing) memcpy(selected, addr, sizeof selected);
    else memset(selected, 0, sizeof selected);
    opened = clock_ms();
    portEXIT_CRITICAL(&guard);
#endif
}

int ic_pair_allowed(const uint8_t *addr)
{
#ifdef CONFIG_INTERCOM_LAB
    portENTER_CRITICAL(&guard);
    bool ok = pairing && clock_ms() - opened < 30000 && !memcmp(selected, addr, sizeof selected);
    portEXIT_CRITICAL(&guard);
    return ok;
#else
    return 0;
#endif
}

static void post(Kind kind, const uint8_t *addr, int value, uint16_t handle)
{
    Event e = {.kind = kind, .value = value, .handle = handle};
    if (addr) memcpy(e.addr, addr, sizeof e.addr);
    if (!xQueueSend(events, &e, 0)) {
        atomic_store(&overflow, true);
        audio_stop();
        pair_window(NULL);
    }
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

static void gap(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *p)
{
    switch (event) {
    case ESP_BT_GAP_ACL_CONN_CMPL_STAT_EVT:
        post(ACL_UP, p->acl_conn_cmpl_stat.bda, p->acl_conn_cmpl_stat.stat, 0);
        break;
    case ESP_BT_GAP_ACL_DISCONN_CMPL_STAT_EVT:
        post(ACL_DOWN, p->acl_disconn_cmpl_stat.bda, p->acl_disconn_cmpl_stat.reason, 0);
        break;
    case ESP_BT_GAP_READ_REMOTE_NAME_EVT:
        post(NAME, p->read_rmt_name.bda, p->read_rmt_name.stat == ESP_BT_STATUS_SUCCESS ?
            model(p->read_rmt_name.rmt_name, sizeof p->read_rmt_name.rmt_name) : -1, p->read_rmt_name.stat);
        break;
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
#ifdef CONFIG_INTERCOM_LAB
    case ESP_BT_GAP_DISC_RES_EVT:
        for (int i = 0; i < p->disc_res.num_prop; i++) {
            esp_bt_gap_dev_prop_t *prop = &p->disc_res.prop[i];
            int side = -1;
            if (prop->type == ESP_BT_GAP_DEV_PROP_BDNAME && prop->len > 0)
                side = model(prop->val, prop->len);
            if (prop->type == ESP_BT_GAP_DEV_PROP_EIR) {
                uint8_t n = 0;
                uint8_t *name = esp_bt_gap_resolve_eir_data(prop->val, ESP_BT_EIR_TYPE_CMPL_LOCAL_NAME, &n);
                side = model(name, n);
            }
            if (side >= 0) post(FOUND, p->disc_res.bda, side, 0);
        }
        break;
    case ESP_BT_GAP_DISC_STATE_CHANGED_EVT:
        if (p->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STOPPED) post(SCAN_END, NULL, 0, 0);
        break;
    case ESP_BT_GAP_REMOVE_BOND_DEV_COMPLETE_EVT:
        post(REMOVE, p->remove_bond_dev_cmpl.bda, p->remove_bond_dev_cmpl.status, 0);
        break;
#endif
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
    static esp_partition_t nvs;
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                        ESP_PARTITION_SUBTYPE_DATA_NVS, "nvs");
    if (!p || p->address != 0x3e0000 || p->size != 0x10000) return ESP_ERR_INVALID_SIZE;
    nvs = *p;
#ifndef CONFIG_INTERCOM_LAB
    nvs.readonly = true;
#endif
    CHECK(nvs_flash_init_partition_ptr(&nvs));
    events = xQueueCreate(24, sizeof(Event));
    if (!events) return ESP_ERR_NO_MEM;
    esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    CHECK(esp_bt_controller_init(&cfg));
    CHECK(esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT));
    esp_bluedroid_config_t host = BT_BLUEDROID_INIT_CONFIG_DEFAULT();
    CHECK(esp_bluedroid_init_with_cfg(&host));
    CHECK(esp_bluedroid_enable());
    CHECK(esp_bt_gap_register_callback(gap));
    CHECK(esp_bt_gap_set_scan_mode(ESP_BT_NON_CONNECTABLE, ESP_BT_NON_DISCOVERABLE));
    CHECK(esp_bt_gap_set_page_timeout(0x4000));
    CHECK(esp_hf_ag_register_callback(hf));
    return esp_hf_ag_init();
}
