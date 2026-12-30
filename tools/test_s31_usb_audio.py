"""Native checks of production S31 charger ownership, routing and PCM packing."""
from pathlib import Path
import re
import sys

root = Path(__file__).resolve().parents[1]
out = Path(sys.argv[1]); out.mkdir(parents=True, exist_ok=True)

def function(signature):
    s = (root/'main/audio/audio_radio_s31.cpp').read_text(encoding='utf-8')
    start = s.index(signature); end = s.index('{', start + len(signature.rstrip('{')))+1; depth=1
    while depth:
        depth += (s[end]=='{')-(s[end]=='}'); end+=1
    return s[start:end]

port = (root/'main/boards/MyPaperS31/UsbAudioPort.cpp').read_text(encoding='utf-8')
port = re.sub(r'^#include ["<].*[">]\n', '', port, flags=re.M)
program = r'''
#include <atomic>
#include <array>
#include <algorithm>
#include <string>
#include <iterator>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include "audio/S31UsbPcm.h"
#include "boards/MyPaperS31/ChargerState.h"
using esp_err_t=int;
using nvs_handle_t=int;
constexpr int ESP_ERR_INVALID_ARG=-5,NVS_READWRITE=1,NVS_READONLY=0;
int32_t saved_ma=0,pending_ma=0;
bool fail_commit=false;
esp_err_t nvs_open(const char*,int,int* handle){*handle=1;return 0;}
esp_err_t nvs_get_i32(int,const char*,int32_t* value){*value=saved_ma;return 0;}
esp_err_t nvs_set_i32(int,const char*,int32_t value){pending_ma=value;return 0;}
esp_err_t nvs_commit(int){if(fail_commit)return -1;saved_ma=pending_ma;return 0;}
void nvs_close(int){}
constexpr int ESP_OK=0,ESP_FAIL=-1,ESP_ERR_NOT_FOUND=-2,ESP_ERR_INVALID_STATE=-3,ESP_ERR_NOT_SUPPORTED=-4;
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGE(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define pdMS_TO_TICKS(x) (x)
void vTaskDelay(int){}
namespace mypaper::board::s31 { constexpr uint8_t charger_address=0x6b; bool hs=false; void usb_analog_switch_set(bool v){hs=v;} }
struct Bus {
    uint8_t regs[256]{}; int writes=0,fail_reg=-1; bool fail_always=false;
    bool readRegister(uint8_t a,uint8_t r,uint8_t *v,int,int){assert(a==0x6b);*v=regs[r];return true;}
    bool writeRegister8(uint8_t a,uint8_t r,uint8_t v,int){assert(a==0x6b);++writes;
        if(r==fail_reg){if(!fail_always)fail_reg=-1;return false;} regs[r]=v;return true;}
};
namespace m5 { Bus In_I2C; }
'''+port+r'''
namespace routing {
constexpr int AUDIO_OUTPUT_SPEAKER=0,AUDIO_OUTPUT_USB=1,AUDIO_OUTPUT_AUTO=2;
constexpr int AUDIO_PLAYBACK_PLAYING=1;
std::atomic<bool> s_force_speaker{false},s_active_usb{false},s_bt_ready{true},s_pause{false};
constexpr int BLUETOOTH_AUDIO_LOCAL=0,BLUETOOTH_AUDIO_RECEIVE=1,BLUETOOTH_AUDIO_TRANSMIT=2,BLUETOOTH_KEYBOARD_MIC=5;
std::atomic<int> s_bt_mode{0};
std::atomic<bool> s_bt_connected{false},s_tx_pending{false};
bool force_speaker_output(){return s_force_speaker.load();}
std::atomic<int> s_output_mode{AUDIO_OUTPUT_AUTO},s_usb_volume{20},s_state{AUDIO_PLAYBACK_PLAYING};
std::atomic<uint32_t> s_output_rate{16000},s_active_rate{16000};
bool s_usb_streaming=false,connected=true,pa=true,start_ok=true;
uint32_t s_source_rate=0,s_usb_preferred_rate=0;
bool s_local_slave=false,s_pending_unmute=false;
std::atomic<int> s_i2s_error{0};
bool host_on=false;
using audio_output_mode_t=int;
constexpr int ESP_ERR_INVALID_ARG=-5,AUDIO_PLAYBACK_PAUSED=2;
constexpr int portMAX_DELAY=1,pdTRUE=1;
std::atomic<bool> s_initialized{true},s_network_active{false},s_usb_loss_pause{false};
std::atomic<uint32_t> s_usb_retry_ms{0};
void *s_lock=nullptr,*s_worker=(void*)1;
std::mutex s_pcm_mutex,s_usb_lifecycle_mutex;
const char *NVS_MODE_KEY="mode";
int persisted_mode=0;
void load_settings(){} void ensure_sync(){}
int xSemaphoreTake(void*,int){return pdTRUE;} void xSemaphoreGive(void*){}
void save_u8(const char*,uint8_t value){persisted_mode=value;}
int64_t esp_timer_get_time(){return 1000000;}
int ensure_usb_host(){assert(s_output_mode!=AUDIO_OUTPUT_SPEAKER);host_on=true;s_usb_retry_ms=1000;return 0;}
bool usb_audio_output_wait_connected(int){return connected;}
void usb_audio_output_deinit(){host_on=false;}
void finish_usb_host(){usb_audio_output_deinit();s_usb_retry_ms=0;}
void *s_tx=(void*)1;
uint8_t s_usb_channels=2,s_usb_bits=16,s_source_pcm_bits=16,s_usb_preferred_bits=16;
unsigned starts=0,stops=0,volume=0,rate_supported=48000,bits_supported=16,channels_supported=2;
bool usb_audio_output_is_connected(){return connected;}
bool usb_audio_output_select_rate(uint32_t preferred,uint32_t limit,uint8_t c,uint8_t b,uint32_t *r){
    assert(preferred==s_source_rate && limit==0);
    if(c!=channels_supported || b!=bits_supported)return false;*r=rate_supported;return true;}
int usb_audio_output_set_volume(uint8_t v){volume=v;return 0;}
int usb_audio_output_start(uint32_t r,uint8_t c,uint8_t b){assert(r==rate_supported && c==channels_supported && b==bits_supported);++starts;return start_ok ? 0 : ESP_FAIL;}
int usb_audio_output_stop(){++stops;return 0;}
void pa_set(bool v){pa=v;}
'''+function('esp_err_t select_sink_locked(')+'\n'+function('esp_err_t audio_radio_set_output_mode(')+'\n'+function('void audio_radio_service_output(')+r'''
void test(){
    assert(select_sink_locked()==0 && s_active_usb && !pa && starts==0);
    s_source_rate=48000;
    assert(select_sink_locked()==0 && s_active_usb && s_active_rate==48000 && !pa && volume==20);
    assert(starts==1); assert(select_sink_locked()==0 && starts==1);
    s_source_rate=rate_supported=44100;
    assert(select_sink_locked()==0 && s_active_rate==44100 && starts==2);
    s_source_rate=rate_supported=96000;
    assert(select_sink_locked()==0 && s_active_rate==96000 && starts==3);
    s_source_rate=44100;rate_supported=48000;
    assert(select_sink_locked()==0 && s_active_rate==48000 && starts==4);
    s_output_mode=AUDIO_OUTPUT_SPEAKER;
    assert(select_sink_locked()==ESP_ERR_INVALID_STATE && s_active_usb && !pa);
    s_local_slave=true;
    assert(select_sink_locked()==0 && !s_active_usb && s_active_rate==16000 && !pa && s_pending_unmute && stops==1);
    pa=true; // First PCM block verified the speaker clock.
    s_output_mode=AUDIO_OUTPUT_USB;connected=false;
    assert(select_sink_locked()==ESP_ERR_NOT_FOUND && !s_active_usb);
    s_output_mode=AUDIO_OUTPUT_AUTO;
    assert(select_sink_locked()==0 && !s_active_usb);
    connected=true;start_ok=false;
    assert(select_sink_locked()==ESP_FAIL && !s_active_usb && pa);
    start_ok=true;
    connected=true;bits_supported=32;channels_supported=1;rate_supported=44100;
    assert(select_sink_locked()==0 && s_usb_channels==1 && s_usb_bits==32 && s_active_rate==44100);
    s_force_speaker=true;
    assert(select_sink_locked()==0 && !s_active_usb);
    s_force_speaker=false;s_source_pcm_bits=24;bits_supported=24;channels_supported=2;
    assert(select_sink_locked()==0 && s_usb_bits==24 && s_usb_preferred_bits==24);
    s_source_pcm_bits=16;
    assert(select_sink_locked()==0 && s_usb_bits==24); // Packed-24-only headset fallback.
    s_force_speaker=true;
    assert(select_sink_locked()==0 && !s_active_usb);
    s_force_speaker=false;s_output_mode=AUDIO_OUTPUT_USB;connected=false;
    assert(select_sink_locked(true)==0 && !s_active_usb); // Explicit resume after unplug.

    // Exercise the real setter: mode must be visible before optional Host init.
    s_output_mode=AUDIO_OUTPUT_SPEAKER;connected=true;bits_supported=16;channels_supported=2;
    assert(audio_radio_set_output_mode(AUDIO_OUTPUT_USB)==0 && host_on && s_active_usb && persisted_mode==AUDIO_OUTPUT_USB);
    assert(audio_radio_set_output_mode(AUDIO_OUTPUT_SPEAKER)==0 && !host_on && !s_active_usb);
    connected=false;
    assert(audio_radio_set_output_mode(AUDIO_OUTPUT_USB)==ESP_ERR_NOT_FOUND && !host_on && s_output_mode==AUDIO_OUTPUT_SPEAKER);
    assert(audio_radio_set_output_mode(AUDIO_OUTPUT_AUTO)==0 && host_on && !s_active_usb);
    connected=true;audio_radio_service_output();assert(s_active_usb);
    s_bt_mode=BLUETOOTH_AUDIO_TRANSMIT;s_local_slave=false;
    assert(audio_radio_set_output_mode(AUDIO_OUTPUT_SPEAKER)==ESP_ERR_INVALID_STATE);
    assert(s_active_usb && s_usb_streaming);
    s_bt_connected=true;
    assert(audio_radio_set_output_mode(AUDIO_OUTPUT_SPEAKER)==0 && !s_active_usb);
    s_tx_pending=true;
    assert(audio_radio_set_output_mode(AUDIO_OUTPUT_USB)==0 && s_active_usb && !s_tx_pending);
    s_bt_mode=0;s_bt_connected=false;s_local_slave=true;
    connected=false;audio_radio_service_output();
    assert(s_pause && s_usb_loss_pause && s_state==AUDIO_PLAYBACK_PAUSED);
    connected=true;audio_radio_service_output();
    assert(!s_pause && !s_usb_loss_pause && s_state==AUDIO_PLAYBACK_PLAYING);
    s_pause=true;s_state=AUDIO_PLAYBACK_PAUSED; // User pause must survive hot-plug polling.
    audio_radio_service_output();assert(s_pause && s_state==AUDIO_PLAYBACK_PAUSED);
    assert(audio_radio_set_output_mode(AUDIO_OUTPUT_SPEAKER)==0 && !host_on);
    s_initialized=false;s_worker=nullptr;connected=false;
    assert(audio_radio_set_output_mode(AUDIO_OUTPUT_USB)==0 && host_on);
    assert(audio_radio_set_output_mode(AUDIO_OUTPUT_SPEAKER)==0 && !host_on);
}
}
'''+function('bool bt_version_at_least(')+'\n'+function('bool bt_can_set_sample(')+r'''
namespace diagnostics {
struct bluetooth_audio_probe_t {
    char version[64];
    unsigned baseline_hz=0,measured_hz=0,restored_hz=0;
    bool restore_required=false;
};
constexpr unsigned DEFAULT_OUTPUT_RATE=16000, MAX_SLAVE_RATE=48000;
constexpr int BLUETOOTH_AUDIO_LOCAL=1, CODEC_DMA_FALLBACK_DESC_NUM=4, CODEC_DMA_FALLBACK_FRAME_NUM=160;
constexpr int ESP_ERR_INVALID_VERSION=-10,ESP_ERR_INVALID_RESPONSE=-11;
std::atomic<bool> s_call_audio_requested{false};
bool fast=false,wrong=false,stuck=false;
unsigned clock_hz=16000;
int query_bt_version(bluetooth_audio_probe_t &r,unsigned,bool){strcpy(r.version,"V1.14");return ESP_OK;}
int request_bt_mode(int mode,bool){assert(mode==1);return ESP_OK;}
int create_i2s(unsigned,unsigned,bool apll,bool high){assert(apll);fast=high;return ESP_OK;}
void measure_master_rate(unsigned *hz){*hz=clock_hz;}
enum class SampleReply { Unknown,Rejected,TxFailed };
SampleReply probe_sample_command(unsigned rate,unsigned &hz,bool){
    if(rate!=16000)clock_hz=wrong ? 48000 : rate;
    else if(!stuck)clock_hz=16000;
    hz=clock_hz;
    return SampleReply::Unknown;
}
'''+function('uint32_t snap_rate(')+'\n'+function('bool probe_matches(')+'\n'+function('esp_err_t probe_local_audio(')+r'''
void test(){
    for(unsigned target:{44100u,48000u,88200u,96000u}){
        bluetooth_audio_probe_t report{};
        assert(snap_rate(target-200)==target);
        assert(probe_local_audio(target,report)==ESP_OK && fast==(target>48000));
        assert(report.measured_hz==target && report.restored_hz==16000 && !report.restore_required);
    }
    bluetooth_audio_probe_t report{};
    wrong=true;
    assert(probe_local_audio(96000,report)==ESP_ERR_INVALID_RESPONSE && !report.restore_required);
    wrong=false;stuck=true;
    assert(probe_local_audio(88200,report)==ESP_ERR_INVALID_RESPONSE && report.restore_required);
    stuck=false;
    assert(probe_local_audio(96000,report)==ESP_OK && report.baseline_hz==88200 && clock_hz==16000);
    puts("Muted BH1098G diagnostics: 44.1/48/88.2/96 kHz, mismatch, failed restore and recovery PASS");
}
}
namespace speaker_return {
bool s_local_sample_supported=false;
struct bluetooth_audio_probe_t {char version[64];};
std::string version="V1.09";
int query_bt_version(bluetooth_audio_probe_t &report,unsigned){
    strcpy(report.version,version.c_str());
    return version.empty()?ESP_FAIL:ESP_OK;
}
'''+function('bool local_sample_supported(')+r'''
constexpr unsigned DEFAULT_OUTPUT_RATE=16000, MAX_SLAVE_RATE=48000, SPEAKER_DMA_DESC_NUM=10, CODEC_DMA_DESC_NUM=6, CODEC_DMA_FRAME_NUM=240,
    CODEC_DMA_FALLBACK_DESC_NUM=4, CODEC_DMA_FALLBACK_FRAME_NUM=160;
constexpr int BLUETOOTH_AUDIO_LOCAL=1,BLUETOOTH_AUDIO_TRANSMIT=2,ESP_ERR_NO_MEM=-7;
std::atomic<bool> s_stop{false};
std::atomic<int> s_bt_mode{1},s_i2s_error{0};
int mode_attempts=0,mode_failures=0,late_clocks=0;
bool start_local_mode(){
    assert(s_bt_mode==BLUETOOTH_AUDIO_LOCAL);
    ++mode_attempts;
    if(mode_failures){--mode_failures;return false;}
    return true;
}
constexpr unsigned MALLOC_CAP_INTERNAL=1,MALLOC_CAP_DMA=2;

std::atomic<bool> s_local_return_pending{true};
std::atomic<unsigned> s_output_rate{44100},s_bt_link_revision{1};
bool s_local_slave=false,s_transmit_slave=true,s_clock_uncertain=true,clocks=true,created=false;
unsigned s_rejected_rates=1,s_tx_clock_revision=0,measured=16000,sends=0;
bool uart_send(const char *cmd){
    assert(created && !strcmp(cmd,"AT+SAMPLE=16000\r"));++sends;return true;
}
bool uart_log_reply(unsigned){return false;}
bool s_slave_high_rate=false,apll_available=true,s_native_96=false,extended_ok=true;
unsigned dma_limit=10,dma_used=0;
int create_i2s(unsigned descriptors,unsigned,bool use_apll,bool extended=false){
    if(extended && !extended_ok)return ESP_ERR_INVALID_ARG;
    if(descriptors>dma_limit)return ESP_ERR_NO_MEM;
    dma_used=descriptors;
    if(use_apll && !apll_available)return ESP_ERR_INVALID_ARG;
    s_slave_high_rate=use_apll;created=true;return ESP_OK;
}
void destroy_i2s(){created=false;}
unsigned after_command=16000;
unsigned measure_master_rate(unsigned* raw=nullptr,bool switching=false){
    assert(created && raw);
    if(late_clocks){--late_clocks;return *raw=0;}
    if(!clocks)return *raw=0;
    return *raw=switching && measured==44100 ? after_command : measured;
}
'''+function('bool probe_matches(')+'\n'+function('bool configure_sink_clock()')+r'''
void test(){
    assert(configure_sink_clock() && sends==0 && !s_local_return_pending && s_slave_high_rate);
    assert(s_local_slave && !s_transmit_slave && !s_clock_uncertain && s_output_rate==16000);
    destroy_i2s();
    assert(configure_sink_clock() && sends==0); // Normal local startup.
    destroy_i2s();
    version="V1.14";
    assert(dma_used==10);
    for(unsigned limit : {6u,4u}) {
        dma_limit=limit;
        assert(configure_sink_clock() && dma_used==limit && s_slave_high_rate && !s_native_96);
        destroy_i2s();
    }
    dma_limit=10;extended_ok=false;
    assert(configure_sink_clock() && !s_native_96 && s_slave_high_rate);
    destroy_i2s();extended_ok=true;
    mode_attempts=0;late_clocks=1;
    assert(configure_sink_clock() && mode_attempts==2 && s_local_slave && s_slave_high_rate);
    destroy_i2s();
    mode_attempts=0;mode_failures=1;
    assert(configure_sink_clock() && mode_attempts==2 && s_local_slave);
    destroy_i2s();
    mode_attempts=0;mode_failures=2;
    assert(!configure_sink_clock() && mode_attempts==2 && !created);
    mode_attempts=0;clocks=false;
    assert(!configure_sink_clock() && mode_attempts==2 && !created && !s_local_slave);
    clocks=true;
    puts("BH1098G late clocks, missing clocks and local mode retry PASS");
    s_local_return_pending=true;measured=44100;
    assert(configure_sink_clock() && sends==1 && s_output_rate==16000);
    destroy_i2s();
    s_local_return_pending=true;after_command=44100;
    assert(!configure_sink_clock() && !created && s_i2s_error!=ESP_OK);
    s_local_return_pending=true;clocks=false;
    assert(!configure_sink_clock() && !created && s_i2s_error!=ESP_OK);
    clocks=true;measured=16000;
    for(auto v : {"V1.08","V0.99","V1.09test","V1.65536","V1.","1.14",""}) {
        version=v;
        assert(configure_sink_clock() && !s_local_sample_supported && !s_slave_high_rate && s_output_rate==16000);
        destroy_i2s();
    }
    version="V1.08";s_local_return_pending=true;measured=44100;
    const unsigned before=sends;
    assert(!configure_sink_clock() && sends==before && !created);
    measured=16000;
    for(auto v : {"V1.09","V1.10","V1.14","V2.00"}) {
        version=v;
        assert(configure_sink_clock() && s_local_sample_supported && s_slave_high_rate);
        assert(s_native_96==(version=="V1.14" || version=="V2.00"));
        destroy_i2s();
    }
    puts("BH1098G local SAMPLE version gate and unknown firmware fallback PASS");
    apll_available=false;
    assert(configure_sink_clock() && !s_slave_high_rate && s_output_rate==16000);
    destroy_i2s();
    s_bt_mode=BLUETOOTH_AUDIO_TRANSMIT;measured=48000;
    assert(!configure_sink_clock() && !created && s_i2s_error==ESP_ERR_INVALID_STATE);
    puts("BT to speaker: native 16k, cold path, inherited 44k, wrong or absent clock PASS");
}
}
namespace tx {
namespace pins { constexpr int io_address=32; }
namespace m5 { struct Bus { bool readRegister(int,int,uint8_t*,int,int){return true;} } In_I2C; }
constexpr unsigned PCA_PA_MASK=16,PCA_CALL_ROUTE_MASK=64;
constexpr int AUDIO_PLAYBACK_PAUSED=2;
std::atomic<bool> s_speaker_retry{false};
int s_worker=1,failures=0;
constexpr int ESP_ERR_TIMEOUT=-8;
constexpr unsigned DEFAULT_OUTPUT_RATE=16000;
std::atomic<bool> s_bt_connected{true},s_stop{false},s_call_audio_requested{false},s_bt_switching{false};
std::atomic<unsigned> s_bt_link_revision{1},s_output_rate{16000},s_active_rate{16000};
unsigned s_tx_clock_revision=1,s_rejected_rates=0,clock_rate=44100,commands=0;
bool s_native_96=false;
unsigned reject_above=96000,local_attempts=0;
bool s_clock_uncertain=false,disconnect=false,s_slave_high_rate=true,s_local_sample_supported=true;
bool late_a2dp=false;
int64_t esp_timer_get_time(){return 0;}
int s_tx=1,s_rx=1;
std::mutex s_backend_mutex;
int read_bt_events(const char*,int,bool=false){return clock_rate==16000?ESP_FAIL:ESP_OK;}
bool uart_send(const char* cmd){++commands;assert(cmd[strlen(cmd)-1]=='\r');return true;}
unsigned measure_master_rate(unsigned* measured,bool){
    if(disconnect)s_bt_connected=false;
    if(late_a2dp){
        late_a2dp=false;++s_bt_link_revision;clock_rate=48000;
        *measured=30000;return 0;
    }
    return *measured=clock_rate;
}
int i2s_channel_disable(int){return 0;} int i2s_channel_enable(int){return 0;}
'''+function('bool probe_matches(')+'\n'+function('constexpr uint32_t playback_clock(')+'\n'+function('bool adapt_transmit_locked(')+r'''
constexpr int BLUETOOTH_AUDIO_TRANSMIT=2,BLUETOOTH_AUDIO_LOCAL=0,AUDIO_PLAYBACK_PLAYING=1;
std::atomic<int> s_bt_mode{2},s_state{1};
std::atomic<bool> s_active_usb{false},s_call_audio{false},s_ringtone_playback{false},s_pause{false};
bool s_usb_streaming=false,s_transmit_slave=true,s_local_slave=false,s_pending_unmute=false;
unsigned s_source_rate=0,s_usb_preferred_rate=0,s_source_pcm_bits=16,s_usb_preferred_bits=16;
bool usb_audio_output_is_connected(){return false;}
constexpr int AUDIO_OUTPUT_AUTO=2,AUDIO_OUTPUT_USB=1;
std::atomic<int> s_output_mode{0};
std::atomic<bool> s_tx_pending{false},s_usb_loss_pause{false},s_bt_ready{true};
int select_sink_locked(){
    if (!s_bt_ready || !s_bt_connected || !s_tx || s_output_mode==AUDIO_OUTPUT_USB) return ESP_FAIL;
    s_active_usb=false;s_active_rate=s_output_rate.load();return ESP_OK;
}
enum class SampleReply { Rejected, Echo, TxFailed };
SampleReply probe_sample_command(unsigned rate,unsigned &measured,bool,bool){
    assert(s_bt_mode==BLUETOOTH_AUDIO_LOCAL && s_local_slave && s_local_sample_supported);
    assert(s_slave_high_rate || rate==DEFAULT_OUTPUT_RATE);
    ++local_attempts;
    measured=rate>reject_above ? 16000 : rate;return SampleReply::Echo;
}
'''+function('bool set_local_clock(uint32_t target)')+r'''
bool pa=false;
bool pa_set(bool on){pa=on;return true;}
std::atomic<bool> s_local_return_pending{false};
std::atomic<uint64_t> s_played_time_us{67500000};
std::mutex s_pcm_mutex,s_pa_mutex;
bool s_uart_installed=true,s_bt_line_overflow=false;
int s_bt_line_size=0,UART_NUM_1=1;
void uart_flush_input(int){}
int request_bt_mode(int){assert(!s_tx && !s_rx && !pa);return ESP_OK;}
void publish_bt_link(bool b){s_bt_connected=b;}
void destroy_i2s(){s_tx=s_rx=0;}
bool restore_speaker_locked(){return !pa;}
bool configure_sink_clock(){if(failures){--failures;return false;}s_tx=s_rx=1;s_local_slave=s_bt_mode==0;s_transmit_slave=!s_local_slave;s_clock_uncertain=false;s_output_rate=16000;return true;}
'''+function('esp_err_t return_playback_to_speaker()\n{')+r'''
'''+function('bool pcm_held()')+'\n'+function('esp_err_t begin_playback_to_bt()')+'\n'+function('bool finish_playback_to_bt()')+r'''
'''+function('bool adapt_playback_locked(uint32_t source)\n{')+r'''
void test(){
    s_bt_mode=BLUETOOTH_AUDIO_LOCAL;s_transmit_slave=false;
    assert(!adapt_playback_locked(44100) && !pa);
    s_bt_mode=BLUETOOTH_AUDIO_TRANSMIT;s_transmit_slave=true;
    assert(adapt_playback_locked(44100) && s_active_rate==16000);
    assert(adapt_transmit_locked(44100) && commands==0);
    clock_rate=48000;
    ++s_bt_link_revision;
    s_slave_high_rate=false;
    assert(!adapt_transmit_locked(48000) && s_clock_uncertain);
    s_slave_high_rate=true;
    assert(adapt_transmit_locked(48000) && s_active_rate==48000);
    clock_rate=16000;
    ++s_bt_link_revision;
    assert(adapt_transmit_locked(44100) && s_active_rate==16000);
    assert(adapt_transmit_locked(44100) && commands==0);
    s_source_rate=0; // New song, same link and source format.
    clock_rate=44100;
    assert(adapt_playback_locked(44100) && commands==0 && s_active_rate==16000);
    ++s_bt_link_revision;
    assert(adapt_playback_locked(44100) && commands==0 && s_active_rate==44100);
    late_a2dp=true;++s_bt_link_revision;
    assert(adapt_playback_locked(44100) && !late_a2dp && commands==0 && s_active_rate==48000);
    clock_rate=0;
    ++s_bt_link_revision;
    assert(!adapt_transmit_locked(48000) && s_clock_uncertain);
    clock_rate=48000;disconnect=true;
    assert(!adapt_transmit_locked(48000) && s_clock_uncertain);
    for(bool paused : {true,false}){
        s_bt_mode=2;s_transmit_slave=true;s_local_slave=false;s_bt_connected=true;
        s_pause=paused;s_state=paused?2:1;
        assert(return_playback_to_speaker()==ESP_OK && s_pending_unmute && !pa);
        assert(s_pause==paused && s_played_time_us==67500000 && s_active_rate==16000);
        s_pause=false;s_state=1;
        s_source_rate=0;s_rejected_rates=1;
        assert(adapt_playback_locked(44100) && pa && !s_pending_unmute);
        assert(s_active_rate==44100 && s_rejected_rates==0);
        assert(adapt_playback_locked(48000) && s_active_rate==48000);
        assert(adapt_playback_locked(96000) && s_active_rate==48000);
        s_native_96=true;
        for(unsigned hz:{88200u,96000u}){
            s_source_rate=0;reject_above=48000;
            assert(adapt_playback_locked(hz) && s_active_rate==hz/2);
            auto tries=local_attempts;
            assert(adapt_playback_locked(hz) && s_active_rate==hz/2 && local_attempts==tries);
            s_source_rate=0;reject_above=96000;
            assert(adapt_playback_locked(hz) && s_active_rate==hz);
            s_source_rate=0;reject_above=16000;
            assert(adapt_playback_locked(44100) && s_active_rate==16000);
            assert(adapt_playback_locked(hz) && s_active_rate==16000);
            reject_above=96000;
        }
        s_native_96=false;s_source_rate=0;
        s_ringtone_playback=true;
        assert(adapt_playback_locked(44100) && s_active_rate==16000);
        s_ringtone_playback=false;s_slave_high_rate=false;
        assert(adapt_playback_locked(48000) && s_active_rate==16000);
        s_slave_high_rate=true;
        s_local_sample_supported=false;s_clock_uncertain=true;clock_rate=16000;disconnect=false;
        assert(adapt_playback_locked(44100) && s_active_rate==16000 && !s_clock_uncertain);
        assert(!set_local_clock(48000));
        s_local_sample_supported=true;s_clock_uncertain=false;
        for(bool usb : {false,true}){
            s_pause=paused;s_state=paused?2:1;s_active_usb=usb;s_output_mode=usb?1:0;
            assert(begin_playback_to_bt()==ESP_OK && !pa && s_tx_pending);
            assert(!finish_playback_to_bt() && pcm_held()==(paused || !usb));
            s_bt_connected=true;failures=1;
            assert(!finish_playback_to_bt() && s_tx_pending && s_active_usb==usb);
            assert(finish_playback_to_bt() && !s_tx_pending && !s_active_usb && !pa);
            assert(s_worker && s_played_time_us==67500000 && pcm_held()==paused);
            assert(return_playback_to_speaker()==ESP_OK && s_pause==paused);
        }
        s_pause=false;s_state=1;
    }
    failures=1;
    assert(return_playback_to_speaker()==ESP_OK && !s_pause && !s_speaker_retry);
    failures=2;
    assert(return_playback_to_speaker()==ESP_FAIL && s_pause && s_speaker_retry && !pa);
    assert(s_played_time_us==67500000 && s_worker && s_state==AUDIO_PLAYBACK_PAUSED);
    assert(return_playback_to_speaker()==ESP_OK && !s_speaker_retry && s_played_time_us==67500000);
    puts("BT TX passive clock, reconnect, speaker handoff, retry and pause preservation PASS");
}
}
namespace inquiry {
constexpr int ESP_ERR_TIMEOUT=-8, ESP_ERR_NOT_FINISHED=-9, UART_NUM_1=1;
struct bluetooth_audio_probe_t {
    char version[64];
    uint32_t baseline_hz, measured_hz, restored_hz;
    bool restore_required;
};
struct BtScanReply { size_t bytes=0; bool started=false; };
enum class BtLinkEvent { None, Connected, Disconnected };
constexpr std::string_view reconnect_name_prefix="RECONNECT DEVICE NAME";
constexpr std::string_view connected_name_prefix="CONNECTED DEVICE NAME";
std::atomic<bool> s_bt_connected{false},s_call_audio_requested{false};
std::mutex s_bt_devices_mutex;
char s_bt_line[160]{},s_bt_pending_name[64]{},s_bt_peer_name[64]{},s_bt_name[64]{};
size_t s_bt_line_size=0;
bool s_bt_line_overflow=false;
int64_t now=0;
std::string incoming;
int64_t esp_timer_get_time(){return now;}
int uart_read_bytes(int,uint8_t *dst,size_t capacity,int){
    now+=20000;
    const auto n=std::min(capacity,incoming.size());
    memcpy(dst,incoming.data(),n);incoming.erase(0,n);return int(n);
}
constexpr int BLUETOOTH_AUDIO_LOCAL=1,BLUETOOTH_AUDIO_TRANSMIT=2,BLUETOOTH_AUDIO_RECEIVE=3;
std::atomic<int> s_bt_mode{2},s_bt_link_revision{0},s_bt_scan_revision{0};
struct bluetooth_audio_device_t{char address[13];char name[64];};
std::array<bluetooth_audio_device_t,2> s_bt_devices{{{"001122334455","Scan Headset"}}};
size_t s_bt_device_count=1;
size_t bluetooth_audio_recent(bluetooth_audio_device_t *out,size_t){
    out[0]={"ABCDEF123456","Known Headset"};return 1;
}
constexpr int ESP_ERR_NVS_NOT_FOUND=-10,ESP_ERR_INVALID_VERSION=-11,BT_BOOT_SETTLE_MS=1200,pdPASS=1;
constexpr const char *NVS_NAMESPACE="audio_out",*NVS_BT_VERSION_KEY="bt_version";
std::mutex s_version_mutex,s_backend_mutex;
char s_bt_version[64]{};
std::atomic<bool> s_initialized{false},s_bt_running{false},s_call_audio{false};
bool s_uart_installed=false,airplane=false;
std::string stored,answer;
int queries=0,writes=0,starts=0;
int nvs_get_str(int,const char*,char *dst,size_t *len){
    if(stored.empty() || *len<=stored.size())return ESP_ERR_NVS_NOT_FOUND;
    strcpy(dst,stored.c_str());return ESP_OK;
}
int nvs_set_str(int,const char*,const char *value){stored=value;++writes;return ESP_OK;}
int nvs_erase_key(int,const char*){stored.clear();++writes;return ESP_OK;}
bool start_uart(){++starts;s_uart_installed=true;return true;}
void uart_driver_delete(int){}
void uart_flush_input(int){incoming.clear();}
bool uart_send(const char *cmd){
    assert(!strcmp(cmd,"AT+GVER=1\r\n"));++queries;incoming=answer;return true;
}
bool wifi_setting_airplane_mode(){return airplane;}
int xTaskCreate(void (*fn)(void*),const char*,int,void*,int,void*){fn(nullptr);return pdPASS;}
void vTaskDelete(void*){}
'''+function('void cache_bt_version(')+'\n'+function('bool bluetooth_audio_cached_version(')+r'''
'''+function('bool valid_bt_address(')+'\n'+function('std::string_view peer_address(')+'\n'+function('void publish_bt_link(bool connected, std::string_view reported_name = {})')+r'''
'''+function('std::string_view reported_peer_name(')+'\n'+function('BtLinkEvent bt_link_event(')+r'''
'''+function('bool observe_bt_line(')+r'''
'''+function('esp_err_t read_bt_events(const char *expected, uint32_t timeout_ms, bool interrupt_for_call = false,')+r'''
'''+function('esp_err_t query_bt_version(bluetooth_audio_probe_t &report, uint32_t timeout_ms, bool refresh)\n{')+r'''
int query_bt_version(bluetooth_audio_probe_t &report,unsigned ms){return query_bt_version(report,ms,false);}
'''+function('void bluetooth_audio_init_version()')+r'''
void test(){
    unsigned echoes=0;
    incoming=std::string(127,'a')+std::string("\1\0\0\0\1\0\0\0\r",9);
    read_bt_events(nullptr,120,false,nullptr,nullptr,&echoes);
    assert(echoes==2);

    s_bt_mode=BLUETOOTH_AUDIO_LOCAL;
    bluetooth_audio_probe_t report{};
    airplane=true;bluetooth_audio_init_version();assert(!starts && !queries);
    airplane=false;answer="AT+GVER=V1.09\r\n";
    bluetooth_audio_init_version();
    assert(stored=="V1.09" && starts==1 && queries==1 && writes==1 && !s_uart_installed);
    s_bt_version[0]=0;bluetooth_audio_init_version();
    assert(query_bt_version(report,500)==ESP_OK && !strcmp(report.version,"V1.09"));
    assert(starts==1 && queries==1 && writes==1);
    assert(query_bt_version(report,500,true)==ESP_OK && writes==1 && queries==2);
    answer="AT+GVER=V1.14\r\n";
    assert(query_bt_version(report,500,true)==ESP_OK && stored=="V1.14" && writes==2);
    answer="AT+GVER=V1.14bad\r\n";
    assert(query_bt_version(report,500,true)==ESP_ERR_INVALID_VERSION && stored=="V1.14");
    answer.clear();
    assert(query_bt_version(report,500,true)==ESP_ERR_TIMEOUT && stored=="V1.14");
    s_bt_mode=BLUETOOTH_AUDIO_RECEIVE;
    observe_bt_line("AT+UPDATE=99");assert(stored=="V1.14");
    observe_bt_line("AT+UPDATE=100");assert(stored.empty() && !s_bt_version[0]);
    s_bt_mode=BLUETOOTH_AUDIO_LOCAL;stored="invalid";answer="AT+GVER=V1.08\r\n";
    bluetooth_audio_init_version();assert(stored=="V1.08" && starts==2);
    s_bt_mode=BLUETOOTH_AUDIO_TRANSMIT;
    puts("BH1098G NVS: boot, cache hit, refresh, bad response, update and airplane mode PASS");
    auto run=[](const char* suffix){
        now=0;s_bt_connected=false;
        incoming=std::string("INQUIRING START\r\n")+suffix;
        BtScanReply scan;
        auto result=read_bt_events("INQ COMPLETE",20000,true,&scan);
        assert(scan.started);return result;
    };
    assert(run("INQ COMPLETE\r\n")==ESP_OK && !s_bt_connected);
    assert(run("RECONNECT DEVICE NAME: Pods\r\n")==ESP_ERR_TIMEOUT && !s_bt_connected);
    assert(run("CONNECT SUCCESS\r\n")==ESP_OK && s_bt_connected && now<100000);
    assert(run("CONNECT SUCCESS\r\nDISCONNECT\r\n")==ESP_ERR_TIMEOUT && !s_bt_connected);
    assert(run("CONNECT SUCCESS\r\nREMOTE DISCON\r\n")==ESP_ERR_TIMEOUT && !s_bt_connected);
    assert(run("CONNECTED: ab:cd:ef:12:34:56\r\n")==ESP_OK && !strcmp(s_bt_peer_name,"Known Headset"));
    assert(run("A2DP CONNECTED: 001122334455\r\n")==ESP_OK && !strcmp(s_bt_peer_name,"Scan Headset"));
    assert(run("RECONNECT DEVICE NAME: Pods\r\nCONNECT SUCCESS\r\n")==ESP_OK && !strcmp(s_bt_peer_name,"Pods"));
    assert(run("CONNECT SUCCESS: New Headset\r\n")==ESP_OK && !strcmp(s_bt_peer_name,"New Headset"));
    assert(run("CONNECT SUCCESS\r\n")==ESP_OK && !s_bt_peer_name[0]);
    auto revision=s_bt_link_revision.load();
    for(auto event : {"A2DP CONNECTED","SETUP SCO","DISC SCO"}) {
        observe_bt_line(event);
        assert(s_bt_connected && s_bt_link_revision>revision);
        revision=s_bt_link_revision.load();
    }
    puts("BT peer names from scan, address, reconnect and unnamed link PASS");
    puts("BH1098G scan completion, pending reconnect and link during scan PASS");
}
}
namespace bt_rename {
constexpr int BLUETOOTH_AUDIO_LOCAL=1,BLUETOOTH_AUDIO_RECEIVE=3,UART_NUM_1=1,BT_BOOT_SETTLE_MS=1200;
constexpr int ESP_ERR_TIMEOUT=-8,ESP_ERR_NOT_FINISHED=-9,ESP_ERR_INVALID_RESPONSE=-10;
using inquiry::s_bt_name;
struct bluetooth_audio_probe_t { char version[64]; };
std::mutex s_backend_mutex,s_bt_devices_mutex,s_pa_mutex;
std::atomic<int> s_bt_mode{2},s_bt_alert_restore{1};
std::atomic<bool> s_initialized{false},s_bt_running{false},s_call_audio{false},s_call_audio_requested{false},s_bt_switching{false};
bool s_uart_installed=true,s_bt_line_overflow=false,mismatch=false,fail_restore=false,pa=false;
int s_bt_line_size=0,writes=0,restored=0;
std::string version="V1.09",device="Old";
int query_bt_version(bluetooth_audio_probe_t &report,unsigned){
    strcpy(report.version,version.c_str());return ESP_OK;
}
bool wifi_setting_airplane_mode(){return false;}
bool restore_speaker_locked(){pa=false;return true;}
bool pa_set(bool on){pa=on;return true;}
void publish_bt_link(bool){}
void uart_flush_input(int){}
void sink_deinit(){}
int request_bt_mode(int mode,bool){restored=mode;return fail_restore?ESP_FAIL:ESP_OK;}
bool uart_send(const char* cmd){
    std::string line(cmd);
    if(line.starts_with("AT+SLBN=")){
        assert(!pa && line.ends_with("\r\n"));++writes;
        if(!mismatch)device=line.substr(8,line.size()-10);
    }
    return true;
}
int read_bt_events(const char*,int,bool,void* =nullptr,bluetooth_audio_probe_t *report=nullptr){
    if(report)strcpy(report->version,version.c_str());
    else strcpy(s_bt_name,device.c_str());
    return ESP_OK;
}
'''+function('void bluetooth_audio_get_name(')+'\n'+function('bool bluetooth_audio_valid_name(')+'\n'+function('static bool bt_can_rename(')+'\n'+function('esp_err_t bluetooth_audio_set_name(')+r'''
void test(){
    assert(!bluetooth_audio_valid_name("") && !bluetooth_audio_valid_name("a\r\nAT"));
    assert(!bluetooth_audio_valid_name(std::string(64,'b').c_str()));
    assert(!bt_can_rename("V1.03") && !bt_can_rename("V1.09test") && bt_can_rename("V1.09"));
    version="V1.03";
    assert(bluetooth_audio_set_name("New")==ESP_ERR_NOT_SUPPORTED && !writes && !s_bt_switching);
    version="V1.09";
    for(int mode : {2,3,5}){
        s_bt_mode=mode;pa=mode==3;device="Old";writes=restored=0;
        assert(bluetooth_audio_set_name("Old")==ESP_OK && !writes && !restored);
        assert(bluetooth_audio_set_name("New")==ESP_OK && writes==1 && restored==mode && pa==(mode==3));
        assert(!s_bt_switching && !strcmp(s_bt_name,"New"));
    }
    mismatch=true;restored=0;
    assert(bluetooth_audio_set_name("Test")==ESP_ERR_INVALID_RESPONSE && restored==5);
    fail_restore=true;
    assert(bluetooth_audio_set_name("Test")==ESP_ERR_NOT_FINISHED && s_bt_mode==1 && !s_bt_switching);
    puts("BH1098G rename, version gate, readback and mode restore PASS");
}
}
namespace bt_device {
using bluetooth_audio_mode_t=int;
constexpr int BLUETOOTH_AUDIO_LOCAL=1,BLUETOOTH_AUDIO_TRANSMIT=2,BLUETOOTH_AUDIO_RECEIVE=3,BLUETOOTH_KEYBOARD_MIC=5;
std::atomic<int> s_bt_mode{1};
std::mutex s_backend_mutex;
std::atomic<bool> s_call_audio{false},s_call_audio_requested{false},s_bt_connected{false};
bool s_uart_installed=true;
bool wifi_setting_airplane_mode(){return false;}
int64_t esp_timer_get_time(){return 0;}
std::string tx,expected;
bool uart_send(const char *cmd){tx+=cmd;return true;}
bool uart_log_reply(int){return true;}
int read_bt_events(const char* reply,int,bool=false){expected=reply?reply:"";return ESP_OK;}
void publish_bt_link(bool on){s_bt_connected=on;}
'''+function('esp_err_t request_bt_mode(bluetooth_audio_mode_t mode, bool interrupt_for_call = false, uint32_t timeout_ms = 1600)')+'\n'+function('esp_err_t bluetooth_send_shortcut(')+r'''
void test(){
    assert(request_bt_mode(4)==ESP_ERR_INVALID_ARG && tx.empty());
    assert(request_bt_mode(5)==ESP_OK && tx=="AT+MODE=5\r\n" && expected=="SET MODE 5");
    tx.clear();
    assert(bluetooth_send_shortcut("LEFT")==ESP_ERR_INVALID_STATE && tx.empty());
    s_bt_mode=5;
    assert(bluetooth_send_shortcut("LEFT\r")==ESP_ERR_INVALID_ARG && tx.empty());
    assert(bluetooth_send_shortcut("LEFT")==ESP_OK && tx=="AT+SHORTCUT=LEFT\r" && expected=="AT+SHORTCUT=OK");
    tx.clear();
    assert(request_bt_mode(2)==ESP_OK && tx=="AT+TX=1\r\nAT+MODE=2\r\n");
    tx.clear();
    assert(request_bt_mode(3)==ESP_OK && tx=="AT+RX=1\r\nAT+MODE=3\r\n");
    puts("BH1098G keyboard/mic, shortcut validation and audio mode commands PASS");
}
}
int main(){
    bt_rename::test();
    inquiry::test();
    bt_device::test();
    diagnostics::test();
    speaker_return::test();
    tx::test();
    // Real boot entry must recover retained OTG before any Host owner starts.
    m5::In_I2C.regs[0x16]=0x1f;
    m5::In_I2C.regs[0x18]=0xc4;
    m5::In_I2C.regs[0x1e]=7;
    assert(s31_charger_restore_at_boot()==ESP_OK);
    assert(m5::In_I2C.regs[0x16]==0x2c && m5::In_I2C.regs[0x18]==0x84);
    assert(s31_charger_preset_ma()==1000);
    assert(s31_charger_set_preset_ma(2000)==ESP_ERR_INVALID_ARG);
    auto &regs=m5::In_I2C.regs;
    regs[2]|=0x35;regs[3]|=0xb0;regs[6]|=0x0d;regs[7]|=0xe0;
    for(int preset:{500,1000,1500}){
        assert(s31_charger_set_preset_ma(preset)==ESP_OK && saved_ma==preset);
        assert(mypaper::board::s31::charger::charge_ma(regs[2],regs[3])==preset/80*80);
        assert(mypaper::board::s31::charger::input_ma(regs[6],regs[7])==preset/80*80);
        assert((regs[2]&63)==0x35 && (regs[3]&240)==0xb0);
        assert((regs[6]&15)==0x0d && (regs[7]&240)==0xe0);
    }
    assert(s31_charger_restore_at_boot()==ESP_OK && s31_charger_preset_ma()==1500);
    uint8_t snapshot[256];memcpy(snapshot,regs,256);
    for(int reg:{2,3,6,7}){
        m5::In_I2C.fail_reg=reg;
        assert(s31_charger_set_preset_ma(1000)==ESP_FAIL);
        assert(!memcmp(snapshot,regs,256) && saved_ma==1500);
    }
    fail_commit=true;
    assert(s31_charger_set_preset_ma(500)==ESP_FAIL && !memcmp(snapshot,regs,256));
    fail_commit=false;
    uint8_t initial[256];
    for(unsigned i=0;i<256;++i) m5::In_I2C.regs[i]=uint8_t(i*3);
    m5::In_I2C.regs[0x18]&=~0x40;m5::In_I2C.regs[0x1e]=0;
    memcpy(initial,m5::In_I2C.regs,256);
    assert(s31_usb_audio_port_acquire()==0 && mypaper::board::s31::hs);
    assert(s31_charger_set_preset_ma(500)==ESP_ERR_INVALID_STATE && saved_ma==1500);
    assert((m5::In_I2C.regs[0x18]&0x40) && !(m5::In_I2C.regs[0x16]&0x33));
    assert((m5::In_I2C.regs[0x0c]>>6)==3 && (m5::In_I2C.regs[0x0d]&31)==15);
    const auto before=m5::In_I2C.writes;
    assert(s31_usb_audio_port_acquire()==0 && m5::In_I2C.writes==before);
    s31_usb_audio_port_release();
    assert(!mypaper::board::s31::hs && !memcmp(initial,m5::In_I2C.regs,256));
    for(uint8_t source=1;source<=7;++source) {
        m5::In_I2C.regs[0x1e]=source; const int writes=m5::In_I2C.writes;
        assert(s31_usb_audio_port_acquire()==ESP_ERR_INVALID_STATE && m5::In_I2C.writes==writes);
    }
    // A reset can leave our charger in OTG while the MCU ownership flag clears.
    m5::In_I2C.regs[0x1e]=7;m5::In_I2C.regs[0x18]|=0x40;m5::In_I2C.regs[0x16]&=~0x20;
    uint8_t reclaimed[256];memcpy(reclaimed,m5::In_I2C.regs,256);
    reclaimed[0x18]&=~0x40;reclaimed[0x16]|=0x20;
    assert(s31_usb_audio_port_acquire()==ESP_OK && mypaper::board::s31::hs);
    s31_usb_audio_port_release();
    assert(s31_usb_audio_port_is_released() && !memcmp(reclaimed,m5::In_I2C.regs,256));
    for(uint8_t external=1;external<=6;++external) {
        m5::In_I2C.regs[0x1e]=external;m5::In_I2C.regs[0x18]|=0x40;
        const int writes=m5::In_I2C.writes;
        assert(s31_usb_audio_port_acquire()==ESP_ERR_INVALID_STATE && m5::In_I2C.writes==writes);
    }
    memcpy(m5::In_I2C.regs,initial,256);
    m5::In_I2C.regs[0x1e]=0;
    for(int reg : {0x16,0x0a,0x0b,0x0c,0x0d,0x18}) {
        m5::In_I2C.fail_reg=reg;
        assert(s31_usb_audio_port_acquire()==ESP_FAIL && !mypaper::board::s31::hs);
        assert(!memcmp(initial,m5::In_I2C.regs,256));
    }
    assert(s31_usb_audio_port_acquire()==0);
    m5::In_I2C.fail_always=true;m5::In_I2C.fail_reg=0x18;
    s31_usb_audio_port_release();
    assert(!s31_usb_audio_port_is_released()); // Must veto light sleep.
    assert(s31_usb_audio_port_acquire()==ESP_FAIL); // Cannot reuse a half-restored role.
    m5::In_I2C.fail_always=false;m5::In_I2C.fail_reg=-1;
    s31_usb_audio_port_release();
    assert(s31_usb_audio_port_is_released() && !memcmp(initial,m5::In_I2C.regs,256));
    using s31_usb_pcm::pack;
    const int16_t samples16[]={32767,-32768,8192,-8192};
    const auto *in=reinterpret_cast<const uint8_t *>(samples16); uint8_t buf[24]{};
    assert(pack(buf,in,2,16,2,16,65536)==8);
    const uint8_t exact16[]={255,127,0,128,0,32,0,224};assert(!memcmp(buf,exact16,8));
    assert(pack(buf,in,1,16,2,32,65536)==8);
    const uint8_t exact32[]={0,0,255,127,0,0,0,128};assert(!memcmp(buf,exact32,8));
    assert(pack(buf,in+4,1,16,1,16,65536)==2 && buf[0]==0 && buf[1]==0);
    pack(buf,in,1,16,2,16,0);for(int i=0;i<4;++i)assert(buf[i]==0);
    assert(pack(buf,in,1,16,2,24,65536)==6);
    const uint8_t expanded24[]={0,255,127,0,0,128};assert(!memcmp(buf,expanded24,6));
    const uint8_t native24[]={1,0,0,255,255,255,255,255,127,0,0,128};
    assert(pack(buf,native24,2,24,2,24,65536)==12 && !memcmp(buf,native24,12));
    const uint8_t half24[]={2,0,0,254,255,255};
    const uint8_t expected_half24[]={1,0,0,255,255,255};
    assert(pack(buf,half24,1,24,2,24,32768)==6 && !memcmp(buf,expected_half24,6));
    const uint8_t native32[]={1,0,0,0,255,255,255,255};
    assert(pack(buf,native32,1,32,2,32,65536)==8 && !memcmp(buf,native32,8));
    assert(pack(buf,native24,1,24,1,24,65536)==3 && buf[0]==0 && buf[1]==0 && buf[2]==0);
    assert(pack(buf,in,1,16,2,20,65536)==0);
    routing::test();
    puts("S31 USB audio: charger ownership/rollback, external VBUS veto, routes, stereo/mono PCM 16/24/32, low-bit preservation, gain, mute PASS");
}
'''
(out/'test.cpp').write_text(program,encoding='utf-8')
