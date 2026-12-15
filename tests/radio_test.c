// Use the pinned SDK's actual GAP and HFP callback structures on the host.
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
typedef int esp_err_t;
enum { ESP_OK, ESP_ERR_NO_MEM, ESP_BT_MODE_CLASSIC_BT };
#include "radio.h"
#include "esp_bt_main.h"
#include "esp_gap_bt_api.h"
#include "esp_hf_ag_api.h"

static uint32_t now;
static int stops, accepted;
static bool full, unavailable;
static Event item;
typedef int portMUX_TYPE;
typedef int QueueHandle_t;
typedef int esp_bt_controller_config_t;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(x) assert(++*(x)==1)
#define portEXIT_CRITICAL(x) assert(--*(x)==0)
#define BT_CONTROLLER_INIT_CONFIG_DEFAULT() 1
#define esp_bt_controller_init(cfg) (*(cfg) == 1 ? ESP_OK : -1)
#define esp_bt_controller_enable(mode) ((mode) == ESP_BT_MODE_CLASSIC_BT ? ESP_OK : -1)
#define esp_bluedroid_init_with_cfg(cfg) ((cfg)->ssp_en ? ESP_OK : -1)
#define esp_bluedroid_enable() ESP_OK
#define esp_bt_gap_register_callback(cb) ((void)(cb), ESP_OK)
#define esp_bt_gap_set_security_param(k,v,n) ((k)==ESP_BT_SP_IOCAP_MODE && *(v)==ESP_BT_IO_CAP_NONE && (n)==1 ? ESP_OK : -1)
#define esp_bt_gap_set_page_timeout(t) ((t) == 0x4000 ? ESP_OK : -1)
#define esp_hf_ag_register_callback(cb) ((void)(cb), ESP_OK)
#define esp_hf_ag_init() ESP_OK
#define esp_hf_ag_cind_response(...) ((void)0)
#define esp_hf_ag_cops_response(...) ((void)0)
#define esp_hf_ag_clcc_response(...) ((void)0)
#define esp_hf_ag_cnum_response(...) ((void)0)
#define esp_hf_ag_unknown_at_send(...) ((void)0)
#define esp_bt_gap_ssp_passkey_reply(a,ok,key) assert(!(ok) && !(key))
#define esp_bt_gap_pin_reply(a,ok,n,key) assert(!(ok) && !(n) && !(key)[0])
#define esp_bt_gap_ssp_confirm_reply(a,ok) (accepted = (ok))
#define esp_bt_gap_set_scan_mode(conn,disc) (unavailable = (conn) == ESP_BT_NON_CONNECTABLE && (disc) == ESP_BT_NON_DISCOVERABLE, ESP_OK)

uint32_t clock_ms(void) { return now; }
void audio_stop(void) { ++stops; }
static int xQueueCreate(int n, size_t size) { assert(n == 24 && size == sizeof item); return 1; }
static int xQueueSend(int q, const Event *e, int delay)
{
    assert(q && !delay);
    if (full) return 0;
    item = *e;
    full = true;
    return 1;
}
static int xQueueReceive(int q, Event *e, int delay)
{
    assert(q && !delay);
    if (!full) return 0;
    *e = item;
    full = false;
    return 1;
}

#include "../main/radio.c"

