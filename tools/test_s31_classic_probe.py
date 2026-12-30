"""Build a host test for Classic Bluetooth OTA discovery with mock IDF events."""
from pathlib import Path
import sys

root = Path(__file__).resolve().parents[1]
src = (root / 'main/boards/MyPaperS31/BluetoothOtaProbe.c').read_text()
out = Path(sys.argv[1])
out.mkdir(parents=True, exist_ok=True)
program = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
typedef int EventGroupHandle_t, esp_bt_gap_cb_event_t, esp_sdp_cb_event_t;
typedef uint8_t esp_bd_addr_t[6];
typedef struct {int len; union {uint16_t uuid16; uint32_t uuid32; uint8_t uuid128[16];} uuid;} esp_bt_uuid_t;
enum {ESP_BT_GAP_AUTH_CMPL_EVT=100, ESP_BT_GAP_ACL_CONN_CMPL_STAT_EVT, ESP_BT_GAP_ACL_DISCONN_CMPL_STAT_EVT, ESP_BT_GAP_RMT_SRVCS_EVT, ESP_UUID_LEN_16, ESP_UUID_LEN_32, ESP_UUID_LEN_128};
#define ESP_LOG_BUFFER_HEX(...)
typedef struct {int type,len; void *val;} esp_bt_gap_dev_prop_t;
typedef struct {
    struct {int state;} disc_st_chg;
    struct {esp_bd_addr_t bda; int stat,handle;} acl_conn_cmpl_stat;
    struct {esp_bd_addr_t bda; int reason;} acl_disconn_cmpl_stat;
    struct {esp_bd_addr_t bda; int stat;} auth_cmpl;
    struct {esp_bd_addr_t bda; int stat,num_uuids; esp_bt_uuid_t *uuid_list;} rmt_srvcs;
    struct {int num_prop; esp_bt_gap_dev_prop_t *prop; esp_bd_addr_t bda;} disc_res;
} esp_bt_gap_cb_param_t;
typedef struct {struct {int rfcomm_channel_number;} hdr;} record;
typedef struct {
    struct {int status;} init;
    struct {int status,record_count; record *records; esp_bd_addr_t remote_addr;} search;
} esp_sdp_cb_param_t;
enum {ESP_SDP_SUCCESS, ESP_BT_GAP_DISC_STATE_CHANGED_EVT, ESP_BT_GAP_DISCOVERY_STOPPED,
    ESP_BT_GAP_DISC_RES_EVT, ESP_BT_GAP_DEV_PROP_BDNAME, ESP_BT_GAP_DEV_PROP_EIR,
    ESP_BT_EIR_TYPE_CMPL_LOCAL_NAME, ESP_SDP_INIT_EVT, ESP_SDP_DEINIT_EVT, ESP_SDP_SEARCH_COMP_EVT};
#define ESP_LOGI(...)
#define xEventGroupSetBits(g,b) ((g)|=(b))
#define esp_bt_gap_resolve_eir_data(v,t,n) (*(n)=strlen(v),(v))
''' + src[src.index('enum { INIT_DONE'):src.index('static bool wait_event(')] + r'''
typedef int esp_err_t;
typedef struct {const char *stage; int status;} bt_ota_probe_t;
enum {ESP_OK=0,ESP_FAIL,ESP_ERR_NOT_SUPPORTED,ESP_ERR_NO_MEM,ESP_ERR_TIMEOUT,ESP_ERR_INVALID_STATE,
      ESP_BT_IO_CAP_NONE,ESP_BT_SP_IOCAP_MODE,CONFIG_BT_SMP_MAX_BONDS=15,ESP_BT_STATUS_SUCCESS=0};
