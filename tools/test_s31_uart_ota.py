"""Exercise the actual S31 UART OTA probe against a scripted BH1098G."""
from pathlib import Path
import sys

root = Path(__file__).resolve().parents[1]
out = Path(sys.argv[1])
out.mkdir(parents=True, exist_ok=True)
board = root / 'main/boards/MyPaperS31'
header = (board / 'BluetoothFirmware.h').read_text()
firmware = (board / 'BluetoothFirmware.cpp').read_text()
audio = (root / 'main/audio/audio_radio_s31.cpp').read_text()
program = r'''
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
using esp_err_t=int;
enum { ESP_OK,ESP_FAIL,ESP_ERR_INVALID_STATE,ESP_ERR_NOT_FINISHED,ESP_ERR_INVALID_RESPONSE,
       ESP_ERR_NOT_SUPPORTED,ESP_ERR_TIMEOUT,UART_NUM_1,BLUETOOTH_AUDIO_LOCAL };
#define ESP_LOGI(...)
#define ESP_LOGW(...)
#define portTICK_PERIOD_MS 1
#define pdMS_TO_TICKS(x) (x)
static int64_t now;
int64_t esp_timer_get_time(){return now;}
void vTaskDelay(int ticks){now+=ticks*1000;}
enum Scenario {READY,SILENT,NOT_READY,WRONG_SEQ,BAD_LEN,NORMAL,TRANSIENT};
static Scenario scenario;
static int queries,versions;
static std::deque<uint8_t> rx;
void uart_flush_input(int){rx.clear();}
int uart_wait_tx_done(int,int){return ESP_OK;}
int uart_read_bytes(int,uint8_t *dst,size_t size,int ticks){
    if(rx.empty()){now+=ticks*1000;return 0;}
    *dst=rx.front();rx.pop_front();return 1;
}
int uart_write_bytes(int,const void *data,size_t n){
    auto b=static_cast<const uint8_t*>(data);
    // A status check must never enter OTA, write data or reboot the chip.
    assert(n==4 && b[0]==1 && !b[1] && !b[2] && !b[3]);
    ++queries;
    if(scenario!=SILENT){
        uint8_t frame[19]={2,0,15,0};
        if(scenario==WRONG_SEQ) ++frame[1];
        if(scenario==BAD_LEN) frame[2]=14;
        frame[18]=scenario!=NOT_READY;
        rx.insert(rx.end(),frame,frame+4+frame[2]);
    }
    return int(n);
}
''' + header[header.index('namespace bluetooth_firmware'):]+firmware[firmware.index('namespace bluetooth_firmware'):firmware.index('bool query_ready(')] + '}\n' + firmware[firmware.index('esp_err_t query_ota_state'):firmware.index('esp_err_t transfer_image(')] + r'''
}
static std::mutex s_backend_mutex;
static std::atomic<bool> s_initialized,s_bt_running,s_call_audio,s_call_audio_requested,s_bt_firmware_busy,s_bt_switching;
static std::atomic<int> s_bt_mode{BLUETOOTH_AUDIO_LOCAL},s_bt_alert_restore{BLUETOOTH_AUDIO_LOCAL};
static bool s_uart_installed;
constexpr int BT_BOOT_SETTLE_MS=1200;
bool wifi_setting_airplane_mode(){return false;}
bool sink_init(){return s_uart_installed=true;}
void sink_deinit(){s_uart_installed=false;}
struct bluetooth_audio_probe_t {char version[64];};
int query_bt_version(bluetooth_audio_probe_t &r,int,bool refresh){
    assert(refresh && s_bt_firmware_busy && s_bt_switching);
    ++versions;
    r.version[0]=0;
    if(scenario!=NORMAL && !(scenario==TRANSIENT && versions==2))return ESP_ERR_TIMEOUT;
    strcpy(r.version,"V1.14");
    return ESP_OK;
}
''' + audio[audio.index('template<typename Operation>\nstatic esp_err_t with_firmware_uart'):audio.index('esp_err_t bluetooth_firmware::install(')] + r'''
int main(){
    bluetooth_firmware::UartProbe r;
    auto run=[&](Scenario s,int result,int v,int q){
        scenario=s;queries=versions=0;rx.clear();
        assert(bluetooth_firmware::probe_uart(r)==result);
        assert(queries==q && versions==v && !s_uart_installed && !s_bt_firmware_busy && !s_bt_switching);
    };
    s_initialized=true;run(READY,ESP_ERR_INVALID_STATE,0,0);s_initialized=false;
    run(READY,ESP_OK,2,1);assert(r.in_ota && r.ready==1);
    run(NOT_READY,ESP_OK,2,1);assert(r.in_ota && !r.ready);
    run(NORMAL,ESP_OK,1,0);assert(!r.in_ota);
    run(TRANSIENT,ESP_OK,2,0);assert(!r.in_ota);
    run(SILENT,ESP_ERR_TIMEOUT,2,1);assert(!r.in_ota);
    run(WRONG_SEQ,ESP_ERR_INVALID_RESPONSE,2,1);assert(!r.in_ota);
    run(BAD_LEN,ESP_ERR_INVALID_RESPONSE,2,1);assert(!r.in_ota);
    puts("S31 UART mode: 8 cases PASS");
}
'''
(out / 'uart.cpp').write_text(program, encoding='utf-8')
