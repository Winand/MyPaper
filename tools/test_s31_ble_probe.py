"""Exercise the S31 OTA probe callbacks with a simulated NimBLE peer."""
from pathlib import Path
import sys

root = Path(__file__).resolve().parents[1]
out = Path(sys.argv[1])
out.mkdir(parents=True, exist_ok=True)
src = (root / 'main/boards/MyPaperS31/BluetoothOtaProbe.c').read_text()
header = (root / 'main/boards/MyPaperS31/BluetoothOtaProbe.h').read_text()
program = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
typedef int esp_err_t;
enum {ESP_OK, ESP_FAIL, ESP_ERR_NOT_FOUND, ESP_ERR_INVALID_RESPONSE};
''' + header[header.index('typedef struct'):header.index('// Exclusive')] + r'''
typedef int SemaphoreHandle_t;
typedef int ble_addr_t;
typedef struct { int u; uint8_t value[16]; } ble_uuid128_t;
enum {BLE_HCI_ADV_RPT_EVTYPE_SCAN_RSP=4};
struct ble_gap_disc_desc {const uint8_t *data; int length_data,addr,rssi,event_type;};
struct ble_gatt_error {int status;};
struct ble_gatt_attr {int value;};
struct ble_gatt_dsc {ble_uuid128_t uuid; int handle;};
struct ble_gatt_chr {ble_uuid128_t uuid; int val_handle,def_handle,properties;};
struct ble_gatt_svc {int start_handle,end_handle; ble_uuid128_t uuid;};
struct packet {int len; uint8_t bytes[19];};
struct ble_gap_event {
    int type;
    struct ble_gap_disc_desc disc;
    struct { int status,conn_handle,reason,attr_handle; struct packet *om; }
        connect,enc_change,disconnect,notify_rx,disc_complete;
};
enum {BLE_GAP_EVENT_DISC,BLE_GAP_EVENT_DISC_COMPLETE,BLE_GAP_EVENT_CONNECT,
      BLE_GAP_EVENT_ENC_CHANGE,BLE_GAP_EVENT_NOTIFY_RX,BLE_GAP_EVENT_DISCONNECT,
      BLE_HS_EDONE,BLE_HS_ENOENT,BLE_HS_EINVAL,BLE_ATT_ERR_INSUFFICIENT_ENC,BLE_ATT_ERR_INSUFFICIENT_AUTHEN};