static int saved,started,cancelled,delay;
static int esp_bt_gap_get_bond_device_num(void){return saved;}
static int esp_bt_gap_get_bond_device_list(int *count,esp_bd_addr_t *list){
    assert(*count==1);memcpy(list[0],classic.peer,6);return ESP_OK;
}
#define esp_bt_gap_set_security_param(...) ESP_OK
#define pdMS_TO_TICKS(ms) (ms)
#define vTaskDelay(ms) (delay=(ms))
typedef int EventBits_t;
enum {pdTRUE=1,pdFALSE=0};
#define xEventGroupGetBits(g) (g)
#define xEventGroupClearBits(g,b) ((g)&=~(b))
static int xEventGroupWaitBits(int group,int mask,int clear,int all,int ms){
    classic.events &= ~mask;
    return group & mask;
}
static int acl_status,auth_status,loss,wrong_peer;
static int esp_bt_gap_get_remote_services(esp_bd_addr_t addr){
    esp_bt_gap_cb_param_t p={0};
    p.acl_conn_cmpl_stat.bda[0]=wrong_peer?2:1;
    p.acl_conn_cmpl_stat.stat=acl_status;
    classic_gap(ESP_BT_GAP_ACL_CONN_CMPL_STAT_EVT,&p);
    p.rmt_srvcs.bda[0]=1;
    classic_gap(ESP_BT_GAP_RMT_SRVCS_EVT,&p);
    return ESP_OK;
}
static void mock_bond(esp_bd_addr_t addr){
    ++started;
    esp_bt_gap_cb_param_t p={0};
    if(loss){
        p.acl_disconn_cmpl_stat.bda[0]=1;
        p.acl_disconn_cmpl_stat.reason=9;
        classic_gap(ESP_BT_GAP_ACL_DISCONN_CMPL_STAT_EVT,&p);
    }
    p.auth_cmpl.bda[0]=auth_status<0?2:1;
    p.auth_cmpl.stat=auth_status;
    classic_gap(ESP_BT_GAP_AUTH_CMPL_EVT,&p);
}
static void mock_cancel(esp_bd_addr_t addr){++cancelled;}
static void (*BTA_DmBond)(esp_bd_addr_t)=mock_bond;
static void (*BTA_DmBondCancel)(esp_bd_addr_t)=mock_cancel;
static bool wait_event(int bit,unsigned ms){return xEventGroupWaitBits(classic.events,bit,1,1,ms)!=0;}
''' + src[src.index('static esp_err_t pair_selected'):src.index('#if CONFIG_BT_SPP_ENABLED',src.index('static esp_err_t pair_selected'))] + r'''
typedef int esp_spp_cb_event_t;
enum {ESP_SPP_INIT_EVT,ESP_SPP_DISCOVERY_COMP_EVT,ESP_SPP_OPEN_EVT,ESP_SPP_CLOSE_EVT,
      ESP_SPP_WRITE_EVT,ESP_SPP_CONG_EVT,ESP_SPP_DATA_IND_EVT,ESP_SPP_UNINIT_EVT};
