// Read-only BH1098G OTA handshake. No image, partition or update commands.
#include "BluetoothOtaProbe.h"
#include "sdkconfig.h"
#if CONFIG_BT_NIMBLE_ENABLED
#include <string.h>
#include <strings.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nimble/nimble_port.h"
#include "host/ble_hs.h"
#include "host/util/util.h"

#define TAG "BtOtaProbe"
// NimBLE stores 128-bit UUIDs least significant byte first.
#define OTA_UUID(n) BLE_UUID128_INIT(0,0,0,0,0,0,0,0xb0,0,0x40,0x51,0x04,n,0xff,0,0xf0)
static const ble_uuid128_t service = OTA_UUID(0xc0);
static const ble_uuid128_t identify = OTA_UUID(0xc1);
static const ble_uuid128_t block = OTA_UUID(0xc2);

// Only the NimBLE host task advances the protocol. The settings worker waits
// for completion and joins the host before copying results or reusing state.
static struct {
    bt_ota_probe_t report;
    char name[64];
    SemaphoreHandle_t done, exited;
    ble_addr_t peer;
    unsigned reports, responses, named, vendor, malformed;
    int strongest;
    uint8_t own_type, matches, properties;
    uint16_t first, last, tx, rx, rx_end, cccd;
    bool pairing, queried, finished, started;
    esp_err_t result;
} probe;

static void finish(esp_err_t result, int status)
{
    if (probe.finished) return;
    probe.finished = true;
    probe.result = result;
    probe.report.status = status;
    xSemaphoreGive(probe.done);
}

static int check(int status)
{
    if (status) finish(ESP_FAIL, status);
    return 0;
}

static int subscribed(uint16_t conn, const struct ble_gatt_error *err,
                      struct ble_gatt_attr *attr, void *arg)
{
    if (probe.finished) return 0;
    if (!probe.pairing && (err->status == BLE_HS_ATT_ERR(BLE_ATT_ERR_INSUFFICIENT_ENC) ||
                            err->status == BLE_HS_ATT_ERR(BLE_ATT_ERR_INSUFFICIENT_AUTHEN))) {
        ESP_LOGI(TAG, "FFC2 requires encrypted subscription, starting pairing");
        probe.pairing = true;
        probe.report.stage = "pair";
        return check(ble_gap_security_initiate(conn));
    }
    if (err->status) return check(err->status);
    probe.report.stage = "version";
    probe.queried = true;
    const uint8_t query[] = {1, 0, 0, 0};
    ESP_LOGI(TAG, "FFC2 subscribed, FFC1 version query, MTU=%u", ble_att_mtu(conn));
    if (probe.properties & BLE_GATT_CHR_PROP_WRITE_NO_RSP)
        return check(ble_gattc_write_no_rsp_flat(conn, probe.tx, query, sizeof(query)));
    return check(ble_gattc_write_flat(conn, probe.tx, query, sizeof(query), NULL, NULL));
}

static int subscribe(uint16_t conn)
{
    probe.report.stage = "subscribe";
    const uint8_t notify[] = {1, 0};
    return check(ble_gattc_write_flat(conn, probe.cccd, notify, sizeof(notify), subscribed, NULL));
}

static int descriptor(uint16_t conn, const struct ble_gatt_error *err, uint16_t value,
                      const struct ble_gatt_dsc *dsc, void *arg)
{
    if (probe.finished) return 0;
    if (!err->status) {
        if (ble_uuid_u16(&dsc->uuid.u) == 0x2902) probe.cccd = dsc->handle;
        return 0;
    }
    if (err->status != BLE_HS_EDONE) return check(err->status);
    if (!probe.cccd) return check(BLE_HS_ENOENT);
    return subscribe(conn);
}

static int characteristic(uint16_t conn, const struct ble_gatt_error *err,
                          const struct ble_gatt_chr *chr, void *arg)
{
    if (probe.finished) return 0;
    if (!err->status) {
        char uuid[BLE_UUID_STR_LEN];
        ESP_LOGI(TAG, "OTA characteristic %s handle=%u props=0x%02x",
                 ble_uuid_to_str(&chr->uuid.u, uuid), chr->val_handle, chr->properties);
        if (probe.rx && chr->def_handle > probe.rx && chr->def_handle <= probe.rx_end)
            probe.rx_end = chr->def_handle - 1;
        if (!ble_uuid_cmp(&chr->uuid.u, &identify.u)) {
            probe.tx = chr->val_handle;
            probe.properties = chr->properties;
        }
        if (!ble_uuid_cmp(&chr->uuid.u, &block.u) && (chr->properties & BLE_GATT_CHR_PROP_NOTIFY)) {
            probe.rx = chr->val_handle;
            probe.rx_end = probe.last;
        }
        return 0;
    }
    if (err->status != BLE_HS_EDONE) return check(err->status);
    ESP_LOGI(TAG, "FFC1=%u FFC2=%u", probe.tx, probe.rx);
    if (!probe.tx || !probe.rx || probe.rx_end <= probe.rx ||
        !(probe.properties & (BLE_GATT_CHR_PROP_WRITE_NO_RSP | BLE_GATT_CHR_PROP_WRITE)))
        return check(BLE_HS_ENOENT);
    probe.report.stage = "CCCD";
    return check(ble_gattc_disc_all_dscs(conn, probe.rx, probe.rx_end, descriptor, NULL));
}

