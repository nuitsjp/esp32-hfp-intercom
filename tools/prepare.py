"""Apply the intercom changes only to a dedicated ESP-IDF v5.5.6 checkout.

The SDK stays in the user's checkout. @line(N) selects an existing statement
from line N of the unmodified target at REV, before any edits or substitutions.
See docs/design.md for each change and NOTICE for the original credits.
The local edits and this script are provided under Apache-2.0. See LICENSE.
"""
from functools import cache
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[1]
SDK = Path(os.environ["IDF_PATH"]).resolve()
REV = "880a203ae603d08a94d06aa01e0d6761958e5e9e"
BT = "components/bt/host/bluedroid/"
SCO = "bta/hf_ag/bta_ag_sco.c"
changes = {}


def git(*args):
    return subprocess.check_output(["git", "-C", SDK, *args]).decode("utf8")


def digest(data):
    return hashlib.sha256(data).hexdigest()


@cache
def upstream(path):
    return git("show", REV + ":" + path)


def ag_line(path, number):
    return upstream(BT + path).splitlines()[number - 1].strip()


def edit(path, spans, per_link=False):
    path = BT + path if not path.startswith("components/") else path
    original = upstream(path)
    source = original.splitlines(keepends=True)
    lines = source.copy()

    def retained(match):
        return source[int(match[1]) - 1].strip()

    for start, end, code in spans:
        lines[start - 1] = re.sub(r"@line\(([1-9][0-9]*)\)", retained, code) + "\n"
        for pos in range(start, end):
            lines[pos] = ""
    if per_link:
        for i, line in enumerate(lines):
            if i < 2088 and ".param_updated" not in line and ".params" not in line:
                lines[i] = line.replace("bta_ag_cb.sco", "bta_ag_cb.links[p_scb - bta_ag_cb.scb]")
    changes[path] = (original, "/* Modified for two intercom peers. See tools/prepare.py. */\n" + "".join(lines))


# Single owner for the SCO index. Both connect and disconnect arrive on BTU.
LOOKUP = """
static tBTA_AG_SCB *ic_owner(UINT16 index)
{
    if (index >= BTM_MAX_SCO_LINKS) return NULL;
    for (int i = 0; i < BTA_AG_NUM_SCB; ++i) {
        tBTA_AG_SCB *s = &bta_ag_cb.scb[i];
        if (s->in_use && s->sco_idx == index) return s;
    }
    return NULL;
}
extern int ic_packet(const uint8_t *, uint16_t, int, unsigned, unsigned,
                     const uint8_t *, unsigned, int, uint8_t *);
extern void ic_sent(uint16_t, int);
extern void ic_lost(const uint8_t *);
extern void ic_debug(int, int, int, int, int);
"""


def packet():
    # Use the SDK sender's buffer sizing for the opposite peer's payload.
    allocate = ag_line(SCO, 1835).replace("p_buf2", "tx").replace("out_pkt_len", "size")
    return """
    tBTA_AG_SCB *s = ic_owner(sco_inx);
    if (s && s->svc_conn && s->conn_service == BTA_AG_HFP &&
        s->link_type == BTM_LINK_TYPE_ESCO && s->air_mode == BTM_SCO_AIR_MODE_TRANSPNT &&
        s->inuse_codec == BTA_AG_CODEC_MSBC && s->negotiated_codec == BTA_AG_CODEC_MSBC &&
        bta_ag_sco_is_open(s) && p_data->len >= HCI_SCO_PREAMBLE_SIZE) {
        uint16_t h = BTM_ReadScoHandle(sco_inx);
        uint8_t role;
        int actual = -1;
        if (BTM_GetRole(s->peer_addr, &role) == BTM_SUCCESS)
            actual = role == BTM_ROLE_MASTER ? 0 : role == BTM_ROLE_SLAVE ? 1 : -1;
        uint8_t *payload = p_data->data + p_data->offset + HCI_SCO_PREAMBLE_SIZE;
        unsigned n = p_data->len - HCI_SCO_PREAMBLE_SIZE;
        uint8_t out[BTM_MSBC_FRAME_SIZE];
        int size = ic_packet(s->peer_addr, h, actual, s->in_pkt_len, s->out_pkt_len,
                             payload, payload[-1] == n ? n : 0, status != BTM_SCO_DATA_CORRECT, out);
        if (size > 0 && (unsigned)size <= sizeof(out)) {
            """ + allocate + """
            int accepted = 0;
            if (tx) {
                tx->offset = BTA_AG_BUFF_OFFSET_MIN;
                tx->len = size;
                memcpy(tx->data + tx->offset, out, size);
                tBTM_STATUS result = BTM_WriteScoData(sco_inx, tx);
                accepted = result == BTM_SUCCESS || result == BTM_NO_RESOURCES;
            }
            ic_sent(h, accepted);
        }
    }
    osi_free(p_data);
"""