typedef struct {
    struct {int status;} init;
    struct {int status,scn_num;uint8_t scn[2];} disc_comp;
    struct {int status;uint32_t handle;esp_bd_addr_t rem_bda;} open;
    struct {int status,len;uint32_t handle;bool cong;} write,cong;
    struct {int status,len;uint32_t handle;uint8_t *data;} data_ind;
} esp_spp_cb_param_t;
#define xEventGroupGetBits(g) (g)
#define xEventGroupClearBits(g,b) ((g)&=~(b))
''' + src[src.index('enum { SERIAL_INIT'):src.index('static esp_err_t serial_probe')] + r'''
static void test_spp(void){
    esp_spp_cb_param_t p={.disc_comp={0,2,{4,7}},.open={0,17,{2}}};
    spp_event(ESP_SPP_DISCOVERY_COMP_EVT,&p); assert(!serial.channel);
    p.disc_comp.scn_num=1;
    spp_event(ESP_SPP_DISCOVERY_COMP_EVT,&p); assert(serial.channel==4);
    spp_event(ESP_SPP_OPEN_EVT,&p);assert(!serial.open);
    p.open.rem_bda[0]=1;
    spp_event(ESP_SPP_OPEN_EVT,&p);assert(serial.open);
    p.write.handle=17;p.write.len=4;p.write.cong=true;
    spp_event(ESP_SPP_WRITE_EVT,&p);
    assert((classic.events&SERIAL_WRITTEN) && (classic.events&SERIAL_BUSY));
    p.cong.handle=17;spp_event(ESP_SPP_CONG_EVT,&p);assert(!(classic.events&SERIAL_BUSY));
    p.write.len=3;spp_event(ESP_SPP_WRITE_EVT,&p);assert(classic.events&SERIAL_ERROR);
    uint8_t frame[20]={2,0,15,0,[8]=20,[18]=1};
    p.data_ind.handle=17;p.data_ind.data=frame;p.data_ind.len=19;
    spp_event(ESP_SPP_DATA_IND_EVT,&p);assert(!serial.used);
    for(int cut=1;cut<19;cut++){
        classic.events=SERIAL_SENT;serial.used=0;
        p.data_ind.data=frame;p.data_ind.len=cut;
        spp_event(ESP_SPP_DATA_IND_EVT,&p);assert(!(classic.events&SERIAL_REPLY));
        p.data_ind.data=frame+cut;p.data_ind.len=20-cut;
        spp_event(ESP_SPP_DATA_IND_EVT,&p);
        assert((classic.events&SERIAL_REPLY) && !memcmp(serial.bytes,frame,19));
    }
    classic.events=SERIAL_SENT;serial.used=0;
    p.data_ind.data=frame;p.data_ind.len=19;frame[2]=16;
    spp_event(ESP_SPP_DATA_IND_EVT,&p);
    assert((classic.events&SERIAL_ERROR) && !(classic.events&SERIAL_REPLY));
    spp_event(ESP_SPP_CLOSE_EVT,&p);assert(classic.events&SERIAL_CLOSED);
}
int main(void) {
    strcpy(classic.name,"BH1098G");
    esp_bt_gap_dev_prop_t prop={ESP_BT_GAP_DEV_PROP_BDNAME,7,"BH1098X"};
    esp_bt_gap_cb_param_t p={.disc_res={1,&prop,{1}}};
    classic_gap(ESP_BT_GAP_DISC_RES_EVT,&p);
    assert(!classic.matches);
    prop.val="BH1098G";
    classic_gap(ESP_BT_GAP_DISC_RES_EVT,&p);
    bt_ota_probe_t report={0};
    assert(pair_selected(&report,false)==ESP_ERR_INVALID_STATE && !started);
    wrong_peer=1;
    assert(pair_selected(&report,true)==ESP_ERR_TIMEOUT && !started && !cancelled);
    wrong_peer=0;acl_status=11;
    assert(pair_selected(&report,true)==ESP_FAIL && report.status==11 && !started);
    acl_status=0;auth_status=-1;
    assert(pair_selected(&report,true)==ESP_ERR_TIMEOUT && cancelled==1);
    loss=1;
    assert(pair_selected(&report,true)==ESP_FAIL && report.status==9 && cancelled==1);
    loss=0;auth_status=7;
    assert(pair_selected(&report,true)==ESP_FAIL && report.status==7 && !delay);
    auth_status=0;
    assert(pair_selected(&report,true)==ESP_OK && delay==5500);
    saved=1;delay=0;
    assert(pair_selected(&report,true)==ESP_OK && !delay && started==4);
    classic.events=0;
    prop.type=ESP_BT_GAP_DEV_PROP_EIR;
    classic_gap(ESP_BT_GAP_DISC_RES_EVT,&p);
    assert(classic.matches==1);
    p.disc_res.bda[0]=2;
    classic_gap(ESP_BT_GAP_DISC_RES_EVT,&p);
    assert(classic.matches==2);
    record r={{7}};
    esp_sdp_cb_param_t s={.search={0,1,&r,{2}}};
    classic_sdp(ESP_SDP_SEARCH_COMP_EVT,&s);
    assert(!classic.events);
    s.search.remote_addr[0]=1;
    for(int i=-1;i<=31;i++){
        r.hdr.rfcomm_channel_number=i;
        classic_sdp(ESP_SDP_SEARCH_COMP_EVT,&s);
        assert(valid_channel()==(i>=1 && i<=30));
    }
    s.search.status=1;
    r.hdr.rfcomm_channel_number=7;
    classic_sdp(ESP_SDP_SEARCH_COMP_EVT,&s);
    assert(!valid_channel());
    test_spp();
}
'''
(out / 'classic.c').write_text(program, encoding='utf-8')