static int found_service(uint16_t conn, const struct ble_gatt_error *err,
                         const struct ble_gatt_svc *svc, void *arg)
{
    if (probe.finished) return 0;
    if (!err->status) {
        char uuid[BLE_UUID_STR_LEN];
        ESP_LOGI(TAG, "GATT service %s handles=%u-%u",
                 ble_uuid_to_str(&svc->uuid.u, uuid), svc->start_handle, svc->end_handle);
        if (ble_uuid_cmp(&svc->uuid.u, &service.u)) return 0;
        if (probe.first) {
            probe.report.stage = "duplicate FFC0";
            return check(BLE_HS_EINVAL);
        }
        probe.first = svc->start_handle;
        probe.last = svc->end_handle;
        return 0;
    }
    if (err->status != BLE_HS_EDONE) return check(err->status);
    if (!probe.first) {
        probe.report.stage = "no FFC0";
        return check(BLE_HS_ENOENT);
    }
    probe.report.stage = "FFC1/FFC2";
    return check(ble_gattc_disc_all_chrs(conn, probe.first, probe.last, characteristic, NULL));
}

static int mtu_done(uint16_t conn, const struct ble_gatt_error *err, uint16_t mtu, void *arg)
{
    if (probe.finished) return 0;
    // Even the default ATT MTU can carry a 19-byte version reply.
    probe.report.mtu = ble_att_mtu(conn);
    ESP_LOGI(TAG, "Connected, MTU=%u, enumerating primary services", probe.report.mtu);
    // Use Read By Group Type instead of Find By Type Value. Only inspect
    // characteristics within the exact vendor service, never a lookalike.
    probe.report.stage = "services";
    return check(ble_gattc_disc_all_svcs(conn, found_service, NULL));
}

// Names can be in a scan response or embedded in manufacturer/service data.
// Compare only within a single AD field. Do not log unrelated nearby names.
static bool model_name(const uint8_t *data, size_t len)
{
    const char model[] = "metalioeink4";
    for (size_t i = 0; i < len; ++i) {
        if (len-i >= 6 && !strncasecmp((const char *)data+i, "BH1098", 6)) return true;
        size_t k = 0;
        for (size_t j = i; j < len; ++j) {
            uint8_t c = data[j];
            if (c == '-' || c == ' ' || c == '_') continue;
            if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            if (c != model[k]) break;
            if (++k == sizeof(model)-1) return true;
        }
    }
    return false;
}

static void consider(const struct ble_gap_disc_desc *adv)
{
    ++probe.reports;
    if (adv->event_type == BLE_HCI_ADV_RPT_EVTYPE_SCAN_RSP) ++probe.responses;
    if (adv->rssi != 127 && adv->rssi > probe.strongest) probe.strongest = adv->rssi;
    const char *match = NULL;
    for (size_t at = 0; at < adv->length_data;) {
        const size_t size = adv->data[at++];
        if (!size) break;
        if (size > adv->length_data - at) { ++probe.malformed; break; }
        const unsigned type = adv->data[at];
        const uint8_t *data = adv->data + at + 1;
        const size_t len = size - 1;
        at += size;
        if (type == 0x08 || type == 0x09) {
            ++probe.named;
            if (len && len == strlen(probe.name) && !strncasecmp((const char *)data, probe.name, len))
                match = "UART name";
            else if (model_name(data, len)) match = "model";
        }
        if (type == 0xff || type == 0x16 || type == 0x20 || type == 0x21) {
            ++probe.vendor;
            if (model_name(data, len)) match = "embedded model";
        }
        if (type == 0x06 || type == 0x07 || type == 0x21) {
            // 128-bit UUID list or service-data prefix, little endian on air.
            for (size_t pos = 0; pos + 16 <= len; pos += 16) {
                if (!memcmp(data + pos, service.value, 16)) match = "FFC0";
                if (type == 0x21) break;
            }
        }
    }
    if (!match || probe.matches > 1 || (probe.matches && !ble_addr_cmp(&probe.peer, &adv->addr))) return;
    probe.peer = adv->addr;
    ++probe.matches;
    ESP_LOGI(TAG, "OTA candidate %u type=%u RSSI=%d via=%s", probe.matches, adv->addr.type, adv->rssi, match);
}