int main(void)
{
    Event e;
    assert(!radio_next(&e));
    assert(radio_start() == ESP_OK && unavailable);
    esp_bd_addr_t a = {11, 0, 0, 0, 0, 5};
    esp_bt_gap_cb_param_t g = {.cfm_req.bda = {11, 0, 0, 0, 0, 5}};
    gap(ESP_BT_GAP_CFM_REQ_EVT, &g);
    assert(!accepted);
    now = UINT32_MAX - 5000;
    pair_window(a);
    gap(ESP_BT_GAP_CFM_REQ_EVT, &g);
    assert(accepted);
    ++g.cfm_req.bda[5];
    gap(ESP_BT_GAP_CFM_REQ_EVT, &g); assert(!accepted);
    gap(ESP_BT_GAP_KEY_REQ_EVT, &g);
    gap(ESP_BT_GAP_PIN_REQ_EVT, &g);
    now += 29999; assert(ic_pair_allowed(a));
    ++now; assert(!ic_pair_allowed(a));
    pair_window(NULL);

    int8_t rssi = -48;
    uint8_t eir[] = {3,ESP_BT_EIR_TYPE_CMPL_16BITS_UUID,0x1e,0x11,
                     5,ESP_BT_EIR_TYPE_SHORT_LOCAL_NAME,'a','b','c','d',
                     7,ESP_BT_EIR_TYPE_CMPL_LOCAL_NAME,' ','b','t','-','8',' ',
                     99,ESP_BT_EIR_TYPE_CMPL_LOCAL_NAME,'x'};
    esp_bt_gap_dev_prop_t props[] = {
        {.type = ESP_BT_GAP_DEV_PROP_EIR, .val = eir, .len = sizeof eir},
        {.type = ESP_BT_GAP_DEV_PROP_RSSI, .val = &rssi, .len = 1},
    };
    g = (esp_bt_gap_cb_param_t){.disc_res={.bda={23}, .num_prop=2, .prop=props}};
    gap(ESP_BT_GAP_DISC_RES_EVT, &g);
    assert(radio_next(&e) && e.kind == FOUND && e.addr[0] == 23 && e.value == -48);
    assert(!strcmp(e.name,"BT-8") && e.hfp);
    char name[] = "ab_+\xe3\x81\x82" "123456789";
    props[0] = (esp_bt_gap_dev_prop_t){.type=ESP_BT_GAP_DEV_PROP_BDNAME, .val=name, .len=sizeof name-1};
    g.disc_res.num_prop = 1;
    gap(ESP_BT_GAP_DISC_RES_EVT, &g);
    assert(radio_next(&e) && e.value == 127 && !strcmp(e.name,"AB?+?123456"));

    g = (esp_bt_gap_cb_param_t){.disc_st_chg.state = ESP_BT_GAP_DISCOVERY_STOPPED};
    gap(ESP_BT_GAP_DISC_STATE_CHANGED_EVT, &g);
    assert(radio_next(&e) && e.kind == SCAN_END);
    g = (esp_bt_gap_cb_param_t){.auth_cmpl={.bda={23}, .stat=ESP_BT_STATUS_SUCCESS}};
    gap(ESP_BT_GAP_AUTH_CMPL_EVT, &g);
    assert(radio_next(&e) && e.kind == AUTH && e.addr[0] == 23 && !e.value);
    g = (esp_bt_gap_cb_param_t){.remove_bond_dev_cmpl={.bda={22}, .status=ESP_BT_STATUS_SUCCESS}};
    gap(ESP_BT_GAP_REMOVE_BOND_DEV_COMPLETE_EVT, &g);
    assert(radio_next(&e) && e.kind == REMOVE && e.addr[0] == 22 && !e.value);
    esp_hf_cb_param_t h = {.conn_stat={.remote_bda={23},.state=ESP_HF_CONNECTION_STATE_CONNECTED}};
    hf(ESP_HF_CONNECTION_STATE_EVT, &h);
    assert(!radio_next(&e)); // RFCOMM alone is not a service-level connection.
    h.conn_stat.state = ESP_HF_CONNECTION_STATE_SLC_CONNECTED;
    hf(ESP_HF_CONNECTION_STATE_EVT, &h);
    assert(radio_next(&e) && e.kind == CONTROL && e.value == ESP_HF_CONNECTION_STATE_SLC_CONNECTED);
    h = (esp_hf_cb_param_t){.audio_stat={.remote_addr={23},.sync_conn_handle=47}};
    for (int state = ESP_HF_AUDIO_STATE_DISCONNECTED; state <= ESP_HF_AUDIO_STATE_CONNECTED_MSBC; ++state) {
        h.audio_stat.state = state;
        hf(ESP_HF_AUDIO_STATE_EVT, &h);
        if (state == ESP_HF_AUDIO_STATE_CONNECTING) assert(!radio_next(&e));
        else assert(radio_next(&e) && e.kind == AUDIO_EVENT && e.value == state &&
                    e.handle == 47 && e.addr[0] == 23);
    }
    puts("PASS GAP/HFP callbacks: discovery, AUTH, key removal, SLC, CVSD, mSBC and disconnect");

    esp_hf_cb_param_t p = {.volume_control={.remote_addr={7},.type=ESP_HF_VOLUME_TYPE_MIC,.volume=3}};
    hf(ESP_HF_VOLUME_CONTROL_EVT, &p); assert(!radio_next(&e));
    p.volume_control.type = ESP_HF_VOLUME_TYPE_SPK;
    for (int i = -1; i <= 16; ++i) {
        p.volume_control.volume = i;
        hf(ESP_HF_VOLUME_CONTROL_EVT, &p);
        if (i < 0 || i > 15) assert(!radio_next(&e));
        else assert(radio_next(&e) && e.kind == SPEAKER && e.value == i && e.addr[0] == 7);
    }
    pair_window(a);
    ic_bond_error();
    assert(radio_next(&e) && e.kind == BOND_ERROR);
    ic_sync_full(a); ic_sync_full(a);
    assert(stops == 1 && !ic_pair_allowed(a) && radio_next(&e) && e.kind == STOP);
    assert(!guard);
    puts("PASS radio: SSP address/window, non-discoverable, EIR/BDNAME, speaker filter, overflow");
}