def prepare():
    if git("rev-parse", "HEAD").strip() != REV:
        raise SystemExit("Requires a dedicated ESP-IDF v5.5.6 checkout")
    expected = (ROOT / "docs/submodules.lock").read_text().splitlines()
    actual = git("submodule", "status", "--recursive").splitlines()
    if any(not line.startswith(" ") for line in actual) or [
            " ".join(line.split()[:2]) for line in actual] != expected:
        raise SystemExit("SDK submodule mismatch")
    edit("common/include/common/bt_target.h", [(154, 154, "#define BTM_MAX_SCO_LINKS_AG 2")])
    edit("btc/profile/std/include/btc_hf_ag.h", [(209, 209, "#define BTC_HF_NUM_CB 2")])
    edit("btc/profile/std/hf_ag/btc_hf_ag.c", [
        (52, 52, "#define BTC_HF_SERVICES (BTA_HFP_SERVICE_MASK)"),
        (1368, 1368, "        if (idx != BTC_HF_NUM_CB - 1) break;\n        @line(1368)"),
        (1507, 1511, ""),  # No automatic voice recognition audio.
    ])
    edit("bta/hf_ag/include/bta_ag_int.h", [
        (59, 59, "#define BTA_AG_NUM_SCB 2"),
        (366, 366, "    tBTA_AG_SCO_CB sco, links[BTA_AG_NUM_SCB];"),
    ])
    edit("bta/hf_ag/bta_ag_main.c", [(793, 793, ""), (796, 796, "")])
    edit("bta/hf_ag/bta_ag_act.c", [
        # Preserve the initiator's role when opening either outgoing control.
        (215, 215, """    L2CA_SetDesireRole(L2CAP_ROLE_DISALLOW_SWITCH);
    bta_sys_clear_default_policy(BTA_ID_AG, HCI_ENABLE_MASTER_SLAVE_SWITCH);"""),
        (352, 352, "    p_scb->negotiated_codec = BTA_AG_CODEC_NONE;\n#endif"),
        (386, 386, "    p_scb->negotiated_codec = BTA_AG_CODEC_NONE;"),
    ])
    edit("bta/hf_ag/bta_ag_cmd.c", [
        # Reject automatic audio requests. Reset the negotiated codec on an update.
        (1231, 1232, "            @line(1237)"),
        (1168, 1168, "                p_scb->negotiated_codec = BTA_AG_CODEC_NONE;\n                @line(1168)"),
        (1219, 1219, """            if (codec_type == BTA_AG_CODEC_MSBC && codec_type == codec_sent &&
                bta_ag_cb.sco.state == BTA_AG_SCO_CODEC_ST) {
                p_scb->negotiated_codec = codec_type;"""),
        (1222, 1222, """                p_scb->negotiated_codec = BTA_AG_CODEC_NONE;
                @line(1222)"""),
    ], True)
    # Reuse the listener test, but reject a stale owner before dereferencing it.
    listening = ag_line(SCO, 1705).removeprefix("if (").removesuffix("||").strip()
    stop_timer = ag_line("bta/hf_ag/bta_ag_act.c", 399)
    edit(SCO, [
        # Restore the listener and signal close on a failed outgoing request.
        (715, 715, """    else if (is_orig) {
        @line(388)
        @line(326)
        @line(441)
        @line(764)
    }"""),
        (762, 764, ""),
        # Keep shutdown, and set opening state before starting the link.
        (910, 914, "                    @line(913)"),
        (946, 947, """                    @line(947)
                    @line(946)"""),
        (963, 967, "                    @line(966)"),
        # Cancel pending negotiation and notify only this peer.
        (971, 972, f"""                    {stop_timer}
                    @line(908)
                    @line(972)
                    @line(764)"""),
        (1311, 1319, "                    @line(1314)"),
        (1345, 1352, "                    @line(1347)"),
        (1512, 1513, """    else if (bta_ag_cb.sco.state == BTA_AG_SCO_CODEC_ST) {
        p_scb->negotiated_codec = BTA_AG_CODEC_NONE;
        @line(1513)
    }"""),
        (42, 42, LOOKUP),
        (208, 208, """        ic_debug(2, sco_data.link_type, sco_data.air_mode, sco_data.rx_pkt_len, sco_data.tx_pkt_len);
        ic_debug(15, handle, sco_data.tx_interval, sco_data.retrans_window, 0);"""),
        (614, 614, "    if (is_orig) ic_debug(3, esco_codec, p_scb->negotiated_codec, codec_index, p_scb->peer_version);"),
        (703, 703, "    ic_debug(4, is_orig, status, p_scb->sco_idx, bta_ag_scb_to_idx(p_scb));"),
        (782, 782, "    ic_debug(1, p_scb->sco_codec, p_scb->peer_features, p_scb->peer_codecs, p_scb->negotiated_codec);"),
        (1590, 1590, "    ic_debug(5, p_scb->inuse_codec, p_scb->negotiated_codec, p_scb->link_type, p_scb->air_mode);"),
        (182, 182, "    tBTA_AG_SCB *p_scb = ic_owner(sco_idx);\n    if (!p_scb) { BTM_RemoveSco(sco_idx); return; }"),
        (188, 200, "    handle = p_scb->svc_conn ? bta_ag_scb_to_idx(p_scb) : 0;"),
        (204, 204, "        if (BTM_ReadEScoLinkParms(sco_idx, &sco_data) != BTM_SUCCESS) {"),
        (255, 272, f"""    tBTA_AG_SCB *p_scb = ic_owner(sco_idx);
    if (!p_scb || {listening} ||
        bta_ag_cb.sco.p_curr_scb != p_scb) return;
    ic_lost(p_scb->peer_addr);
    handle = bta_ag_scb_to_idx(p_scb);"""),
        (276, 308, "        @line(1771)"),
        (346, 352, packet()),
        # Retain the inbound request check and the SDK's rejection response.
        (408, 453, """    @line(413) {
        @line(451)
    }"""),
        (615, 615, """#ifdef CONFIG_INTERCOM_PROBE
    if (is_orig) {
        uint8_t role;
        int actual = BTM_GetRole(p_scb->peer_addr, &role) == BTM_SUCCESS ? (int)role : -1;
        ic_debug(13, bta_ag_scb_to_idx(p_scb), actual, p_scb->negotiated_codec, 0);
    }
#endif"""),
        (616, 616, """    if (is_orig && (esco_codec != BTA_AG_CODEC_MSBC ||
                    p_scb->negotiated_codec != BTA_AG_CODEC_MSBC)) {
        @line(764)
        return;
    }
    if (is_orig)"""),
        (783, 785, """    if (p_scb->sco_codec != BTA_AG_CODEC_MSBC ||
        !(p_scb->peer_features & BTA_AG_PEER_FEAT_CODEC)) {
        @line(761)
        return;
    }
    if (p_scb->negotiated_codec != BTA_AG_CODEC_MSBC || p_scb->codec_updated)"""),
        (1586, 1586, ""),
        (1591, 1591, """    if (p_scb->inuse_codec == BTA_AG_CODEC_MSBC &&
        p_scb->negotiated_codec == BTA_AG_CODEC_MSBC &&
        p_scb->link_type == BTM_LINK_TYPE_ESCO && p_scb->air_mode == BTM_SCO_AIR_MODE_TRANSPNT) {"""),
    ], True)
    edit("stack/btm/btm_sco.c", [
        (297, 297, """}
extern void ic_debug(int, int, int, int, int);
#ifdef CONFIG_INTERCOM_PROBE
static unsigned ic_full[BTM_MAX_SCO_LINKS];
#endif
static void ic_return_slots(tSCO_CONN *link)
{
    tSCO_CB *cb = &btm_cb.sco_cb;
    unsigned free_slots = cb->xmit_window_size + link->sent_not_acked;
    cb->xmit_window_size = free_slots < cb->num_lm_sco_bufs ? free_slots : cb->num_lm_sco_bufs;
    link->sent_not_acked = 0;
}"""),
        # A shared pool of four was observed to split 3:1 after reconnect.
        # Reserve each link's share even while only the first is clocking.
        (315, 315, """    while (p_cb->xmit_window_size &&
           p_ccb->sent_not_acked < p_cb->num_lm_sco_bufs / BTM_MAX_SCO_LINKS)"""),
        (1110, 1110, """    ic_debug(6, hci_status, hci_handle, btm_cb.sco_cb.xmit_window_size,
             btm_cb.sco_cb.num_lm_sco_bufs);"""),
        (1120, 1120, """                if (p->is_orig && hci_status == HCI_ERR_MAX_NUM_OF_SCOS) {
                    extern void ic_sync_full(const uint8_t *);
                    ic_sync_full(p->esco.data.bd_addr);
                }"""),
        (1153, 1153, """            @line(1153)
#ifdef CONFIG_INTERCOM_PROBE
            ic_full[xx] = 0;
#endif"""),
        (579, 579, """#ifdef CONFIG_INTERCOM_PROBE
                if (!(ic_full[sco_inx]++ % 256)) {
                    ic_debug(9, p_ccb->hci_handle, btm_cb.sco_cb.xmit_window_size,
                             btm_cb.sco_cb.num_lm_sco_bufs, sco_inx);
                    for (int i = 0; i < BTM_MAX_SCO_LINKS; ++i) {
                        tSCO_CONN *entry = &btm_cb.sco_cb.sco_db[i];
                        if (entry->state == SCO_ST_CONNECTED)
                            ic_debug(10, entry->hci_handle, entry->sent_not_acked,
                                     fixed_queue_length(entry->xmit_data_q), i);
                    }
                }
#endif"""),
        (1303, 1303, """            ic_debug(11, hci_handle, btm_cb.sco_cb.xmit_window_size,
                     p->sent_not_acked, xx);
            @line(1303)"""),
        # Return slots and invalidate the handle on ACL loss as on a normal close.
        (1306, 1311, "            ic_return_slots(p);"),
        (1351, 1351, """                ic_debug(12, p->hci_handle, btm_cb.sco_cb.xmit_window_size,
                         p->sent_not_acked, xx);
                ic_return_slots(p);
                @line(1313)
                @line(1314)"""),
        (366, 366, """            extern void ic_completed(uint16_t, unsigned);
            ic_completed(handle, num_sent);
            @line(366)"""),
        (570, 570, "            if (fixed_queue_length(p_ccb->xmit_data_q) < 2) {"),
    ])
    # Only the address confirmed on the two-button panel may obtain a new key.
    edit("stack/btm/btm_sec.c", [
        (3434, 3434, """    extern int ic_pair_allowed(const uint8_t *);
    if (btm_cb.pairing_disabled || !ic_pair_allowed(evt_data.bd_addr)) {"""),
        (5202, 5202, """    extern int ic_pair_allowed(const uint8_t *);
    if (!ic_pair_allowed(p_bda) || !memcmp(p_bda, local_bd_addr, BD_ADDR_LEN)) {"""),
    ])
    edit("btc/core/btc_dm.c", [
        (395, 395, """        extern int ic_pair_allowed(const uint8_t *);
        if (ic_pair_allowed(bd_addr.address)) {"""),
        (434, 434, "            /* Keep existing bonds on authentication failure. */"),
    ])
    # Do not write a freshly loaded (possibly empty) key database on startup.
    # A key present only in RAM must never count as a successful registration.
    edit("btc/core/btc_config.c", [(102, 104, "")])
    edit("components/bt/common/osi/config.c", [
        (587, 587, """    extern void ic_bond_error(void);
    ic_bond_error();
    @line(587)"""),
    ])
    # Do not replace user changes. The stamp identifies our own previous output.
    stamp = SDK / ".git/intercom.json"
    previous = json.loads(stamp.read_text()) if stamp.exists() else {}
    for path, (original, modified) in changes.items():
        existing = (SDK / path).read_text(encoding="utf8")
        if existing not in (original, modified) and digest(existing.encode()) != previous.get(path):
            raise SystemExit("Local changes in " + path)
    hashes = {}
    for path, (_, modified) in changes.items():
        if (SDK / path).read_text(encoding="utf8") != modified:
            (SDK / path).write_bytes(modified.encode())
        hashes[path] = digest(modified.encode())
    stamp.write_text(json.dumps(hashes, indent=2))

    # Extract the SDK zero signal for local builds only. Never ship this header.
    plc = upstream(BT + "external/sbc/plc/sbc_plc.c")
    values = re.search(r"indices0\[\]\s*=\s*\{([^}]+)\}", plc).group(1)
    data = bytes(int(x.strip(), 16) for x in values.split(","))
    if len(data) != 57:
        raise SystemExit(f"Unexpected zero frame size: {len(data)}")
    out = ROOT / "generated"
    out.mkdir(exist_ok=True)
    (out / "silence.h").write_text(
        "/* ESP-IDF external/sbc/plc/sbc_plc.c, Espressif Systems (Shanghai) CO LTD\n"
        " * Copyright 2015-2021, SPDX-License-Identifier: Apache-2.0. Extracted indices0. */\n"
        "static const unsigned char silence[] = {" + values + "};\n")
    print(f"Prepared {REV}, {len(changes)} SDK changes, zero frame SHA256 {digest(data)}")


if __name__ == "__main__":
    prepare()
    # All build variants use the generated mSBC notifications.
    from vectors import generate
    generate()