static int gap(struct ble_gap_event *event, void *arg)
{
    if (probe.finished) return 0;
    switch (event->type) {
    case BLE_GAP_EVENT_DISC:
        consider(&event->disc);
        break;
    case BLE_GAP_EVENT_DISC_COMPLETE:
        ESP_LOGI(TAG, "BLE scan reports=%u responses=%u names=%u vendor/service=%u malformed=%u strongest=%d matches=%u",
                 probe.reports, probe.responses, probe.named, probe.vendor, probe.malformed, probe.strongest, probe.matches);
        if (event->disc_complete.reason) return check(event->disc_complete.reason);
        if (probe.matches != 1) {
            probe.report.stage = probe.matches ? "multiple" : probe.reports ? "no match" : "no reports";
            finish(ESP_ERR_NOT_FOUND, probe.matches);
            break;
        }
        probe.report.stage = "connect";
        return check(ble_gap_connect(probe.own_type, &probe.peer, 6000, NULL, gap, NULL));
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status) return check(event->connect.status);
        probe.report.stage = "MTU";
        if (ble_gattc_exchange_mtu(event->connect.conn_handle, mtu_done, NULL))
            return mtu_done(event->connect.conn_handle, NULL, 0, NULL);
        break;
    case BLE_GAP_EVENT_ENC_CHANGE:
        if (event->enc_change.status) return check(event->enc_change.status);
        if (probe.pairing && !probe.queried) return subscribe(event->enc_change.conn_handle);
        break;
    case BLE_GAP_EVENT_NOTIFY_RX: {
        if (!probe.queried || event->notify_rx.attr_handle != probe.rx) break;
        uint8_t data[19];
        if (OS_MBUF_PKTLEN(event->notify_rx.om) != sizeof(data) ||
            os_mbuf_copydata(event->notify_rx.om, 0, sizeof(data), data) ||
            data[0] != 2 || data[1] != 0 || data[2] != 15 || data[3] != 0) break;
        memcpy(probe.report.mcu, data+8, 2);
        memcpy(probe.report.dsp, data+10, 2);
        memcpy(probe.report.env, data+12, 2);
        probe.report.ready = data[18];
        probe.report.received = true;
        ESP_LOGI(TAG, "MCU=%02x%02x DSP=%02x%02x ENV=%02x%02x ready=%u",
                 data[8], data[9], data[10], data[11], data[12], data[13], data[18]);
        finish(data[18] == 1 ? ESP_OK : ESP_ERR_INVALID_RESPONSE, data[18]);
        break;
    }
    case BLE_GAP_EVENT_DISCONNECT:
        return check(event->disconnect.reason);
    }
    return 0;
}

static void synced(void)
{
    if (probe.started || probe.finished) return;
    probe.started = true;
    int rc = ble_hs_util_ensure_addr(0);
    if (!rc) rc = ble_hs_id_infer_auto(0, &probe.own_type);
    if (rc) { check(rc); return; }
    probe.report.stage = "scan";
    probe.strongest = -128;
    ESP_LOGI(TAG, "Scanning for BH1098G BLE OTA for 10 s, UART name length=%u", (unsigned)strlen(probe.name));
    struct ble_gap_disc_params params = {.itvl = 80, .window = 80, .passive = 0};
    check(ble_gap_disc(probe.own_type, 10000, &params, gap, NULL));
}

static void host_task(void *arg)
{
    nimble_port_run();
    xSemaphoreGive(probe.exited);
    vTaskDelete(NULL);
}

esp_err_t bluetooth_probe_transport(const char *local_name, bt_ota_probe_t *report, bt_probe_mode_t operation)
{
    static bool active;
    report->stage = "NimBLE";
    if (active) return ESP_FAIL;
    memset(&probe, 0, sizeof(probe));
    probe.report.stage = "sync";
    probe.done = xSemaphoreCreateBinary();
    probe.exited = xSemaphoreCreateBinary();
    esp_err_t result = ESP_ERR_NO_MEM;
    if (!probe.done || !probe.exited) goto cleanup;
    strlcpy(probe.name, local_name, sizeof(probe.name));
    result = nimble_port_init();
    if (result != ESP_OK) goto cleanup;
    active = true;
    ble_hs_cfg.sync_cb = synced;
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_bonding = 0;
    if (xTaskCreatePinnedToCore(host_task, "ota_ble", 5120, NULL, configMAX_PRIORITIES-4,
                                NULL, CONFIG_BT_NIMBLE_PINNED_TO_CORE) != pdPASS) {
        result = ESP_ERR_NO_MEM;
    } else {
        bool done = xSemaphoreTake(probe.done, pdMS_TO_TICKS(28000)) == pdTRUE;
        if (nimble_port_stop() || xSemaphoreTake(probe.exited, pdMS_TO_TICKS(2000)) != pdTRUE) {
            report->stage = "stop";
            return ESP_FAIL;
        }
        *report = probe.report;
        result = done ? probe.result : ESP_ERR_TIMEOUT;
    }
    active = nimble_port_deinit() != ESP_OK;
    if (active) { report->stage = "deinit"; result = ESP_FAIL; }
cleanup:
    if (probe.done) vSemaphoreDelete(probe.done);
    if (probe.exited) vSemaphoreDelete(probe.exited);
    return result;
}
#elif CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_SDP_COMMON_ENABLED
#include <string.h>
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_gap_bt_api.h"
#include "esp_sdp_api.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"