enum {BLE_GATT_CHR_PROP_NOTIFY=1,BLE_GATT_CHR_PROP_WRITE=2,BLE_GATT_CHR_PROP_WRITE_NO_RSP=4};
#define ESP_LOGI(...) ((void)0)
#define BLE_HS_ATT_ERR(x) (x)
#define xSemaphoreGive(x) ((void)0)
#define ble_addr_cmp(a,b) (*(a)-*(b))
#define ble_uuid_cmp(a,b) (*(a)-*(b))
#define ble_uuid_u16(a) (*(a))
#define ble_att_mtu(c) 185
#define OS_MBUF_PKTLEN(m) ((m)->len)
#define os_mbuf_copydata(m,o,l,d) (memcpy(d,(m)->bytes,l),0)
#define BLE_UUID_STR_LEN 37
static int discoveries, characteristics;
#define ble_gattc_disc_all_chrs(c,f,l,cb,a) (assert(f==1 && l==15),++characteristics,0)
#define ble_gattc_disc_all_dscs(...) 0
#define ble_gattc_disc_all_svcs(...) (++discoveries,0)
#define ble_gattc_exchange_mtu(...) 0
static int connects, subscriptions, queries, pairing;
#define ble_gap_connect(...) (++connects,0)
#define ble_gap_security_initiate(...) (++pairing,0)
#define ble_gattc_write_flat(c,h,b,n,cb,a) (assert(h==9 && n==2 && b[0]==1 && b[1]==0),++subscriptions,0)
#define ble_gattc_write_no_rsp_flat(c,h,b,n) (assert(h==5 && n==4 && !memcmp(b,"\1\0\0\0",4)),++queries,0)
#define OTA_UUID(n) {n,{n}}
''' + src[src.index('static const ble_uuid128_t service'):src.index('static void synced(')] + r'''
int main(void){
    const uint8_t name[]={11,9,'B','H','1','0','9','8','-','O','T','A'};
    const uint8_t mfg[]={2,1,6,17,255,0,1,'M','e','t','a','l','i','o',' ','E','i','n','k','_','4'};
    const uint8_t bad[]={8,9,'B','H','1','0','9','8'};
    const uint8_t uuid[18]={17,7,0xc0};
    struct ble_gap_disc_desc adv={.data=bad,.length_data=sizeof bad,.addr=11};
    consider(&adv);assert(probe.malformed==1 && !probe.matches);
    adv.data=mfg;adv.length_data=sizeof mfg;consider(&adv);
    assert(probe.matches==1 && probe.vendor==1);
    memset(&probe,0,sizeof probe);
    adv.data=uuid;adv.length_data=sizeof uuid;consider(&adv);assert(probe.matches==1);
    memset(&probe,0,sizeof probe);
    adv.data=name;adv.length_data=sizeof name;adv.event_type=4;
    struct ble_gap_event e={.type=BLE_GAP_EVENT_DISC_COMPLETE};
    gap(&e,NULL);assert(!connects && probe.result==ESP_ERR_NOT_FOUND);
    memset(&probe,0,sizeof probe);
    consider(&adv);consider(&adv);assert(probe.matches==1 && probe.responses==2 && probe.named==2);
    adv.addr=22;consider(&adv);gap(&e,NULL);assert(probe.matches==2 && !connects);
    memset(&probe,0,sizeof probe);consider(&adv);gap(&e,NULL);assert(connects==1);
    struct ble_gatt_error ok={0},end={BLE_HS_EDONE},auth={BLE_ATT_ERR_INSUFFICIENT_ENC};
    struct ble_gatt_svc svc={1,15,{0xc0}}, unrelated={16,24,{0x1800}};
    mtu_done(1,&ok,185,NULL);assert(discoveries==1);
    found_service(1,&ok,&unrelated,NULL);found_service(1,&end,NULL,NULL);
    assert(probe.finished && probe.report.status==BLE_HS_ENOENT && !characteristics && !queries);
    memset(&probe,0,sizeof probe);
    found_service(1,&ok,&svc,NULL);found_service(1,&ok,&svc,NULL);
    assert(probe.finished && probe.report.status==BLE_HS_EINVAL && !characteristics);
    memset(&probe,0,sizeof probe);
    found_service(1,&ok,&svc,NULL);found_service(1,&ok,&unrelated,NULL);
    found_service(1,&end,NULL,NULL);assert(characteristics==1);
    struct ble_gatt_chr tx={{0xc1},5,4,4},rx={{0xc2},8,7,1},other={{0xc3},11,10,1};
    characteristic(1,&ok,&tx,NULL);characteristic(1,&ok,&rx,NULL);
    characteristic(1,&ok,&other,NULL);characteristic(1,&end,NULL,NULL);
    assert(probe.rx_end==9 && !queries);
    struct ble_gatt_dsc dsc={{0x2902},9};
    descriptor(1,&ok,8,&dsc,NULL);descriptor(1,&end,8,NULL,NULL);
    assert(subscriptions==1 && !queries);
    subscribed(1,&auth,NULL,NULL);assert(pairing==1 && !queries);
    e.type=BLE_GAP_EVENT_ENC_CHANGE;gap(&e,NULL);assert(subscriptions==2);
    subscribed(1,&ok,NULL,NULL);assert(queries==1);
    struct packet p={18,{2,0,15,0}};
    e.type=BLE_GAP_EVENT_NOTIFY_RX;e.notify_rx.om=&p;e.notify_rx.attr_handle=8;
    gap(&e,NULL);assert(!probe.finished);
    p.len=19;p.bytes[1]=1;gap(&e,NULL);assert(!probe.finished);
    p.bytes[1]=0;p.bytes[8]=0x14;p.bytes[18]=2;gap(&e,NULL);
    assert(probe.finished && probe.result==ESP_ERR_INVALID_RESPONSE);
    probe.finished=false;p.bytes[18]=1;gap(&e,NULL);
    assert(probe.finished && probe.result==ESP_OK && probe.report.mcu[0]==0x14 && queries==1);
    puts("S31 BLE OTA probe: discovery, ambiguity, GATT, encrypted subscription, query and reply checks PASS");
}
'''
(out / 'test.c').write_text(program, encoding='utf-8')