// IDF 6.1 exposes GAP bond inspection but no public Classic createBond.
// These Bluedroid functions post requests to the BTA task. Keep the private
// ABI dependency isolated here, and leave normal discovery independent of it.
extern void BTA_DmBond(esp_bd_addr_t addr) __attribute__((weak));
extern void BTA_DmBondCancel(esp_bd_addr_t addr) __attribute__((weak));

#define TAG "BtOtaProbe"
enum { INIT_DONE = 1, SCAN_DONE = 2, SDP_DONE = 4, DEINIT_DONE = 8, AUTH_DONE = 16, SERVICES_DONE = 32,
       ACL_DONE = 64, ACL_LOST = 128, OTA_SERVICE = 0xff01 };
static struct {
    EventGroupHandle_t events;
    char name[64];
    esp_bd_addr_t peer;
    unsigned reports, names, matches;
    int channel, status, auth, acl, reason;
} classic;

static void classic_gap(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *p)
{
    if (event == ESP_BT_GAP_ACL_CONN_CMPL_STAT_EVT) {
        if (memcmp(classic.peer, p->acl_conn_cmpl_stat.bda, sizeof classic.peer)) return;
        classic.acl = p->acl_conn_cmpl_stat.stat;
        ESP_LOGI(TAG, "Classic ACL status=%d handle=%u", classic.acl, p->acl_conn_cmpl_stat.handle);
        xEventGroupSetBits(classic.events, ACL_DONE);
        return;
    }
    if (event == ESP_BT_GAP_ACL_DISCONN_CMPL_STAT_EVT) {
        if (memcmp(classic.peer, p->acl_disconn_cmpl_stat.bda, sizeof classic.peer)) return;
        classic.reason = p->acl_disconn_cmpl_stat.reason;
        ESP_LOGI(TAG, "Classic ACL disconnected reason=%d", classic.reason);
        xEventGroupSetBits(classic.events, ACL_LOST);
        return;
    }
    if (event == ESP_BT_GAP_AUTH_CMPL_EVT) {
        if (memcmp(classic.peer, p->auth_cmpl.bda, sizeof classic.peer)) return;
        classic.auth = p->auth_cmpl.stat;
        ESP_LOGI(TAG, "Classic bond auth=%d", classic.auth);
        xEventGroupSetBits(classic.events, AUTH_DONE);
        return;
    }
    if (event == ESP_BT_GAP_RMT_SRVCS_EVT) {
        if (memcmp(classic.peer, p->rmt_srvcs.bda, sizeof classic.peer)) return;
        ESP_LOGI(TAG, "Classic services status=%d count=%d", p->rmt_srvcs.stat, p->rmt_srvcs.num_uuids);
        for (int i = 0; i < p->rmt_srvcs.num_uuids; ++i) {
            const esp_bt_uuid_t *u = &p->rmt_srvcs.uuid_list[i];
            if (u->len == ESP_UUID_LEN_16) ESP_LOGI(TAG, "Classic service 0x%04x", u->uuid.uuid16);
            else if (u->len == ESP_UUID_LEN_32) ESP_LOGI(TAG, "Classic service 0x%08lx", (unsigned long)u->uuid.uuid32);
            else if (u->len == ESP_UUID_LEN_128) ESP_LOG_BUFFER_HEX(TAG, u->uuid.uuid128, 16);
        }
        xEventGroupSetBits(classic.events, SERVICES_DONE);
        return;
    }
    if (event == ESP_BT_GAP_DISC_STATE_CHANGED_EVT) {
        if (p->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STOPPED)
            xEventGroupSetBits(classic.events, SCAN_DONE);
        return;
    }
    if (event != ESP_BT_GAP_DISC_RES_EVT) return;
    ++classic.reports;
    for (int i = 0; i < p->disc_res.num_prop; ++i) {
        const esp_bt_gap_dev_prop_t *prop = &p->disc_res.prop[i];
        const uint8_t *name = NULL;
        int len = 0;
        if (!prop->val || prop->len <= 0) continue;
        if (prop->type == ESP_BT_GAP_DEV_PROP_BDNAME) {
            name = prop->val;
            len = strnlen((const char *)name, prop->len);
        } else if (prop->type == ESP_BT_GAP_DEV_PROP_EIR) {
            uint8_t n = 0;
            name = esp_bt_gap_resolve_eir_data(prop->val, ESP_BT_EIR_TYPE_CMPL_LOCAL_NAME, &n);
            len = n;
        }
        if (!name || !len) continue;
        ++classic.names;
        if (len != strlen(classic.name) || memcmp(name, classic.name, len)) continue;
        if (!classic.matches) {
            memcpy(classic.peer, p->disc_res.bda, sizeof(classic.peer));
            classic.matches = 1;
        } else if (memcmp(classic.peer, p->disc_res.bda, sizeof(classic.peer))) {
            classic.matches = 2;
        }
    }
}

static void classic_sdp(esp_sdp_cb_event_t event, esp_sdp_cb_param_t *p)
{
    if (event == ESP_SDP_INIT_EVT) {
        classic.status = p->init.status;
        xEventGroupSetBits(classic.events, INIT_DONE);
    } else if (event == ESP_SDP_DEINIT_EVT) {
        xEventGroupSetBits(classic.events, DEINIT_DONE);
    } else if (event == ESP_SDP_SEARCH_COMP_EVT &&
               !memcmp(classic.peer, p->search.remote_addr, sizeof(classic.peer))) {
        classic.channel = 0;
        classic.status = p->search.status;
        if (classic.status == ESP_SDP_SUCCESS && p->search.record_count == 1 && p->search.records)
            classic.channel = p->search.records[0].hdr.rfcomm_channel_number;
        ESP_LOGI(TAG, "SDP FF01 status=%d records=%d RFCOMM channel=%d",
                 classic.status, p->search.record_count, classic.channel);
        xEventGroupSetBits(classic.events, SDP_DONE);
    }
}

static bool valid_channel(void)
{
    return classic.status == ESP_SDP_SUCCESS && classic.channel >= 1 && classic.channel <= 30;
}

static bool wait_event(EventBits_t bit, unsigned ms)
{
    return (xEventGroupWaitBits(classic.events, bit, pdTRUE, pdTRUE, pdMS_TO_TICKS(ms)) & bit) != 0;
}

static esp_err_t pair_selected(bt_ota_probe_t *report, bool allow_new)
{
    report->stage = "bond list";
    esp_bd_addr_t peers[CONFIG_BT_SMP_MAX_BONDS];
    int count = esp_bt_gap_get_bond_device_num();
    if (count < 0 || count > CONFIG_BT_SMP_MAX_BONDS) return ESP_FAIL;
    if (count && esp_bt_gap_get_bond_device_list(&count, peers) != ESP_OK) return ESP_FAIL;
    for (int i = 0; i < count; ++i) {
        if (!memcmp(peers[i], classic.peer, sizeof classic.peer)) {
            ESP_LOGI(TAG, "Classic bond already saved");
            return ESP_OK;
        }
    }
    if (!allow_new) { report->stage = "pair first"; return ESP_ERR_INVALID_STATE; }
    report->stage = "pair";
    if (!BTA_DmBond || !BTA_DmBondCancel) return ESP_ERR_NOT_SUPPORTED;
    if (count == CONFIG_BT_SMP_MAX_BONDS) return ESP_ERR_NO_MEM;
    uint8_t io = ESP_BT_IO_CAP_NONE;
    esp_err_t result = esp_bt_gap_set_security_param(ESP_BT_SP_IOCAP_MODE, &io, sizeof io);
    if (result != ESP_OK) return result;
    // IDF's dedicated bonding path can race remote-name completion with
    // Create Connection on S31. Start a service browse to get an ACL first.
    // BTM_SecBond authenticates the existing handle when one is available.
    report->stage = "pair ACL";
    report->status = -1;
    ESP_LOGI(TAG, "Classic service browse before bond");
    result = esp_bt_gap_get_remote_services(classic.peer);
    if (result != ESP_OK) return result;
    if (!wait_event(ACL_DONE, 12000)) return ESP_ERR_TIMEOUT;
    if (classic.acl != ESP_BT_STATUS_SUCCESS) {
        report->status = classic.acl;
        return ESP_FAIL;
    }
    if (xEventGroupGetBits(classic.events) & ACL_LOST) {
        report->status = classic.reason;
        return ESP_FAIL;
    }
    report->stage = "pair";
    ESP_LOGI(TAG, "Classic bond start on ACL");
    BTA_DmBond(classic.peer);
    EventBits_t bits = xEventGroupWaitBits(classic.events, AUTH_DONE | ACL_LOST,
                                          pdTRUE, pdFALSE, pdMS_TO_TICKS(35000));
    if (!(bits & AUTH_DONE)) {
        if (bits & ACL_LOST) {
            // The authentication callback can follow the disconnect event.
            if (!wait_event(AUTH_DONE, 1000)) {
                report->stage = "pair disconnect";
                report->status = classic.reason;
                return ESP_FAIL;
            }
        } else {
            BTA_DmBondCancel(classic.peer);
            wait_event(AUTH_DONE, 2000);
            return ESP_ERR_TIMEOUT;
        }
    }
    report->status = classic.auth;
    if (classic.auth != ESP_BT_STATUS_SUCCESS) return ESP_FAIL;
    // Finish the browse before starting another SDP transaction.
    report->stage = "pair services";
    if (!wait_event(SERVICES_DONE, 12000)) return ESP_ERR_TIMEOUT;
    // BekenOtaEngine.ClassicHandshake.waitForBond: CLASSIC_RELEASE_MS.
    vTaskDelay(pdMS_TO_TICKS(5500));
    return ESP_OK;
}

#if CONFIG_BT_SPP_ENABLED
#include "esp_spp_api.h"

enum { SERIAL_INIT=256, SERIAL_FOUND=512, SERIAL_OPEN=1024, SERIAL_CLOSED=2048,
       SERIAL_REPLY=4096, SERIAL_ERROR=8192, SERIAL_STOP=16384, SERIAL_SENT=32768,
       SERIAL_WRITTEN=65536, SERIAL_BUSY=131072, SERIAL_PARTIAL=262144 };
static struct {
    uint32_t handle;
    int status;
    uint8_t channel, bytes[19];
    unsigned used;
    bool open;
} serial;

static void spp_event(esp_spp_cb_event_t event, esp_spp_cb_param_t *p)
{
    switch (event) {
    case ESP_SPP_INIT_EVT:
        serial.status = p->init.status;
        xEventGroupSetBits(classic.events, SERIAL_INIT);
        break;
    case ESP_SPP_DISCOVERY_COMP_EVT:
        serial.status = p->disc_comp.status;
        if (!serial.status && p->disc_comp.scn_num == 1)
            serial.channel = p->disc_comp.scn[0];
        ESP_LOGI(TAG, "SPP 1101 status=%d count=%u channel=%u", serial.status,
                 p->disc_comp.scn_num, serial.channel);
        xEventGroupSetBits(classic.events, SERIAL_FOUND);
        break;
    case ESP_SPP_OPEN_EVT:
        serial.status = p->open.status;
        if (!serial.status && !memcmp(p->open.rem_bda, classic.peer, sizeof classic.peer)) {
            serial.handle = p->open.handle;
            serial.open = true;
        }
        ESP_LOGI(TAG, "SPP open status=%d peer_match=%d", serial.status, serial.open);
        xEventGroupSetBits(classic.events, SERIAL_OPEN);
        break;
    case ESP_SPP_CLOSE_EVT:
        xEventGroupSetBits(classic.events, SERIAL_CLOSED);
        break;
    case ESP_SPP_CONG_EVT:
        if (p->cong.handle != serial.handle) break;
        if (p->cong.cong) xEventGroupSetBits(classic.events, SERIAL_BUSY);
        else xEventGroupClearBits(classic.events, SERIAL_BUSY);
        break;
    case ESP_SPP_WRITE_EVT:
        if (p->write.handle != serial.handle) break;
        ESP_LOGI(TAG, "SPP write status=%d len=%d congested=%d",
                 p->write.status, p->write.len, p->write.cong);
        if (p->write.status || p->write.len != 4) {
            serial.status = p->write.status;
            xEventGroupSetBits(classic.events, SERIAL_ERROR);
        } else {
            xEventGroupSetBits(classic.events, SERIAL_WRITTEN | (p->write.cong ? SERIAL_BUSY : 0));
        }
        break;
    case ESP_SPP_DATA_IND_EVT:
        if (!(xEventGroupGetBits(classic.events) & SERIAL_SENT) ||
            p->data_ind.handle != serial.handle || serial.used == sizeof serial.bytes) break;
        if (p->data_ind.status || (xEventGroupGetBits(classic.events) & SERIAL_ERROR)) {
            xEventGroupSetBits(classic.events, SERIAL_ERROR);
            break;
        }
        if (p->data_ind.len) xEventGroupSetBits(classic.events, SERIAL_PARTIAL);
        // RFCOMM is a stream. Accept only a complete reply to sequence zero.
        for (unsigned i = 0; i < p->data_ind.len; ++i) {
            static const uint8_t header[] = {2,0,15,0};
            uint8_t b = p->data_ind.data[i];
            if (serial.used < sizeof header && b != header[serial.used]) {
                serial.status = -2;
                xEventGroupSetBits(classic.events, SERIAL_ERROR);
                break;
            }
            serial.bytes[serial.used++] = b;
            if (serial.used == sizeof serial.bytes) {
                xEventGroupSetBits(classic.events, SERIAL_REPLY);
                break;
            }
        }
        break;
    case ESP_SPP_UNINIT_EVT:
        xEventGroupSetBits(classic.events, SERIAL_STOP);
        break;
    default: break;
    }
}

static esp_err_t serial_probe(bt_ota_probe_t *report)
{
    report->stage = "SPP init";
    memset(&serial, 0, sizeof serial);
    esp_spp_cfg_t cfg = BT_SPP_DEFAULT_CONFIG();
    cfg.mode = ESP_SPP_MODE_CB;
    cfg.enable_l2cap_ertm = false;
    esp_err_t result = esp_spp_register_callback(spp_event);
    if (result != ESP_OK) return result;
    result = esp_spp_enhanced_init(&cfg);
    if (result != ESP_OK) return result;
    if (!wait_event(SERIAL_INIT, 4000)) { result = ESP_ERR_TIMEOUT; goto out; }
    if (serial.status) { result = ESP_FAIL; goto out; }
    report->stage = "SDP 1101";
    result = esp_spp_start_discovery(classic.peer);
    if (result != ESP_OK) goto out;
    if (!wait_event(SERIAL_FOUND, 12000)) { result = ESP_ERR_TIMEOUT; goto out; }
    if (serial.status || serial.channel < 1 || serial.channel > 30) { result = ESP_FAIL; goto out; }
    report->stage = "SPP open";
    result = esp_spp_connect(ESP_SPP_SEC_AUTHENTICATE | ESP_SPP_SEC_ENCRYPT,
                             ESP_SPP_ROLE_MASTER, serial.channel, classic.peer);
    if (result != ESP_OK) goto out;
    EventBits_t bits = xEventGroupWaitBits(classic.events, SERIAL_OPEN | SERIAL_CLOSED,
                                          pdFALSE, pdFALSE, pdMS_TO_TICKS(12000));
    if (!(bits & SERIAL_OPEN)) { result = bits & SERIAL_CLOSED ? ESP_FAIL : ESP_ERR_TIMEOUT; goto out; }
    if (!serial.open || (bits & SERIAL_CLOSED)) { result = ESP_FAIL; goto out; }
    report->stage = "SPP version";
    uint8_t query[] = {1,0,0,0};
    xEventGroupSetBits(classic.events, SERIAL_SENT);
    const EventBits_t terminal = SERIAL_REPLY | SERIAL_ERROR | SERIAL_CLOSED;
    for (unsigned attempt = 1; attempt <= 2; ++attempt) {
        xEventGroupClearBits(classic.events, SERIAL_WRITTEN);
        ESP_LOGI(TAG, "SPP 1101 version query attempt=%u", attempt);
        result = esp_spp_write(serial.handle, sizeof query, query);
        if (result != ESP_OK) goto out;
        bits = xEventGroupWaitBits(classic.events, terminal, pdFALSE, pdFALSE,
                                   pdMS_TO_TICKS(attempt == 1 ? 2500 : 4000));
        if (attempt == 2 || (bits & terminal)) break;
        // Only retry a completed, uncongested write with no response bytes.
        if (!(bits & SERIAL_WRITTEN) || (bits & (SERIAL_BUSY | SERIAL_PARTIAL))) {
            bits = xEventGroupWaitBits(classic.events, terminal, pdFALSE, pdFALSE, pdMS_TO_TICKS(4000));
            break;
        }
    }
    if (!(bits & SERIAL_REPLY) || (bits & SERIAL_ERROR)) {
        if (!(bits & SERIAL_WRITTEN)) report->stage = "SPP write";
        result = bits & (SERIAL_ERROR | SERIAL_CLOSED) ? ESP_ERR_INVALID_RESPONSE : ESP_ERR_TIMEOUT;
        goto out;
    }
    memcpy(report->mcu, serial.bytes+8, 2);
    memcpy(report->dsp, serial.bytes+10, 2);
    memcpy(report->env, serial.bytes+12, 2);
    report->ready = serial.bytes[18];
    report->received = true;
    result = report->ready == 1 ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
    ESP_LOGI(TAG, "SPP MCU=%02x%02x DSP=%02x%02x ENV=%02x%02x ready=%u",
             report->mcu[0], report->mcu[1], report->dsp[0], report->dsp[1],
             report->env[0], report->env[1], report->ready);
out:
    if (serial.open && !(xEventGroupGetBits(classic.events) & SERIAL_CLOSED) &&
        esp_spp_disconnect(serial.handle) == ESP_OK && !wait_event(SERIAL_CLOSED, 3000))
        ESP_LOGW(TAG, "SPP close timeout, continuing deinit");
    if (esp_spp_deinit() != ESP_OK || !wait_event(SERIAL_STOP, 4000)) {
        report->stage = "SPP deinit";
        return ESP_FAIL;
    }
    report->status = serial.status;
    ESP_LOGI(TAG, "SPP result status=%d bytes=%u", serial.status, serial.used);
    return result;
}
#endif

esp_err_t bluetooth_probe_transport(const char *name, bt_ota_probe_t *report, bt_probe_mode_t operation)
{
    report->stage = "UART name";
    if (!name || !*name || strlen(name) >= sizeof(classic.name)) return ESP_ERR_INVALID_RESPONSE;
    report->stage = "Classic init";
    if (classic.events || esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_IDLE ||
        esp_bluedroid_get_status() != ESP_BLUEDROID_STATUS_UNINITIALIZED) return ESP_ERR_INVALID_STATE;
    memset(&classic, 0, sizeof classic);
    classic.events = xEventGroupCreate();
    if (!classic.events) return ESP_ERR_NO_MEM;
    strcpy(classic.name, name);
    esp_bt_controller_config_t controller = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    esp_bluedroid_config_t host = BT_BLUEDROID_INIT_CONFIG_DEFAULT();
    esp_bt_uuid_t uuid = {.len = ESP_UUID_LEN_16, .uuid.uuid16 = OTA_SERVICE};
    bool sdp = false;
    esp_err_t result;
#define START(call) do { result = (call); if (result != ESP_OK) goto cleanup; } while (0)
    START(esp_bt_controller_init(&controller));
    START(esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT));
    START(esp_bluedroid_init_with_cfg(&host));
    START(esp_bluedroid_enable());
    START(esp_bt_gap_register_callback(classic_gap));
    START(esp_sdp_register_callback(classic_sdp));
    if (operation != BT_PROBE_SPP) {
        report->stage = "SDP init";
        START(esp_sdp_init());
        if (!wait_event(INIT_DONE, 3000)) { result = ESP_ERR_TIMEOUT; goto cleanup; }
        if (classic.status != ESP_SDP_SUCCESS) { result = ESP_FAIL; goto cleanup; }
        sdp = true;
    }
    report->stage = "Classic scan";
    ESP_LOGI(TAG, "Classic inquiry, UART name length=%u", (unsigned)strlen(name));
    START(esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY, 8, 0));
    if (!wait_event(SCAN_DONE, 22000)) {
        esp_bt_gap_cancel_discovery();
        wait_event(SCAN_DONE, 2000);
        result = ESP_ERR_TIMEOUT;
        goto cleanup;
    }
    ESP_LOGI(TAG, "Classic scan reports=%u names=%u matches=%u", classic.reports, classic.names, classic.matches);
    if (classic.matches != 1) {
        report->stage = classic.matches ? "multiple" : "no match";
        report->status = classic.matches;
        result = ESP_ERR_NOT_FOUND;
        goto cleanup;
    }
    if (operation == BT_PROBE_PAIR) START(pair_selected(report, true));
    if (operation == BT_PROBE_SPP) {
        START(pair_selected(report, false));
#if CONFIG_BT_SPP_ENABLED
        result = serial_probe(report);
#else
        result = ESP_ERR_NOT_SUPPORTED;
#endif
        goto cleanup;
    }
    report->stage = "SDP FF01";
    START(esp_sdp_search_record(classic.peer, uuid));
    if (!wait_event(SDP_DONE, 12000)) { result = ESP_ERR_TIMEOUT; goto cleanup; }
    report->status = classic.status;
    if (!valid_channel()) {
        // A few SDP servers only match the full Bluetooth base UUID.
        esp_bt_uuid_t full = {.len = ESP_UUID_LEN_128, .uuid.uuid128 = {
            0,0,0xff,1,0,0,0x10,0,0x80,0,0,0x80,0x5f,0x9b,0x34,0xfb}};
        ESP_LOGI(TAG, "Retry FF01 with 128-bit UUID");
        START(esp_sdp_search_record(classic.peer, full));
        if (!wait_event(SDP_DONE, 12000)) { result = ESP_ERR_TIMEOUT; goto cleanup; }
        report->status = classic.status;
    }
    if (!valid_channel()) {
        if (esp_bt_gap_get_remote_services(classic.peer) == ESP_OK)
            wait_event(SERVICES_DONE, 12000);
        result = ESP_FAIL;
        goto cleanup;
    }
    report->stage = "FF01";
    report->channel = classic.channel;
cleanup:
#undef START
    if (sdp && esp_sdp_deinit() == ESP_OK) wait_event(DEINIT_DONE, 2000);
    if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_ENABLED) esp_bluedroid_disable();
    if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_INITIALIZED) esp_bluedroid_deinit();
    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED) esp_bt_controller_disable();
    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_INITED) esp_bt_controller_deinit();
    if (esp_bluedroid_get_status() != ESP_BLUEDROID_STATUS_UNINITIALIZED ||
        esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_IDLE) {
        report->stage = "Classic deinit";
        return ESP_FAIL;
    }
    vEventGroupDelete(classic.events);
    classic.events = NULL;
    return result;
}
#else
esp_err_t bluetooth_probe_transport(const char *name, bt_ota_probe_t *report, bt_probe_mode_t operation)
{
    report->stage = "BT disabled";
    return ESP_ERR_NOT_SUPPORTED;
}
#endif
