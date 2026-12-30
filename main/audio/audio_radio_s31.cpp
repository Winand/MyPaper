// MyPaperS31 speaker backend.
//
// The board uses a BH1098G Bluetooth-audio SoC as the I2S *master* and DAC,
// followed by an NS4150B amplifier whose enable (PA_EN, P0.4) sits on the
// PCA9535 expander.  The ESP32-S31 therefore cannot choose the sample rate:
// it must follow the BCLK/WS the BH1098G generates.  We measure that rate from
// the I2S RX side and resample every source to it before writing I2S.
//
// The reference (Metalio E-INK4-Plus) selects BT mode 1 ("conversation") with
// AT+RX=2 / AT+MODE=1 on UART1 at 115200, then streams 32-bit stereo slots
// whose upper 16 bits carry signed 16-bit PCM.
//
// Local music uses the simple decoder; radio reuses the P4 HTTP/HLS GMF layer.
// Both feed this board's BH1098G sink through the public audio_radio.h API.

#include "audio/audio_radio.h"
#include "audio/S31Recorder.h"
#include "audio/S31Microphone.h"
#include "audio/S31CallAudio.h"
#include "wifi/wifi_setting.h"
#include "audio/file_duration.h"
#include "audio/usb_audio_output.h"
#include "audio/S31UsbPcm.h"
#include "boards/MyPaperS31/Pins.h"
#include "boards/MyPaperS31/BluetoothRadio.h"
#include "boards/MyPaperS31/BluetoothFirmware.h"
#include "boards/MyPaperS31/BluetoothOtaProbe.h"
#include <array>
#include <string_view>
#if CONFIG_MYPAPER_S31_CELLULAR
#include "boards/MyPaperS31/cellular/PhoneCallS31.h"
#endif

#include "esp_ae_bit_cvt.h"
#include "esp_ae_ch_cvt.h"
#include "esp_ae_rate_cvt.h"
#include "esp_audio_simple_dec.h"
#include "esp_audio_simple_dec_default.h"
#include "esp_audio_simple_player.h"
#include "esp_audio_simple_player_advance.h"
#include "esp_gmf_audio_dec.h"
#include "esp_gmf_rate_cvt.h"
#include "esp_gmf_ch_cvt.h"
#include "esp_gmf_bit_cvt.h"
#include "esp_hls_io.h"
#include "esp_gmf_io_http.h"
#include "esp_crt_bundle.h"
#include "media_lib_adapter.h"

#include <M5Unified.h>
#include <driver/gpio.h>
#include <driver/i2s_std.h>
#include <driver/uart.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_random.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <esp_netif.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <nvs.h>
#include <lwip/ip_addr.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <mutex>
#include <initializer_list>
#include <strings.h>
#include <cerrno>
#include <sys/stat.h>
#include <ctime>
#include <fcntl.h>
#include <unistd.h>

namespace pins = mypaper::board::s31;

namespace {

constexpr const char *TAG = "AUDIO_S31";

constexpr const char *NVS_NAMESPACE = "audio_out";
constexpr const char *NVS_MODE_KEY = "mode";
constexpr const char *NVS_SPK_VOLUME_KEY = "spk_volume";
constexpr const char *NVS_USB_VOLUME_KEY = "usb_volume";
constexpr const char *NVS_BT_VERSION_KEY = "bt_version";

constexpr uint32_t DEFAULT_OUTPUT_RATE = 16000;
constexpr uint32_t MAX_SLAVE_RATE = 48000;
#ifdef CONFIG_MYPAPER_USB_AUDIO_MAX_VOLUME
constexpr int USB_VOLUME_CEILING = CONFIG_MYPAPER_USB_AUDIO_MAX_VOLUME;
#else
constexpr int USB_VOLUME_CEILING = 10;
#endif
constexpr size_t INPUT_CHUNK_BYTES = 8192;
constexpr size_t OUTPUT_CHUNK_INITIAL = 16384;
constexpr size_t OUTPUT_CHUNK_MAX = 512 * 1024;
constexpr size_t WRITE_CHUNK_FRAMES = 512;
constexpr size_t PCM_WORKSPACE_BYTES = WRITE_CHUNK_FRAMES * 2 * sizeof(int32_t);
constexpr uint32_t WORKER_STACK_BYTES = 12288;
constexpr UBaseType_t WORKER_PRIORITY = 5;
// RadioActivity raises the UI task to 10. Decoding/resampling and the blocking
// I2S sink must run above it, otherwise a status redraw can exhaust the ~90 ms
// DMA queue. The sink blocks on I2S regularly, leaving time for UI and IO.
constexpr UBaseType_t NETWORK_AUDIO_PRIORITY = 12;
constexpr size_t NETWORK_HTTP_BUFFER_BYTES = 128 * 1024;
constexpr uint32_t LIVE_HTTP_PREROLL_BYTES = 32 * 1024;
constexpr uint32_t LIVE_HTTP_REBUFFER_BYTES = 16 * 1024;
constexpr int LIVE_HTTP_OPEN_TIMEOUT_MS = 12000;
constexpr int LIVE_HTTP_READ_TIMEOUT_MS = 3000;
// The BT/PA rail is switched on when the backend initializes, so the module
// still has to boot before it accepts AT commands.  200 ms was demonstrably
// too short (AT+RX=2 went unanswered); the reference board leaves the rail on
// for seconds before the same sequence.
constexpr uint32_t BT_BOOT_SETTLE_MS = 1200;
// Includes two RX/MODE attempts, a version cache miss and clock verification.
constexpr uint32_t BT_INIT_TIMEOUT_MS = 7000;
constexpr int64_t BT_INIT_TIMEOUT_US = BT_INIT_TIMEOUT_MS * 1000LL;


// PCA9535 register map.  P0.4 is PA_EN (NS4150B CTRL, active high) and
// P1.4 is the BT + PA power rail (active high).
constexpr uint8_t PCA_PORT0_OUTPUT = 0x02;
constexpr uint8_t PCA_PORT0_CONFIG = 0x06;
constexpr uint8_t PCA_PORT1_OUTPUT = 0x03;
constexpr uint8_t PCA_PORT1_CONFIG = 0x07;
constexpr uint8_t PCA_PA_MASK = 1u << (pins::pa_enable_io & 7);
constexpr uint8_t PCA_CALL_ROUTE_MASK = 1u << pins::cellular_audio_select_io;
constexpr uint8_t PCA_BT_POWER_MASK = 1u << (pins::bt_power_io & 7);

constexpr unsigned SPEAKER_DMA_DESC_NUM = 10; // 50 ms at 48 kHz
constexpr unsigned CODEC_DMA_DESC_NUM = 6;
constexpr unsigned CODEC_DMA_FRAME_NUM = 240;
constexpr unsigned CODEC_DMA_FALLBACK_DESC_NUM = 4;
constexpr unsigned CODEC_DMA_FALLBACK_FRAME_NUM = 160;
std::atomic<unsigned> s_codec_dma_frames{CODEC_DMA_DESC_NUM * CODEC_DMA_FRAME_NUM};
std::atomic<esp_err_t> s_i2s_error{ESP_OK};

std::atomic<bool> s_initialized{false};
std::atomic<int> s_state{AUDIO_PLAYBACK_IDLE};
std::atomic<int> s_volume{30};
std::atomic<int> s_usb_volume{20};
std::atomic<bool> s_force_speaker{false}, s_active_usb{false}, s_usb_loss_pause{false};
std::atomic<bool> s_ringtone_requested{false}, s_ringtone_playback{false};
std::atomic<uint32_t> s_active_rate{DEFAULT_OUTPUT_RATE};
std::atomic<uint64_t> s_played_time_us{0};
std::mutex s_backend_mutex;
std::atomic_bool s_bt_firmware_busy{false};
std::mutex s_pa_mutex;
std::atomic<bool> s_call_audio{false};
std::atomic<bool> s_speaker_restore_pending{false};
std::mutex s_pcm_mutex; // Format/conversion/write and route changes share this barrier.
uint8_t *s_pcm_workspace=nullptr; // One PSRAM chunk, owned under s_pcm_mutex.
uint8_t s_usb_channels = 2, s_usb_bits = 16;
uint8_t s_source_pcm_bits=16, s_usb_preferred_bits=16; // Protected by s_pcm_mutex.
uint32_t s_source_rate=0, s_usb_preferred_rate=0;
bool s_usb_streaming = false; // Protected by s_pcm_mutex.
std::atomic<uint32_t> s_usb_retry_ms{0};
std::mutex s_usb_lifecycle_mutex;
std::mutex s_sync_mutex;
std::mutex s_settings_mutex;
std::mutex s_version_mutex;
char s_bt_version[64]{};
bool s_settings_loaded = false;
std::atomic<int> s_output_mode{AUDIO_OUTPUT_SPEAKER};
std::atomic<bool> s_stop{false};
std::atomic<bool> s_pause{false};
std::atomic<bool> s_bt_running{false};
std::atomic<bool> s_bt_ready{false};
std::atomic<uint32_t> s_output_rate{DEFAULT_OUTPUT_RATE};
// The mode switch has already received SET MODE 1. The shared modem rail
// stays powered, so bring up local I2S without issuing MODE a second time.
std::atomic<bool> s_local_return_pending{false};
bool s_local_slave = false;
bool s_transmit_slave = false;
bool s_slave_high_rate = false;
bool s_native_96 = false;
bool s_local_sample_supported = false;
uint32_t s_tx_clock_revision = 0;
bool s_clock_uncertain = false;
bool s_pending_unmute = false;
unsigned s_rejected_rates = 0;
bool adapt_playback_locked(uint32_t source);
bool restore_local_clock();
std::atomic<uint64_t> s_played_frames{0};
std::atomic<uint32_t> s_file_pos{0};
std::atomic<uint32_t> s_file_size{0};
std::atomic<uint32_t> s_duration_ms{0};
std::atomic<uint32_t> s_duration_generation{0};
QueueHandle_t s_duration_queue = nullptr;
esp_asp_handle_t s_network_player = nullptr; // Protected by s_lock.
std::atomic<bool> s_network_active{false};
std::atomic<bool> s_network_write_enabled{false};
uint32_t s_hls_format = 0;
wifi_ps_type_t s_network_previous_ps = WIFI_PS_NONE;
bool s_network_restore_ps = false; // Protected by s_lock.
std::atomic<uint32_t> s_network_last_pcm_ms{0};
std::atomic<uint32_t> s_network_pcm_rate{DEFAULT_OUTPUT_RATE};
uint32_t s_network_gap_log_ms = 0; // Owned by the network audio task.
unsigned s_network_gap_count = 0;

struct NetworkReadStats {
    std::atomic<uint32_t> bytes{0}, max_wait_us{0}, buffer_before{0};
    void reset() { bytes=0; max_wait_us=0; buffer_before=0; }
    void record(uint32_t count, uint32_t wait_us, uint32_t buffered) {
        bytes.fetch_add(count);
        buffer_before.store(buffered);
        uint32_t maximum=max_wait_us.load();
        while (maximum<wait_us && !max_wait_us.compare_exchange_weak(maximum,wait_us)) {}
    }
};
NetworkReadStats s_http_read_stats, s_input_read_stats;
struct NetworkHttpFetchStats {
    NetworkReadStats read;
    std::atomic<uint32_t> calls{0}, errors{0}, active{0}, last_done_ms{0};
    void reset() { read.reset(); calls=0; errors=0; active=0; last_done_ms=0; }
} s_http_fetch_stats;
using NetworkSourceRead = decltype(esp_gmf_io_t{}.acquire_read);
// All HTTP pool clones use the same SDK source callback. Constructors can run
// on the HLS task while a different HTTP instance is reading, so use an atomic.
std::atomic<NetworkSourceRead> s_http_source_read{nullptr};
std::atomic<esp_gmf_io_handle_t> s_network_live_http{nullptr};
std::atomic<bool> s_network_live_preview{false};
bool s_network_live_primed = false; // Only the ASP consumer task uses this flag.
using NetworkReadFilter = decltype(esp_gmf_io_cfg_t{}.buffer_cfg.read_filter);
NetworkReadFilter s_input_read_filter = nullptr; // Set before run; cleared after task join.

i2s_chan_handle_t s_tx = nullptr;
i2s_chan_handle_t s_rx = nullptr;
TaskHandle_t s_worker = nullptr;
SemaphoreHandle_t s_lock = nullptr;
SemaphoreHandle_t s_exited = nullptr;
SemaphoreHandle_t s_bt_done = nullptr;
bool s_uart_installed = false;
std::atomic<bluetooth_audio_mode_t> s_bt_mode{BLUETOOTH_AUDIO_LOCAL};
std::atomic<bool> s_bt_connected{false};
std::atomic<bool> s_bt_switching{false};
// MODE=2 can be acknowledged well before the headphones reconnect.
std::atomic<bool> s_tx_pending{false};
std::atomic<bool> s_speaker_retry{false};
esp_err_t return_playback_to_speaker();
std::atomic<bool> s_call_audio_requested{false};
std::atomic<bluetooth_audio_mode_t> s_bt_alert_restore{BLUETOOTH_AUDIO_LOCAL};
std::mutex s_bt_devices_mutex;
std::array<bluetooth_audio_device_t, 32> s_bt_devices{};
size_t s_bt_device_count = 0;
std::atomic<uint32_t> s_bt_scan_revision{0};
std::atomic<uint32_t> s_bt_link_revision{0};
char s_bt_name[64]{};
char s_bt_pending_name[64]{};
char s_bt_peer_name[64]{};
char s_bt_line[160]{};
size_t s_bt_line_size = 0;
bool s_bt_line_overflow = false;
bool s_decoders_registered = false;

void ensure_sync()
{
    std::lock_guard<std::mutex> guard(s_sync_mutex);
    if (s_lock == nullptr) s_lock = xSemaphoreCreateMutex();
    if (s_exited == nullptr) s_exited = xSemaphoreCreateBinary();
    if (s_bt_done == nullptr) s_bt_done = xSemaphoreCreateBinary();
}

// ---------------------------------------------------------------- PCA9535 --

// Latch the requested level, then turn the pin into an output.  Writing the
// latch first avoids a glitch while the pin is still high-Z.
bool pca_output_bit(uint8_t output_reg, uint8_t config_reg, uint8_t mask, bool high)
{
    const bool latched = high ? m5::In_I2C.bitOn(pins::io_address, output_reg, mask, 100000)
                              : m5::In_I2C.bitOff(pins::io_address, output_reg, mask, 100000);
    if (!latched) {
        ESP_LOGE(TAG, "PCA9535 output write failed reg=0x%02x", output_reg);
        return false;
    }
    if (!m5::In_I2C.bitOff(pins::io_address, config_reg, mask, 100000)) {
        ESP_LOGE(TAG, "PCA9535 config write failed reg=0x%02x", config_reg);
        return false;
    }
    return true;
}

// The caller holds s_pa_mutex. Silence the amplifier before moving the switch.
bool restore_speaker_locked()
{
    const bool muted = pca_output_bit(PCA_PORT0_OUTPUT, PCA_PORT0_CONFIG, PCA_PA_MASK, false);
    const bool restored = muted &&
        pca_output_bit(PCA_PORT0_OUTPUT, PCA_PORT0_CONFIG, PCA_CALL_ROUTE_MASK, false);
    s_speaker_restore_pending.store(!restored);
    return restored;
}

bool pa_set(bool on)
{
    std::lock_guard<std::mutex> route(s_pa_mutex);
    if (s_call_audio.load() || s_speaker_restore_pending.load() ||
        (on && s_ringtone_playback.load() && !s_ringtone_requested.load())) return false;
    const auto mode = s_bt_mode.load();
    on = mode == BLUETOOTH_AUDIO_RECEIVE || (on && mode == BLUETOOTH_AUDIO_LOCAL);
    const bool ok = on ? m5::In_I2C.bitOn(pins::io_address, PCA_PORT0_OUTPUT,
                                          PCA_PA_MASK, 100000)
                       : m5::In_I2C.bitOff(pins::io_address, PCA_PORT0_OUTPUT,
                                           PCA_PA_MASK, 100000);
    if (ok) {
        ESP_LOGI(TAG, "PA_EN %s (PCA P0.4)", on ? "on" : "off");
    } else {
        ESP_LOGW(TAG, "PA_EN write failed (on=%d)", on);
    }
    return ok;
}

bool force_speaker_output()
{
    return s_force_speaker.load() || s_ringtone_playback.load();
}

// USB Host is optional: charger/PC VBUS and unavailable devices must never
// prevent the speaker path from starting. Called under s_lock (or at init).
esp_err_t ensure_usb_host()
{
    std::lock_guard<std::mutex> lifecycle(s_usb_lifecycle_mutex);
    if (force_speaker_output() || s_output_mode.load()==AUDIO_OUTPUT_SPEAKER)
        return ESP_ERR_NOT_SUPPORTED;
    s_usb_retry_ms.store(uint32_t(esp_timer_get_time()/1000));
    const esp_err_t result=usb_audio_output_init();
    static esp_err_t previous=ESP_OK;
    if (result!=ESP_OK && result!=previous)
        ESP_LOGW(TAG,"Type-C audio Host unavailable: %s (check external VBUS / charger)",esp_err_to_name(result));
    previous=result;
    return result;
}

void finish_usb_host()
{
    std::lock_guard<std::mutex> lifecycle(s_usb_lifecycle_mutex);
    usb_audio_output_deinit();
    s_usb_retry_ms=0;
}

// Caller owns s_pcm_mutex. This serializes a complete PCM block with routing:
// converters cannot render with one rate and submit to another sink.
esp_err_t select_sink_locked(bool manual_speaker_fallback = false)
{
    const bool want_usb = !manual_speaker_fallback && !force_speaker_output() &&
        s_output_mode.load() != AUDIO_OUTPUT_SPEAKER &&
        (s_bt_mode.load() != BLUETOOTH_AUDIO_TRANSMIT || s_output_mode.load() == AUDIO_OUTPUT_USB) &&
        usb_audio_output_is_connected();
    if (want_usb) {
        const uint8_t preferred=s31_usb_pcm::valid_bits(s_source_pcm_bits) ? s_source_pcm_bits : 16;
        // Select the route now, open the endpoint only once the decoder
        // supplies a format. Avoid starting every track with a 48 kHz stream.
        if (!s_source_rate) {
            if (!s_active_usb.load()) pa_set(false);
            s_active_usb.store(true);
            return ESP_OK;
        }
        if (s_active_usb.load() && s_usb_streaming && s_usb_preferred_bits==preferred &&
            s_usb_preferred_rate==s_source_rate) return ESP_OK;
        uint32_t rate = 0;
        uint8_t channels = 0, bits = 0;
        // Prefer stereo, then exact rate, then the source bit depth on ties.
        for (uint8_t c : {uint8_t(2), uint8_t(1)}) {
            for (uint8_t b : {preferred, uint8_t(32), uint8_t(24), uint8_t(16)}) {
                uint32_t candidate=0;
                if (!usb_audio_output_select_rate(s_source_rate,0,c,b,&candidate) || !candidate) continue;
                const auto distance=[](uint32_t r) {
                    return r>s_source_rate ? r-s_source_rate : s_source_rate-r;
                };
                if (!rate || distance(candidate)<distance(rate)) {
                    rate=candidate; channels=c; bits=b;
                    if (rate==s_source_rate) break;
                }
            }
            if (rate) break;
        }
        if (!rate) return ESP_ERR_NOT_SUPPORTED;
        // Apply attenuation before the first non-silent packet.
        usb_audio_output_set_volume(uint8_t(s_usb_volume.load()));
        s_usb_streaming=false;
        const esp_err_t ret = usb_audio_output_start(rate,channels,bits);
        if (ret != ESP_OK) return ret;
        pa_set(false);
        s_usb_channels=channels; s_usb_bits=bits; s_usb_preferred_bits=preferred;
        s_usb_preferred_rate=s_source_rate;
        s_active_rate.store(rate);
        s_usb_streaming=true;
        s_active_usb.store(true);
        ESP_LOGI(TAG,"output USB: %u Hz %u ch %u bit (source=%u Hz)",unsigned(rate),channels,bits,unsigned(s_source_rate));
        return ESP_OK;
    }
    if (s_output_mode.load()==AUDIO_OUTPUT_USB && !force_speaker_output() &&
        !manual_speaker_fallback) return ESP_ERR_NOT_FOUND;
    if (!s_bt_ready.load() || s_bt_mode.load() == BLUETOOTH_AUDIO_RECEIVE ||
        s_bt_mode.load() == BLUETOOTH_KEYBOARD_MIC ||
        (s_bt_mode.load() == BLUETOOTH_AUDIO_TRANSMIT && !s_bt_connected.load())) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!s_tx) {
        const auto error = s_i2s_error.load();
        return error == ESP_OK ? ESP_ERR_INVALID_STATE : error;
    }
    if (s_bt_mode.load() == BLUETOOTH_AUDIO_LOCAL && !s_local_slave) return ESP_ERR_INVALID_STATE;
    // Keep USB live until the replacement sink is usable.
    if (s_usb_streaming) usb_audio_output_stop();
    s_usb_streaming=false;
    s_active_usb.store(false);
    s_active_rate.store(s_output_rate.load());
    // The first decoded buffer supplies the rate. Leave the PA muted until
    // that buffer has selected and verified the local clock.
    s_pending_unmute = s_local_slave;
    if (!s_pending_unmute) pa_set(false);
    return ESP_OK;
}

bool pcm_held()
{
    return s_pause.load() || s_bt_switching.load() ||
        (s_tx_pending.load() && (!s_active_usb.load() || s_bt_connected.load())) ||
        (!s_active_usb.load() && s_bt_mode.load()==BLUETOOTH_AUDIO_TRANSMIT &&
         !s_bt_connected.load());
}

bool wait_pcm_unpaused()
{
    while (pcm_held() && !s_stop.load()) vTaskDelay(pdMS_TO_TICKS(10));
    return !s_stop.load();
}

// A switch can start between the worker's pause check and acquiring PCM.
// Recheck under the lock so the already decoded block survives a failed handoff.
bool lock_file_pcm(std::unique_lock<std::mutex>& pcm)
{
    while (wait_pcm_unpaused()) {
        pcm.lock();
        if (!pcm_held()) return !s_stop.load();
        pcm.unlock();
    }
    return false;
}

// -------------------------------------------------------------- converters --

struct Converters {
    esp_ae_bit_cvt_handle_t bit = nullptr;
    esp_ae_ch_cvt_handle_t channel = nullptr;
    esp_ae_rate_cvt_handle_t rate = nullptr;
    uint32_t src_rate = 0;
    uint32_t dst_rate = 0;
    uint8_t channels = 0;
    uint8_t bits = 0;
    uint8_t dst_bits = 16;
    bool configured = false;
    bool high_rate_speaker = false;
    bool narrow_last = false;
    int64_t last_write_us = 0;
    int64_t last_gap_log_us = 0;
    uint8_t *stage1 = nullptr;
    uint8_t *stage2 = nullptr;
    uint8_t *stage3 = nullptr;
    size_t cap1 = 0;
    size_t cap2 = 0;
    size_t cap3 = 0;

    void close()
    {
        if (bit) esp_ae_bit_cvt_close(bit);
        if (channel) esp_ae_ch_cvt_close(channel);
        if (rate) esp_ae_rate_cvt_close(rate);
        bit = nullptr;
        channel = nullptr;
        rate = nullptr;
        free(stage1);
        free(stage2);
        free(stage3);
        stage1 = stage2 = stage3 = nullptr;
        cap1 = cap2 = cap3 = 0;
        src_rate = dst_rate = 0;
        channels = 0;
        bits = 0;
        dst_bits = 16;
        configured = false;
        last_write_us = last_gap_log_us = 0;
    }

    static bool ensure(uint8_t **buffer, size_t *capacity, size_t need)
    {
        if (*capacity >= need) return true;
        uint8_t *next = static_cast<uint8_t *>(realloc(*buffer, need));
        if (next == nullptr) return false;
        *buffer = next;
        *capacity = need;
        return true;
    }

    bool configure(uint32_t source_rate, uint8_t source_channels, uint8_t source_bits,
                   uint32_t target_rate, uint8_t target_bits=16, bool speaker=false)
    {
        const bool high_rate = speaker && target_bits == 16 &&
            ((source_rate == 96000 && target_rate == 48000) ||
             (source_rate == 88200 && target_rate == 44100));
        if (configured && high_rate == high_rate_speaker && source_rate == src_rate && target_rate == dst_rate &&
            source_channels == channels && source_bits == bits && target_bits == dst_bits) {
            return true;
        }
        close();
        src_rate = source_rate;
        dst_rate = target_rate;
        channels = source_channels;
        bits = source_bits;
        dst_bits = target_bits;
        high_rate_speaker = high_rate;
        narrow_last = high_rate && (source_bits == 24 || source_bits == 32);
        const uint8_t work_bits = narrow_last ? source_bits : target_bits;

        if (!s31_usb_pcm::valid_bits(target_bits)) return false;
        if (source_bits != target_bits) {
            esp_ae_bit_cvt_cfg_t cfg = {
                .sample_rate = narrow_last ? target_rate : source_rate,
                .channel = narrow_last ? uint8_t(2) : source_channels,
                .src_bits = source_bits,
                .dest_bits = target_bits,
            };
            if (esp_ae_bit_cvt_open(&cfg, &bit) != ESP_AE_ERR_OK) {
                ESP_LOGE(TAG, "bit converter open failed (%u bit)", source_bits);
                return false;
            }
        }
        if (source_channels != 2) {
            esp_ae_ch_cvt_cfg_t cfg = {
                .sample_rate = source_rate,
                .bits_per_sample = work_bits,
                .src_ch = source_channels,
                .dest_ch = 2,
                .weight = nullptr,
                .weight_len = 0,
            };
            if (esp_ae_ch_cvt_open(&cfg, &channel) != ESP_AE_ERR_OK) {
                ESP_LOGE(TAG, "channel converter open failed (%u ch)", source_channels);
                return false;
            }
        }
        if (source_rate != target_rate) {
            esp_ae_rate_cvt_cfg_t cfg = {
                .src_rate = source_rate,
                .dest_rate = target_rate,
                .channel = 2,
                .bits_per_sample = work_bits,
                .complexity = uint8_t(high_rate ? 3 : 2),
                .perf_type = high_rate ? ESP_AE_RATE_CVT_PERF_TYPE_SPEED : ESP_AE_RATE_CVT_PERF_TYPE_MEMORY,
            };
            auto err = esp_ae_rate_cvt_open(&cfg, &rate);
            if (high_rate && err == ESP_AE_ERR_MEM_LACK) {
                cfg.perf_type = ESP_AE_RATE_CVT_PERF_TYPE_MEMORY;
                err = esp_ae_rate_cvt_open(&cfg, &rate);
            }
            if (err != ESP_AE_ERR_OK && high_rate) {
                // Keep playback available on a constrained heap or an unsupported format.
                ESP_LOGW(TAG, "High-rate converter unavailable (%d), retrying standard path", int(err));
                if (!configure(source_rate, source_channels, source_bits, target_rate, target_bits)) return false;
                high_rate_speaker = true; // Cache the fallback for this stream.
                return true;
            }
            if (err != ESP_AE_ERR_OK) {
                ESP_LOGE(TAG, "rate converter open failed %u -> %u",
                         source_rate, target_rate);
                return false;
            }
            if (high_rate) ESP_LOGI(TAG, "Speaker resampler: %u bit, quality=3, mode=%s",
                                    unsigned(work_bits), cfg.perf_type == ESP_AE_RATE_CVT_PERF_TYPE_SPEED ? "speed" : "memory");
        }
        configured = true;
        ESP_LOGI(TAG, "PCM %u Hz %u ch %u bit -> %u Hz 2 ch %u bit",
                 source_rate, source_channels, source_bits, target_rate, target_bits);
        return true;
    }

    // Converts interleaved PCM to dst_bits stereo at dst_rate.
    bool process(const uint8_t *input, size_t length, const uint8_t **output,
                 uint32_t *frames)
    {
        if (channels == 0 || bits < 8) return false;
        const size_t bytes_per_frame = (size_t)channels * (bits / 8);
        if (bytes_per_frame == 0) return false;
        uint32_t count = (uint32_t)(length / bytes_per_frame);
        if (count == 0) return false;

        const uint8_t *data = input;
        const size_t sample_bytes = (narrow_last ? bits : dst_bits) / 8;
        if (bit && !narrow_last) {
            if (!ensure(&stage1, &cap1, (size_t)count * channels * sample_bytes)) return false;
            if (esp_ae_bit_cvt_process(bit, count, (esp_ae_sample_t)data, stage1) !=
                ESP_AE_ERR_OK) {
                return false;
            }
            data = stage1;
        }
        if (channel != nullptr) {
            if (!ensure(&stage2, &cap2, (size_t)count * 2 * sample_bytes)) return false;
            if (esp_ae_ch_cvt_process(channel, count, (esp_ae_sample_t)data, stage2) !=
                ESP_AE_ERR_OK) {
                return false;
            }
            data = stage2;
        }
        if (rate != nullptr) {
            uint32_t max_out = 0;
            if (esp_ae_rate_cvt_get_max_out_sample_num(rate, count, &max_out) !=
                    ESP_AE_ERR_OK ||
                max_out == 0) {
                return false;
            }
            if (!ensure(&stage3, &cap3, (size_t)max_out * 2 * sample_bytes)) return false;
            uint32_t out_count = max_out;
            if (esp_ae_rate_cvt_process(rate, (esp_ae_sample_t)data, count,
                                        stage3, &out_count) != ESP_AE_ERR_OK) {
                return false;
            }
            data = stage3;
            count = out_count;
        }
        if (narrow_last && count) {
            // Only quantize after filtering. The output is now stereo at dst_rate.
            if (!ensure(&stage1, &cap1, size_t(count) * 2 * (dst_bits / 8)) ||
                esp_ae_bit_cvt_process(bit, count, (esp_ae_sample_t)data, stage1) != ESP_AE_ERR_OK)
                return false;
            data = stage1;
        }
        *output = data;
        *frames = count;
        return true;
    }
};

// ------------------------------------------------------------------- sink ---

int volume_factor()
{
    const int volume = s_volume.load();
    return volume * volume * 65536 / 10000;
}

bool i2s_write_all(const void *data, size_t bytes)
{
    // The backend may have failed to set up I2S; playback then reports
    // failure instead of dereferencing a null channel.
    if (s_tx == nullptr) return false;
    const uint8_t *cursor = static_cast<const uint8_t *>(data);
    int64_t wait_start = 0;
    unsigned timeouts = 0;
    while (bytes > 0) {
        if (s_stop.load()) return false;
        size_t written = 0;
        // I2S takes milliseconds, unlike the UART/FreeRTOS APIs below.
        const esp_err_t err = i2s_channel_write(s_tx, cursor, bytes, &written,
                                                100);
        // A timed-out call can still have copied part of the PCM into DMA.
        // Retrying that prefix would duplicate samples and prevent progress.
        cursor += written;
        bytes -= written;
        if (err == ESP_OK) {
            if (written == 0) return false;
            if (wait_start != 0) {
                ESP_LOGW(TAG, "I2S clock acquired after %lld ms (%u timeouts)",
                         (long long)((esp_timer_get_time() - wait_start) / 1000),
                         timeouts);
                wait_start = 0;
                timeouts = 0;
            }
        } else if (err != ESP_ERR_TIMEOUT) {
            ESP_LOGE(TAG, "I2S write failed: %s", esp_err_to_name(err));
            return false;
        } else {
            // Lack of DMA progress can indicate missing clocks, but a timeout
            // alone does not prove that BCLK/WS have stopped.
            if (wait_start == 0) wait_start = esp_timer_get_time();
            ++timeouts;
            if (timeouts == 1 || timeouts % 10 == 0) {
                ESP_LOGW(TAG, "I2S write timeout %u: copied=%u remaining=%u",
                         timeouts, (unsigned)written, (unsigned)bytes);
            }
        }
    }
    return true;
}

// Expand signed 16-bit stereo to the BH1098G layout: left-justified 16-bit
// samples in 32-bit slots, duplicated to both channels, with a square-law
// software volume (100 == full scale).
bool write_pcm(const uint8_t *data, uint32_t frames, uint8_t pcm_bits=16)
{
    // Both callers hold s_pcm_mutex through conversion and the complete write.
    // Do not put USB + speaker chunks on the GMF task's 8 KiB stack: debug
    // builds reserve both branch arrays, requiring 8224 bytes in this function.
    if (!s_pcm_workspace) {
        s_pcm_workspace=static_cast<uint8_t *>(heap_caps_malloc(
            PCM_WORKSPACE_BYTES,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
        if (!s_pcm_workspace) {
            ESP_LOGE(TAG,"PCM workspace allocation failed: %u PSRAM bytes",unsigned(PCM_WORKSPACE_BYTES));
            return false;
        }
        ESP_LOGI(TAG,"PCM workspace ready: %u PSRAM bytes; task stack minimum free=%u bytes",
                 unsigned(PCM_WORKSPACE_BYTES),unsigned(uxTaskGetStackHighWaterMark(nullptr)));
    }
    if (s_active_usb.load()) {
        uint8_t *packed=s_pcm_workspace;
        const uint8_t *samples=data;
        const int v=s_usb_volume.load();
        const int gain=usb_audio_output_uses_software_volume()
            ? int(int64_t(v)*65536*USB_VOLUME_CEILING/10000) : 65536;
        while (frames && !s_stop.load()) {
            if (!usb_audio_output_is_connected()) {
                s_usb_streaming=false;
                s_usb_loss_pause.store(true);
                s_pause.store(true);
                s_state.store(AUDIO_PLAYBACK_PAUSED);
                return true;
            }
            const uint32_t n=frames<WRITE_CHUNK_FRAMES ? frames : WRITE_CHUNK_FRAMES;
            const size_t bytes=s31_usb_pcm::pack(packed,samples,n,pcm_bits,s_usb_channels,s_usb_bits,gain);
            const esp_err_t ret=usb_audio_output_write(packed,bytes,100);
            if (ret!=ESP_OK) {
                if (ret==ESP_ERR_INVALID_STATE || ret==ESP_ERR_NOT_FOUND || !usb_audio_output_is_connected()) {
                    s_usb_streaming=false; s_usb_loss_pause.store(true);
                    s_pause.store(true); s_state.store(AUDIO_PLAYBACK_PAUSED);
                    return true;
                }
                ESP_LOGW(TAG,"USB PCM write failed: %s",esp_err_to_name(ret));
                return false;
            }
            s_played_frames.fetch_add(n);
            s_played_time_us.fetch_add(uint64_t(n)*1000000/s_active_rate.load());
            samples+=n*2*(pcm_bits/8); frames-=n;
        }
        return true;
    }
    if (pcm_bits!=16) return false; // Speaker converters always produce 16-bit stereo.
    auto *expanded=reinterpret_cast<int32_t *>(s_pcm_workspace);
    const auto *samples = reinterpret_cast<const int16_t *>(data);
    const int factor = volume_factor();

    while (frames > 0 && !s_stop.load()) {
        const uint32_t chunk = frames < WRITE_CHUNK_FRAMES ? frames : WRITE_CHUNK_FRAMES;
        for (uint32_t i = 0; i < chunk; ++i) {
            int32_t value = 0;
            if (factor != 0) {
                const int64_t scaled = (int64_t)samples[i * 2] * factor;
                value = scaled > INT32_MAX ? INT32_MAX
                        : scaled < INT32_MIN ? INT32_MIN
                                             : (int32_t)scaled;
            }
            expanded[i * 2] = value;
            expanded[i * 2 + 1] = value;
        }
        if (!i2s_write_all(expanded, (size_t)chunk * 2 * sizeof(int32_t))) return false;
        samples += chunk * 2;
        frames -= chunk;
        s_played_frames.fetch_add(chunk);
        s_played_time_us.fetch_add(uint64_t(chunk)*1000000/s_active_rate.load());
    }
    return true;
}

void destroy_i2s();

esp_err_t create_i2s(unsigned descriptors, unsigned frames, bool use_apll, bool extended_clock = false)
{
    i2s_chan_config_t channel_config = {
        .id = I2S_NUM_0,
        .role = I2S_ROLE_SLAVE,
        .dma_desc_num = descriptors,
        .dma_frame_num = frames,
        .auto_clear_after_cb = true,
        .auto_clear_before_cb = false,
        .allow_pd = false,
        .intr_priority = 0,
        .tx_destination = I2S_DESTINATION_DMA,
        .rx_destination = I2S_DESTINATION_DMA,
    };
    esp_err_t err = i2s_new_channel(&channel_config, &s_tx, &s_rx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2S channel creation failed: %s", esp_err_to_name(err));
        return err;
    }

    // BH1098G supplies BCLK/WS; 32-bit stereo slots carry left-justified PCM.
    i2s_std_config_t std_config = {};
    std_config.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(DEFAULT_OUTPUT_RATE);
    if (use_apll) {
        // Extended timing uses 96k x 64 x 8 = 49.152 MHz (APLL 98.304 MHz).
        // The normal divider of 12 would exceed the S31 APLL limit.
        std_config.clk_cfg.sample_rate_hz = extended_clock ? 96000 : MAX_SLAVE_RATE;
        std_config.clk_cfg.clk_src = I2S_CLK_SRC_APLL;
        std_config.clk_cfg.bclk_div = extended_clock ? 8 : 12;
    }
    std_config.slot_cfg.data_bit_width = I2S_DATA_BIT_WIDTH_32BIT;
    std_config.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO;
    std_config.slot_cfg.slot_mode = I2S_SLOT_MODE_STEREO;
    std_config.slot_cfg.slot_mask = I2S_STD_SLOT_BOTH;
    std_config.slot_cfg.ws_width = I2S_DATA_BIT_WIDTH_32BIT;
    std_config.slot_cfg.ws_pol = false;
    std_config.slot_cfg.bit_shift = true;
#if SOC_I2S_HW_VERSION_2
    std_config.slot_cfg.left_align = true;
    std_config.slot_cfg.big_endian = false;
    std_config.slot_cfg.bit_order_lsb = false;
#endif
    std_config.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    std_config.gpio_cfg.bclk = (gpio_num_t)pins::i2s_bclk;
    std_config.gpio_cfg.ws = (gpio_num_t)pins::i2s_ws;
    std_config.gpio_cfg.dout = (gpio_num_t)pins::i2s_dout;
    std_config.gpio_cfg.din = (gpio_num_t)pins::i2s_din;

    err = i2s_channel_init_std_mode(s_tx, &std_config);
    if (err == ESP_OK) err = i2s_channel_init_std_mode(s_rx, &std_config);
    if (err == ESP_OK) err = i2s_channel_enable(s_tx);
    const bool tx_enabled = err == ESP_OK;
    if (tx_enabled) err = i2s_channel_enable(s_rx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2S init failed: %s (DMA %u x %u)", esp_err_to_name(err), descriptors, frames);
        if (tx_enabled) i2s_channel_disable(s_tx);
        i2s_del_channel(s_rx);
        i2s_del_channel(s_tx);
        s_rx = s_tx = nullptr;
        return err;
    }
    s_slave_high_rate = use_apll;
    i2s_chan_info_t info = {};
    if (i2s_channel_get_info(s_tx, &info) == ESP_OK) {
        ESP_LOGI(TAG, "I2S slave timing: %s MCLK=%u Hz, configured max BCLK=%u Hz",
                 s_slave_high_rate ? "APLL" : "XTAL", unsigned(info.mclk_hz), unsigned(info.bclk_hz));
    }
    s_codec_dma_frames.store(descriptors * frames);
    ESP_LOGI(TAG, "I2S slave ready bclk=%d ws=%d dout=%d din=%d DMA=%u x %u",
             pins::i2s_bclk, pins::i2s_ws, pins::i2s_dout, pins::i2s_din, descriptors, frames);
    return ESP_OK;
}

void destroy_i2s()
{
    if (s_tx) {
        i2s_channel_disable(s_tx);
        i2s_del_channel(s_tx);
        s_tx = nullptr;
    }
    if (s_rx) {
        i2s_channel_disable(s_rx);
        i2s_del_channel(s_rx);
        s_rx = nullptr;
    }
}

bool start_uart()
{
    uart_config_t config = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .rx_flow_ctrl_thresh = 0,
        .rx_glitch_filt_thresh = 0,
        .source_clk = UART_SCLK_DEFAULT,
        .flags = {},
    };
    esp_err_t err = uart_driver_install(UART_NUM_1, 1024, 0, 0, nullptr, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "BT UART install failed: %s", esp_err_to_name(err));
        return false;
    }
    err = uart_param_config(UART_NUM_1, &config);
    if (err == ESP_OK) {
        err = uart_set_pin(UART_NUM_1, (int)pins::bt_tx, (int)pins::bt_rx,
                           UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "BT UART config failed: %s", esp_err_to_name(err));
        uart_driver_delete(UART_NUM_1);
        return false;
    }
    s_uart_installed = true;
    ESP_LOGI(TAG, "BT UART ready TX=%d RX=%d 115200", pins::bt_tx, pins::bt_rx);
    return true;
}

bool uart_send(const char *command)
{
    if (!s_uart_installed) return false;
    ESP_LOGI(TAG, "BT TX: %s", strncmp(command,"AT+SLBN=",8)==0 ? "AT+SLBN=<name>" : command);
    const size_t size = strlen(command);
    const int written = uart_write_bytes(UART_NUM_1, command, size);
    const auto drained = written == int(size) ? uart_wait_tx_done(UART_NUM_1, pdMS_TO_TICKS(100)) : ESP_FAIL;
    if (drained != ESP_OK) {
        ESP_LOGW(TAG, "BT TX incomplete: written=%d expected=%u drain=%s",
                 written, unsigned(size), esp_err_to_name(drained));
    }
    return drained == ESP_OK;
}

bool uart_log_reply(uint32_t timeout_ms)
{
    if (!s_uart_installed) return false;
    uint8_t reply[128];
    const int size = uart_read_bytes(UART_NUM_1, reply, sizeof(reply) - 1,
                                     pdMS_TO_TICKS(timeout_ms));
    if (size <= 0) {
        ESP_LOGW(TAG, "BT RX: no reply within %u ms", (unsigned)timeout_ms);
        return false;
    }
    for (int i = 0; i < size; ++i) {
        if (reply[i] < 0x20 || reply[i] >= 0x7f) reply[i] = ' ';
    }
    reply[size] = 0;
    ESP_LOGI(TAG, "BT RX (%d): %s", size, (const char *)reply);
    return true;
}

uint32_t snap_rate(uint32_t measured)
{
    static constexpr uint32_t candidates[] = {
        8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000, 88200, 96000,
    };
    uint32_t best = 0;
    uint32_t best_delta = UINT32_MAX;
    for (uint32_t candidate : candidates) {
        const uint32_t delta = measured > candidate ? measured - candidate
                                                    : candidate - measured;
        if (delta < best_delta) {
            best_delta = delta;
            best = candidate;
        }
    }
    // 5% covers a cheap master oscillator while rejecting the bogus rates a
    // short or gated measurement produces (10-14 kHz for a 16 kHz clock).
    if (best == 0 || best_delta > best / 20) return 0;
    return best;
}

// Count I2S RX bytes over a short window to discover the BH1098G's actual
// master clock.  The data itself is irrelevant (the pin may even float when
// there is no microphone); only BCLK/WS matter.
uint32_t measure_master_rate(uint32_t *raw_hz = nullptr, bool switching = false)
{
    if (s_rx == nullptr) return 0;
    // Do not start the clock before the first read: i2s_channel_read returns
    // only once a whole DMA chunk has arrived, and the BH1098G needs a few
    // milliseconds to spin up after AT+MODE=1.  Timing from the call would
    // count that warm-up as missing data and report a rate ~10% too low.
    // Chunk N carries exactly the data that arrived since chunk N-1 was
    // completed, so measure between completions and skip the first chunk.
    uint8_t sample[1024];
    if (raw_hz) {
        // A diagnostic rate switch leaves old DMA blocks queued. Discard them
        // before timing fresh completions, including a partially consumed block.
        *raw_hz = 0;
        const unsigned drain_reads = s_codec_dma_frames.load() * 8 / sizeof(sample) + 2;
        for (unsigned i = 0; i < drain_reads; ++i) {
            size_t stale = 0;
            i2s_channel_read(s_rx, sample, sizeof(sample), &stale, 0);
            if (stale < sizeof(sample)) break;
        }
    }
    uint64_t bytes = 0;
    int64_t first = 0;
    int64_t last = 0;
    unsigned chunks = 0;
    unsigned timeouts = 0;
    const int64_t deadline = esp_timer_get_time() + (switching ? 320000 : 800000);
    // Finish an in-flight switch even on stop: the next track must know the actual clock.
    while (esp_timer_get_time() < deadline && (switching || !s_stop.load())) {
        size_t received = 0;
        const esp_err_t err = i2s_channel_read(s_rx, sample, sizeof(sample), &received,
                                               50);
        if (err != ESP_OK && err != ESP_ERR_TIMEOUT) {
            ESP_LOGW(TAG, "I2S RX probe stopped: %s", esp_err_to_name(err));
            break;
        }
        if (err == ESP_ERR_TIMEOUT) ++timeouts;
        // Count partial reads too: ESP_ERR_TIMEOUT does not discard bytes
        // already copied by the driver.
        if (received > 0) {
            ++chunks;
            const int64_t now = esp_timer_get_time();
            if (first == 0) {
                first = now;
                continue;
            }
            bytes += received;
            last = now;
        }
    }
    const int64_t window = last > first ? last - first : 0;
    if (window < 200000 || bytes < 2048) {
        ESP_LOGW(TAG, "I2S rate probe: chunks=%u timeouts=%u bytes=%llu window=%lld ms",
                 chunks, timeouts, (unsigned long long)bytes,
                 (long long)(window / 1000));
        return 0;
    }
    const uint32_t rate = (uint32_t)((bytes / 8) * 1000000ull / (uint64_t)window);
    if (raw_hz) *raw_hz = rate;
    const uint32_t snapped = snap_rate(rate);
    ESP_LOGI(TAG, "BH1098G master rate measured=%u Hz snapped=%u Hz "
             "(chunks=%u timeouts=%u window=%lld ms)",
             rate, snapped, chunks, timeouts, (long long)(window / 1000));
    return snapped;
}

bool bt_version_at_least(std::string_view version, unsigned major, unsigned minor)
{
    if (!version.starts_with("V")) return false;
    version.remove_prefix(1);
    unsigned parts[2]{};
    for (int i=0;i<2;++i) {
        if (version.empty() || version.front()<'0' || version.front()>'9') return false;
        while (!version.empty() && version.front()>='0' && version.front()<='9') {
            parts[i]=parts[i]*10+unsigned(version.front()-'0');
            if (parts[i]>65535) return false;
            version.remove_prefix(1);
        }
        if (!i) {
            if (!version.starts_with(".")) return false;
            version.remove_prefix(1);
        }
    }
    return version.empty() && (parts[0]>major || (parts[0]==major && parts[1]>=minor));
}

bool bt_can_set_sample(std::string_view version)
{
    return bt_version_at_least(version, 1, 9);
}

// Only the UART owner updates the cache. The settings UI reads a snapshot
// without waiting for a UART transaction or taking the audio backend lock.
void cache_bt_version(const char *version)
{
    {
        std::lock_guard<std::mutex> lock(s_version_mutex);
        if (strcmp(s_bt_version, version) == 0) return;
        snprintf(s_bt_version, sizeof(s_bt_version), "%s", version);
    }
    nvs_handle_t handle;
    auto err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = *version ? nvs_set_str(handle, NVS_BT_VERSION_KEY, version)
                       : nvs_erase_key(handle, NVS_BT_VERSION_KEY);
        if (err == ESP_OK) err = nvs_commit(handle);
        nvs_close(handle);
    }
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND)
        ESP_LOGW(TAG, "BH1098G version cache write failed: %s", esp_err_to_name(err));
}

esp_err_t query_bt_version(bluetooth_audio_probe_t &report, uint32_t timeout_ms, bool refresh = false);

bool local_sample_supported(bool &extended)
{
    bluetooth_audio_probe_t report{};
    const bool supported = query_bt_version(report, 500) == ESP_OK && bt_can_set_sample(report.version);
    extended = supported && bt_version_at_least(report.version, 1, 14);
    ESP_LOGI(TAG, "BH1098G firmware=%s local SAMPLE=%s", report.version[0] ? report.version : "unknown",
             supported ? "enabled" : "disabled");
    return supported;
}

esp_err_t request_bt_mode(bluetooth_audio_mode_t mode, bool interrupt_for_call, uint32_t timeout_ms);

bool probe_matches(uint32_t hz, uint32_t target)
{
    // Stricter than the normal playback snap tolerance, so 44.1 and 48 kHz
    // never overlap and a marginal measurement is not reported as a pass.
    return target && hz >= target - target / 50 && hz <= target + target / 50;
}

bool start_local_mode()
{
    uart_flush_input(UART_NUM_1);
    s_bt_line_size = 0;
    s_bt_line_overflow = false;
    const auto result = request_bt_mode(BLUETOOTH_AUDIO_LOCAL, false, 1000);
    ESP_LOGI(TAG, "BH1098G local mode ack: %s", esp_err_to_name(result));
    return result == ESP_OK;
}

// BH1098G owns BCLK/WS even when its outputs temporarily float during
// startup. Driving those pins from the ESP would compete with a late clock.
bool configure_sink_clock()
{
    const bool local = s_bt_mode.load() == BLUETOOTH_AUDIO_LOCAL;
    const bool returning = local && s_local_return_pending.exchange(false);
    if (returning) vTaskDelay(pdMS_TO_TICKS(500));
    s_local_slave = false;
    s_transmit_slave = false;
    s_clock_uncertain = false;
    s_rejected_rates = 0;
    s_output_rate.store(DEFAULT_OUTPUT_RATE);
    bool retried = false;
    if (local && !returning && !start_local_mode()) {
        retried = true;
        ESP_LOGW(TAG, "Retrying BH1098G local mode");
        if (!start_local_mode()) {
            s_i2s_error.store(ESP_ERR_INVALID_STATE);
            return false;
        }
    }
    constexpr uint32_t dma = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
    ESP_LOGI(TAG, "I2S DMA before init: free=%u largest=%u",
             unsigned(heap_caps_get_free_size(dma)),
             unsigned(heap_caps_get_largest_free_block(dma)));
    bool extended = false;
    s_local_sample_supported = local && local_sample_supported(extended);
    const bool use_apll = !local || s_local_sample_supported;
    auto init = [use_apll, extended](unsigned descriptors, unsigned frames) {
        // Small DMA fallback buffers leave too little time to feed 96 kHz.
        s_native_96 = extended && descriptors >= SPEAKER_DMA_DESC_NUM;
        auto err = create_i2s(descriptors, frames, use_apll, s_native_96);
        if (s_native_96 && err != ESP_OK) {
            s_native_96 = false;
            if (err == ESP_ERR_INVALID_ARG)
                err = create_i2s(descriptors, frames, use_apll);
        }
        if (use_apll && err == ESP_ERR_INVALID_ARG) {
            // An APLL already in use at a lower frequency may be unable to
            // supply the requested MCLK. Keep standard-rate audio available.
            ESP_LOGW(TAG, "I2S APLL configuration rejected, retrying with 16 kHz XTAL timing");
            err = create_i2s(descriptors, frames, false);
        }
        return err;
    };
    auto error = local && use_apll ? init(SPEAKER_DMA_DESC_NUM, CODEC_DMA_FRAME_NUM)
                                   : init(CODEC_DMA_DESC_NUM, CODEC_DMA_FRAME_NUM);
    if (error == ESP_ERR_NO_MEM && local && use_apll)
        error = init(CODEC_DMA_DESC_NUM, CODEC_DMA_FRAME_NUM);
    if (error == ESP_ERR_NO_MEM) {
        ESP_LOGW(TAG, "Retrying I2S with smaller DMA buffers: free=%u largest=%u",
                 unsigned(heap_caps_get_free_size(dma)),
                 unsigned(heap_caps_get_largest_free_block(dma)));
        error = init(CODEC_DMA_FALLBACK_DESC_NUM, CODEC_DMA_FALLBACK_FRAME_NUM);
    }
    s_i2s_error.store(error);
    if (error != ESP_OK) return false;
    uint32_t raw = 0;
    uint32_t detected = measure_master_rate(&raw);
    if (detected == 0 || !probe_matches(raw, detected)) {
        // A mode acknowledgment can precede the first valid clock. Allow
        // one extra mode request on cold start, never on the BT TX route.
        if (local && !returning && !retried && !s_stop.load()) {
            ESP_LOGW(TAG, "Missing speaker clock, retrying BH1098G local mode");
            if (!start_local_mode()) {
                destroy_i2s();
                s_i2s_error.store(ESP_ERR_INVALID_STATE);
                return false;
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(300));
        }
        detected = measure_master_rate(&raw, local);
        if (!probe_matches(raw, detected)) detected = 0;
    }
    if (local && !detected) {
        ESP_LOGE(TAG, "No verified BH1098G speaker clock, keeping PA muted");
        destroy_i2s();
        s_i2s_error.store(ESP_ERR_INVALID_STATE);
        return false;
    }
    if (returning || detected > MAX_SLAVE_RATE) {
        if (s_local_sample_supported && (detected == 44100 || detected == 48000 || detected > MAX_SLAVE_RATE)) {
            ESP_LOGW(TAG, "Speaker: inherited %u Hz, restoring 16000 Hz", unsigned(detected));
            if (uart_send("AT+SAMPLE=16000\r")) {
                vTaskDelay(pdMS_TO_TICKS(300));
                (void)uart_log_reply(100);
                detected = measure_master_rate(&raw, true);
                if (!probe_matches(raw, detected)) detected = 0;
            }
        }
        if (detected != DEFAULT_OUTPUT_RATE) {
            ESP_LOGE(TAG, "Speaker: unexpected clock %u, keeping PA muted", unsigned(detected));
            destroy_i2s();
            s_i2s_error.store(ESP_ERR_INVALID_STATE);
            return false;
        }
        ESP_LOGI(TAG, "Speaker: verified 16000 Hz, fresh I2S ready");
    }
    if (!s_slave_high_rate && !s_local_sample_supported && detected > DEFAULT_OUTPUT_RATE) {
        ESP_LOGE(TAG, "External I2S clock %u Hz exceeds XTAL fallback timing", unsigned(detected));
        destroy_i2s();
        s_i2s_error.store(ESP_ERR_INVALID_STATE);
        return false;
    }
    if (detected != 0) s_output_rate.store(detected);
    s_local_slave = s_bt_mode.load() == BLUETOOTH_AUDIO_LOCAL;
    s_transmit_slave = s_bt_mode.load() == BLUETOOTH_AUDIO_TRANSMIT;
    s_tx_clock_revision = s_bt_link_revision.load();
    // A previous diagnostic or firmware may have left the module at a
    // different rate. Never assume the default when RX timing is unknown.
    s_clock_uncertain = (s_local_slave || s_transmit_slave) && detected == 0;
    ESP_LOGI(TAG, "output rate %u Hz (measured=%u Hz)",
             (unsigned)s_output_rate.load(), (unsigned)detected);
    return true;
}

void bt_init_task(void *)
{
    if (s_bt_mode.load() == BLUETOOTH_AUDIO_LOCAL && !s_local_return_pending.load()) {
        // sink_init() just switched the rail on: wait for the module to boot
        // before the first AT, otherwise the command is silently dropped.
        vTaskDelay(pdMS_TO_TICKS(BT_BOOT_SETTLE_MS));
    }

    if (s_bt_mode.load() != BLUETOOTH_AUDIO_RECEIVE && s_bt_mode.load() != BLUETOOTH_KEYBOARD_MIC &&
        (s_bt_mode.load() != BLUETOOTH_AUDIO_TRANSMIT || s_bt_connected.load()) &&
        !configure_sink_clock()) {
        ESP_LOGE(TAG, "I2S setup failed; speaker playback unavailable");
    }
    s_bt_ready.store(true);
    s_bt_running.store(false);
    xSemaphoreGive(s_bt_done);
    vTaskDelete(nullptr);
}

bool sink_init(bool keep_call_pa = false)
{
    // PA off before anything else, then power the BT/PA rail.
    if (!keep_call_pa && !pca_output_bit(PCA_PORT0_OUTPUT, PCA_PORT0_CONFIG, PCA_PA_MASK, false)) {
        return false;
    }
    if (!pca_output_bit(PCA_PORT1_OUTPUT, PCA_PORT1_CONFIG, PCA_BT_POWER_MASK, true)) {
        return false;
    }
    ESP_LOGI(TAG, "BT/PA rail on (PCA P1.4)");
    // bt_init_task configures the slave after the module enters audio mode.
    return s_uart_installed || start_uart();
}

void sink_deinit()
{
    if (s_local_slave && s_rx) {
        pa_set(false);
        (void)restore_local_clock();
    }
    s_local_slave = false;
    s_transmit_slave = false;
    s_pending_unmute = false;
    s_rejected_rates = 0;
    destroy_i2s();
    if (s_uart_installed && s_bt_mode.load() == BLUETOOTH_AUDIO_LOCAL) {
        uart_driver_delete(UART_NUM_1);
        s_uart_installed = false;
    }
    pa_set(false);
}

// ---------------------------------------------------------------- settings --

void load_settings()
{
    // Read once, without powering BT/I2S, so global volume keys can preserve
    // the saved level before playback and across audio reinitialization.
    std::lock_guard<std::mutex> guard(s_settings_mutex);
    if (s_settings_loaded) return;
    s_settings_loaded = true;
    nvs_handle_t handle = 0;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) return;
    uint8_t value = 0;
    if (nvs_get_u8(handle, NVS_SPK_VOLUME_KEY, &value) == ESP_OK && value <= 100) {
        s_volume.store(value);
    }
    if (nvs_get_u8(handle, NVS_MODE_KEY, &value) == ESP_OK &&
        value <= AUDIO_OUTPUT_AUTO) {
        s_output_mode.store(value);
    }
    if (nvs_get_u8(handle, NVS_USB_VOLUME_KEY, &value)==ESP_OK && value<=100) s_usb_volume.store(value);
    nvs_close(handle);
}

void save_u8(const char *key, uint8_t value)
{
    nvs_handle_t handle = 0;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return;
    if (nvs_set_u8(handle, key, value) == ESP_OK) nvs_commit(handle);
    nvs_close(handle);
}

// ------------------------------------------------------------------ player --

std::atomic<int32_t> s_wav_seek{-1};
std::atomic_bool s_wav_playback{false};

struct Job {
    s31_recorder::Wav wav;
    uint32_t start_ms = 0;
    FILE *file = nullptr;
    esp_audio_simple_dec_type_t type = ESP_AUDIO_SIMPLE_DEC_TYPE_NONE;
    uint32_t size = 0;
};

esp_audio_simple_dec_type_t type_from_path(const char *path)
{
    const char *dot = strrchr(path, '.');
    if (dot == nullptr) return ESP_AUDIO_SIMPLE_DEC_TYPE_NONE;
    if (strcasecmp(dot, ".mp3") == 0) return ESP_AUDIO_SIMPLE_DEC_TYPE_MP3;
    if (strcasecmp(dot, ".flac") == 0) return ESP_AUDIO_SIMPLE_DEC_TYPE_FLAC;
    if (strcasecmp(dot, ".wav") == 0) return ESP_AUDIO_SIMPLE_DEC_TYPE_WAV;
    if (strcasecmp(dot, ".m4a") == 0) return ESP_AUDIO_SIMPLE_DEC_TYPE_M4A;
    if (strcasecmp(dot, ".aac") == 0) return ESP_AUDIO_SIMPLE_DEC_TYPE_AAC;
    if (strcasecmp(dot, ".ogg") == 0) return ESP_AUDIO_SIMPLE_DEC_TYPE_OGG;
    if (strcasecmp(dot, ".opus") == 0) return ESP_AUDIO_SIMPLE_DEC_TYPE_OGG;
    if (strcasecmp(dot, ".amr") == 0) return ESP_AUDIO_SIMPLE_DEC_TYPE_AMRNB;
    if (strcasecmp(dot, ".awb") == 0) return ESP_AUDIO_SIMPLE_DEC_TYPE_AMRWB;
    return ESP_AUDIO_SIMPLE_DEC_TYPE_NONE;
}

// Compressed streams have no seekable index in the simple decoder path.
// Discard decoded PCM until the saved resume position is reached; the first
// block after that is adjusted by dropping the leading samples in place.
void skip_decoded_audio(esp_audio_simple_dec_handle_t decoder,
                        const uint8_t *&data, size_t &length, uint64_t &skip_us)
{
    if (!skip_us || !length) return;
    esp_audio_simple_dec_info_t info = {};
    if (esp_audio_simple_dec_get_info(decoder, &info) != ESP_AUDIO_ERR_OK ||
        info.sample_rate == 0 || info.channel == 0 || info.bits_per_sample < 8) return;
    const size_t frame_bytes = size_t(info.channel) * ((info.bits_per_sample + 7) / 8);
    const size_t frames = frame_bytes ? length / frame_bytes : 0;
    if (!frames) return;
    const uint64_t block_us = uint64_t(frames) * 1000000ull / info.sample_rate;
    if (skip_us >= block_us) {
        skip_us -= block_us;
        data += frames * frame_bytes;
        length -= frames * frame_bytes;
        return;
    }
    const uint64_t skip_frames = skip_us * info.sample_rate / 1000000ull;
    const size_t skip_bytes = size_t(std::min<uint64_t>(skip_frames, frames)) * frame_bytes;
    data += skip_bytes;
    length -= skip_bytes;
    skip_us = 0;
}

bool play_pcm(Converters &converters, esp_audio_simple_dec_handle_t decoder,
              const uint8_t *data, size_t length)
{
    esp_audio_simple_dec_info_t info = {};
    if (esp_audio_simple_dec_get_info(decoder, &info) != ESP_AUDIO_ERR_OK) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            ESP_LOGW(TAG, "decoder info not available yet");
        }
        return true;
    }
    if (info.sample_rate == 0 || info.channel == 0 || info.bits_per_sample < 8) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            ESP_LOGW(TAG, "decoder info incomplete (rate=%u ch=%u bits=%u)",
                     (unsigned)info.sample_rate, info.channel, info.bits_per_sample);
        }
        return true;
    }
    std::unique_lock<std::mutex> pcm(s_pcm_mutex, std::defer_lock);
    if (!lock_file_pcm(pcm)) return false;
    s_source_pcm_bits=info.bits_per_sample;
    if (!adapt_playback_locked(info.sample_rate)) return false;
    const uint32_t target = s_active_rate.load();
    const uint8_t target_bits=s_active_usb.load() ? s_usb_bits : 16;
    if (!converters.configure(info.sample_rate, info.channel, info.bits_per_sample,
                              target, target_bits, !s_active_usb.load() && s_local_slave)) {
        return false;
    }
    const uint8_t *output = nullptr;
    uint32_t frames = 0;
    const bool monitor = converters.high_rate_speaker ||
                         (!s_active_usb.load() && s_local_slave && target > MAX_SLAVE_RATE);
    const int64_t start = monitor ? esp_timer_get_time() : 0;
    if (!converters.process(data, length, &output, &frames)) return false;
    if (!monitor) return write_pcm(output, frames, target_bits);
    if (!frames) return true;
    // Exclude time blocked inside I2S. A long supply gap indicates risk,
    // not a hardware underrun counter. Log after replenishing the queue.
    const int64_t ready = esp_timer_get_time();
    const int64_t gap = ready - converters.last_write_us;
    const unsigned dma_us = s_codec_dma_frames.load() * 1000000ULL / target;
    if (!write_pcm(output, frames, target_bits)) return false;
    if (converters.last_write_us && gap >= dma_us * 2 / 3 && gap < 1000000 &&
        (!converters.last_gap_log_us || ready - converters.last_gap_log_us >= 5000000)) {
        ESP_LOGW(TAG, "Speaker PCM supply gap=%lld us convert=%lld us DMA=%u us",
                 (long long)gap, (long long)(ready - start), dma_us);
        converters.last_gap_log_us = ready;
    }
    converters.last_write_us = esp_timer_get_time();
    return true;
}

void network_log_link(const char *stage)
{
    if (wifi_setting_get_network_mode() == WIFI_SETTING_NETWORK_CELLULAR) {
        esp_netif_ip_info_t ip{};
        auto *netif = esp_netif_get_default_netif();
        if (netif) esp_netif_get_ip_info(netif, &ip);
        ESP_LOGI(TAG, "radio cellular %s: online=%d interface=%s ip=" IPSTR,
            stage, wifi_setting_is_connected(), netif ? esp_netif_get_desc(netif) : "none", IP2STR(&ip.ip));
        return;
    }
    wifi_ap_record_t ap = {};
    wifi_ps_type_t ps = WIFI_PS_NONE;
    uint8_t protocol = 0;
    const esp_err_t link = esp_wifi_sta_get_ap_info(&ap);
    const esp_err_t power = esp_wifi_get_ps(&ps);
    const esp_err_t protocol_result = esp_wifi_get_protocol(WIFI_IF_STA, &protocol);
    esp_netif_ip_info_t ip = {};
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (netif) esp_netif_get_ip_info(netif, &ip);
    ESP_LOGI(TAG, "radio link %s: STA=%s rssi=%d channel=%u protocol=0x%02x/%s ps=%d/%s ip=" IPSTR " gateway=" IPSTR,
             stage, esp_err_to_name(link), (int)ap.rssi, (unsigned)ap.primary,
             (unsigned)protocol, esp_err_to_name(protocol_result), (int)ps,
             esp_err_to_name(power), IP2STR(&ip.ip), IP2STR(&ip.gw));
    esp_netif_t *default_netif = esp_netif_get_default_netif();
    ESP_LOGI(TAG, "radio default route: interface=%s is_wifi=%d",
             default_netif ? esp_netif_get_desc(default_netif) : "none", default_netif == netif && netif != nullptr);
    for (int i = 0; netif && i < 3; ++i) {
        esp_netif_dns_info_t dns = {};
        if (esp_netif_get_dns_info(netif, static_cast<esp_netif_dns_type_t>(i), &dns) == ESP_OK &&
            dns.ip.type == ESP_IPADDR_TYPE_V4) {
            ESP_LOGI(TAG, "radio DNS server[%d]=" IPSTR, i, IP2STR(&dns.ip.u_addr.ip4));
        }
    }
}

void network_prepare_dns()
{
    // Preserve DHCP MAIN/BACKUP (which may serve local names). Only populate
    // the reserved fallback slot when it has no configured resolver.
    esp_netif_t *netif = esp_netif_get_default_netif();
    if (!netif) return;
    esp_netif_dns_info_t dns = {};
    const auto read = esp_netif_get_dns_info(netif, ESP_NETIF_DNS_FALLBACK, &dns);
    if (read != ESP_OK || !ESP_IP_IS_ANY(dns.ip)) return;
    dns.ip.type = ESP_IPADDR_TYPE_V4;
    dns.ip.u_addr.ip4.addr = ESP_IP4TOADDR(223,5,5,5);
    const auto result = esp_netif_set_dns_info(netif, ESP_NETIF_DNS_FALLBACK, &dns);
    if (result == ESP_OK) ESP_LOGI(TAG, "radio DNS fallback: 223.5.5.5 (DHCP main/backup retained)");
    else ESP_LOGW(TAG, "radio DNS fallback unavailable: %s", esp_err_to_name(result));
}

void network_acquire_wifi()
{
    if (wifi_setting_get_network_mode() == WIFI_SETTING_NETWORK_CELLULAR) {
        network_prepare_dns();
        network_log_link("start");
        return;
    }
    wifi_ps_type_t previous;
    if (esp_wifi_get_ps(&previous) == ESP_OK && previous != WIFI_PS_NONE) {
        const esp_err_t result = esp_wifi_set_ps(WIFI_PS_NONE);
        if (result == ESP_OK) {
            s_network_previous_ps = previous;
            s_network_restore_ps = true;
        } else ESP_LOGW(TAG, "radio Wi-Fi power-save disable failed: %s", esp_err_to_name(result));
    }
    network_prepare_dns();
    network_log_link("start");
}

void network_release_wifi()
{
    if (!s_network_restore_ps) return;
    const esp_err_t result = esp_wifi_set_ps(s_network_previous_ps);
    ESP_LOGI(TAG, "radio Wi-Fi power-save restore: mode=%d result=%s",
             (int)s_network_previous_ps, esp_err_to_name(result));
    s_network_restore_ps = false;
}

// Instrument the standard buffered-read branch without replacing HTTP reads,
// gzip decoding, reconnects, or the SDK's matching release_read ownership.
esp_gmf_err_t network_http_read_filter(esp_gmf_io_handle_t handle, void *payload, uint32_t wanted, int ticks)
{
    auto *io=static_cast<esp_gmf_io_t *>(handle);
    auto *load=static_cast<esp_gmf_payload_t *>(payload);
    uint32_t filled=0;
    esp_gmf_io_get_db_filled_size(handle,&filled);
    const int64_t begin=esp_timer_get_time();
    const auto result=esp_gmf_db_acquire_read(io->data_bus,&io->db_block,wanted,ticks);
    const uint32_t elapsed=uint32_t(esp_timer_get_time()-begin);
    if (result==ESP_GMF_IO_OK) {
        load->buf=io->db_block.buf;
        load->buf_length=io->db_block.buf_length;
        load->valid_size=io->db_block.valid_size;
        load->is_done=io->db_block.is_last;
    }
    s_http_read_stats.record(result==ESP_GMF_IO_OK ? load->valid_size : 0,elapsed,filled);
    return static_cast<esp_gmf_err_t>(result);
}

esp_gmf_err_t network_input_read_filter(esp_gmf_io_handle_t handle, void *payload, uint32_t wanted, int ticks)
{
    uint32_t filled=0;
    esp_gmf_io_get_db_filled_size(handle,&filled);
    const int64_t begin=esp_timer_get_time();
    // Preserve HLS metadata/format detection and its original read semantics.
    const auto result=s_input_read_filter(handle,payload,wanted,ticks);
    auto *load=static_cast<esp_gmf_payload_t *>(payload);
    s_input_read_stats.record(result==ESP_GMF_ERR_OK ? load->valid_size : 0,
                             uint32_t(esp_timer_get_time()-begin),filled);
    return result;
}

bool network_http_is_finite(const esp_gmf_io_t &io)
{
    return io.attr.size > 0 && io.attr.size != UINT64_MAX;
}

int network_http_event(http_stream_event_msg_t *event)
{
    auto *io = static_cast<esp_gmf_io_t *>(event->user_data);
    if (!io || io != s_network_live_http.load() || network_http_is_finite(*io)) return ESP_GMF_ERR_OK;
    auto client = static_cast<esp_http_client_handle_t>(event->http_client);
    if (event->event_id == HTTP_STREAM_PRE_REQUEST) {
        if (s_stop.load() || !s_network_active.load()) return ESP_GMF_ERR_FAIL;
        // The SDK adds Range from the bytes already consumed. A live stream
        // reconnects at the current broadcast position.
        esp_http_client_delete_header(client, "Range");
        esp_http_client_set_timeout_ms(client, LIVE_HTTP_OPEN_TIMEOUT_MS);
    } else if (event->event_id == HTTP_STREAM_ON_RESPONSE) {
        esp_http_client_set_timeout_ms(client, LIVE_HTTP_READ_TIMEOUT_MS);
    }
    return ESP_GMF_ERR_OK;
}

esp_gmf_err_t network_live_http_read_filter(esp_gmf_io_handle_t handle, void *payload, uint32_t wanted, int ticks)
{
    auto *io = static_cast<esp_gmf_io_t *>(handle);
    // Only direct, unknown-length radio streams use this filter. Never wait
    // for a live-stream threshold on a small finite file or HLS playlist.
    uint32_t filled = 0;
    esp_gmf_io_get_db_filled_size(handle, &filled);
    if (!network_http_is_finite(*io) && (!s_network_live_primed || filled < wanted)) {
        const bool startup = !s_network_live_primed;
        const uint32_t requested = startup ? LIVE_HTTP_PREROLL_BYTES : LIVE_HTTP_REBUFFER_BYTES;
        const uint32_t capacity = uint32_t(io->io_cfg.buffer_cfg.buffer_size);
        const uint32_t desired = wanted > requested ? wanted : requested;
        const uint32_t target = desired < capacity/2 ? desired : capacity/2;
        const uint32_t limit_ms = startup ? 5000 : 2500;
        const int64_t begin = esp_timer_get_time();
        for (;;) {
            if (s_stop.load() || !s_network_write_enabled.load() || io->_is_abort)
                return static_cast<esp_gmf_err_t>(ESP_GMF_IO_ABORT);
            if (filled >= target || io->_is_done || uint64_t(esp_timer_get_time()-begin) >= uint64_t(limit_ms)*1000)
                break;
            // The producer continues filling the existing compressed-data
            // ring while the consumer sleeps. Check cancellation every 20 ms.
            vTaskDelay(pdMS_TO_TICKS(20));
            esp_gmf_io_get_db_filled_size(handle, &filled);
        }
        s_network_live_primed = true;
        ESP_LOGI(TAG, "radio buffer: stage=%s queued=%u target=%u wait=%u ms ready=%u",
                 startup ? "startup" : "rebuffer", unsigned(filled), unsigned(target),
                 unsigned((esp_timer_get_time()-begin)/1000), unsigned(filled>=target));
    }
    if (s_stop.load() || !s_network_write_enabled.load() || io->_is_abort)
        return static_cast<esp_gmf_err_t>(ESP_GMF_IO_ABORT);
    return network_http_read_filter(handle, payload, wanted, ticks);
}

esp_gmf_err_io_t network_http_source_read(esp_gmf_io_handle_t handle, void *payload, uint32_t wanted, int ticks)
{
    if (handle == s_network_live_http.load() && (s_stop.load() || !s_network_active.load())) {
        return ESP_GMF_IO_ABORT;
    }
    const auto read = s_http_source_read.load();
    if (!read) return ESP_GMF_IO_FAIL;
    const int64_t begin = esp_timer_get_time();
    s_http_fetch_stats.active.fetch_add(1);
    const auto result = read(handle, payload, wanted, ticks);
    const int64_t end = esp_timer_get_time();
    auto *load = static_cast<esp_gmf_payload_t *>(payload);
    // A 200 response can still contain an error page, or a live MP3 may start
    // between frames. Capture a bounded prefix once, without consuming bytes.
    if (result == ESP_GMF_IO_OK && load->buf && load->valid_size &&
        handle == s_network_live_http.load() && !s_network_live_preview.exchange(true)) {
        char prefix[16*3+1] = {};
        const uint32_t n = load->valid_size < 16 ? load->valid_size : 16;
        for (uint32_t i=0; i<n; ++i) std::snprintf(prefix+i*3,4,"%02X ",unsigned(load->buf[i]));
        ESP_LOGI(TAG, "radio stream prefix: bytes=%u hex=%s", unsigned(load->valid_size), prefix);
    }
    s_http_fetch_stats.read.record(result == ESP_GMF_IO_OK ? load->valid_size : 0,
                                  uint32_t(end-begin), 0);
    s_http_fetch_stats.calls.fetch_add(1);
    if (result < ESP_GMF_IO_OK) s_http_fetch_stats.errors.fetch_add(1);
    s_http_fetch_stats.last_done_ms.store(uint32_t(end/1000));
    s_http_fetch_stats.active.fetch_sub(1);
    return result;
}

esp_gmf_err_t network_http_io_init(void *config, esp_gmf_obj_handle_t *object)
{
    esp_gmf_io_handle_t handle=nullptr;
    const auto result=esp_gmf_io_http_init(static_cast<http_io_cfg_t *>(config),&handle);
    if (result!=ESP_GMF_ERR_OK) return result;
    auto *io=static_cast<esp_gmf_io_t *>(handle);
    auto *http_cfg = static_cast<http_io_cfg_t *>(OBJ_GET_CFG(io));
    http_cfg->event_handle = network_http_event;
    http_cfg->user_data = io;
    // This SDK's HTTP initializer does not copy buffer_cfg.read_filter.
    // Install after init, and preserve it in pool clones (including HLS HTTP).
    io->io_cfg.buffer_cfg.read_filter=network_http_read_filter;
    // Observe the producer after it reserves a writable ring-buffer block.
    // Delegate unchanged to the SDK: gzip, EOF, reconnect and release ownership
    // remain intact. Timing excludes waiting for space in a full ring buffer.
    if (io->acquire_read) {
        s_http_source_read.store(io->acquire_read);
        io->acquire_read=network_http_source_read;
    }
    io->parent.new_obj=network_http_io_init;
    *object=handle;
    return ESP_GMF_ERR_OK;
}

Converters s_network_sink_converter; // Only the ASP sink task uses it; closed after join.

// These hooks belong to the single joined ASP task. Configure them before run;
// never change the pool defaults used by P4 or local music.
esp_gmf_job_func s_network_rate_open = nullptr, s_network_rate_process = nullptr;
struct NetworkRateTiming {
    uint32_t source = 0, destination = 0, blocks = 0;
    uint64_t total_us = 0;
    uint32_t max_us = 0, last_log_ms = 0, last_yield_ms = 0;
} s_network_rate_timing;

esp_gmf_job_err_t network_rate_open(void *self, void *context)
{
    auto *cfg = static_cast<esp_ae_rate_cvt_cfg_t *>(OBJ_GET_CFG(self));
    // Preserve decoded PCM until the actual output device is known.
    // Keep the SDK's filtered resampler, with its least expensive filter and
    // speed-oriented implementation. This also applies on a format reopen.
    cfg->complexity = 1;
    cfg->perf_type = ESP_AE_RATE_CVT_PERF_TYPE_SPEED;
    const auto result = s_network_rate_open(self, context);
    if (result == ESP_GMF_JOB_ERR_OK && cfg->dest_rate)
        s_network_pcm_rate.store(cfg->dest_rate);
    s_network_rate_timing.source = cfg->src_rate;
    s_network_rate_timing.destination = cfg->dest_rate;
    ESP_LOGI(TAG, "radio resampler: source=%u target=%u channels=%u bits=%u complexity=%u perf=speed result=%d",
             unsigned(cfg->src_rate), unsigned(cfg->dest_rate), unsigned(cfg->channel),
             unsigned(cfg->bits_per_sample), unsigned(cfg->complexity), int(result));
    return result;
}

esp_gmf_job_err_t network_rate_process(void *self, void *context)
{
    const int64_t begin = esp_timer_get_time();
    // GMF may reopen internally after a format change. Publish the current
    // output format before processing, which can synchronously call network_write.
    auto *format = static_cast<esp_ae_rate_cvt_cfg_t *>(OBJ_GET_CFG(self));
    if (format->dest_rate) s_network_pcm_rate.store(format->dest_rate);
    const auto result = s_network_rate_process(self, context);
    const uint32_t elapsed = uint32_t(esp_timer_get_time() - begin);
    auto &timing = s_network_rate_timing;
    // The SDK can reopen internally when a station changes its source format.
    auto *cfg = static_cast<esp_ae_rate_cvt_cfg_t *>(OBJ_GET_CFG(self));
    if (result == ESP_GMF_JOB_ERR_OK && cfg->dest_rate)
        s_network_pcm_rate.store(cfg->dest_rate);
    timing.source = cfg->src_rate;
    timing.destination = cfg->dest_rate;
    ++timing.blocks;
    timing.total_us += elapsed;
    if (elapsed > timing.max_us) timing.max_us = elapsed;
    return result;
}

void network_pcm_checkpoint()
{
    auto &timing = s_network_rate_timing;
    uint32_t now = uint32_t(esp_timer_get_time() / 1000);
    // A slow converter can keep I2S permanently underfilled: writes then return
    // immediately, leaving priority-12 work runnable forever. Yield one tick
    // after queuing PCM, outside s_pcm_mutex, at most four times per second.
    // taskYIELD() alone does not allow the lower-priority IDLE0 task to run.
    if (uint32_t(now - timing.last_yield_ms) >= 250) {
        vTaskDelay(1);
        now = uint32_t(esp_timer_get_time() / 1000);
        timing.last_yield_ms = now;
    }
    if (timing.blocks && uint32_t(now - timing.last_log_ms) >= 5000) {
        ESP_LOGI(TAG, "radio resample timing: source=%u target=%u blocks=%u avg=%u us max=%u us window=%u ms (includes input/output wait)",
                 unsigned(timing.source), unsigned(timing.destination), unsigned(timing.blocks),
                 unsigned(timing.total_us / timing.blocks), unsigned(timing.max_us),
                 unsigned(now - timing.last_log_ms));
        timing.blocks = 0;
        timing.total_us = 0;
        timing.max_us = 0;
        timing.last_log_ms = now;
    }
}

int network_write(uint8_t *data, int length, void *)
{
    // Consume callbacks arriving during teardown without touching I2S.
    if (!s_network_write_enabled.load()) return length;
    if (!data || length <= 0 || length % 4) return -1;
    const uint32_t now = uint32_t(esp_timer_get_time() / 1000);
    const uint32_t previous = s_network_last_pcm_ms.exchange(0);
    const uint32_t dma_ms = s_codec_dma_frames.load() * 1000 /
                            s_output_rate.load();
    // Time between callbacks excludes the previous blocking I2S write. This
    // measures delayed PCM supply, not normal playback pacing or HTTP TS EOF.
    bool report=false;
    uint32_t window_ms=0;
    if (previous && uint32_t(now - previous) >= dma_ms * 2 / 3) {
        ++s_network_gap_count;
        if (s_network_gap_count == 1 || uint32_t(now - s_network_gap_log_ms) >= 5000) {
            window_ms=now-s_network_gap_log_ms;
            s_network_gap_log_ms=now;
            report=true;
        }
    }
    bool ok=false;
    {
        std::unique_lock<std::mutex> pcm(s_pcm_mutex, std::defer_lock);
        if (!lock_file_pcm(pcm)) return length;
        const uint8_t *output=nullptr;
        uint32_t frames=0;
        const uint32_t source = s_network_pcm_rate.load();
        s_source_pcm_bits=16;
        if (!adapt_playback_locked(source)) return s_stop.load() ? length : -1;
        const bool usb = s_active_usb.load();
        const bool speaker = !usb && s_local_slave;
        const uint32_t target = s_active_rate.load();
        const uint8_t target_bits = usb ? s_usb_bits : 16;
        if (s_network_sink_converter.src_rate != source || s_network_sink_converter.dst_rate != target) {
            ESP_LOGI(TAG, "radio PCM: source=%u output=%u Hz route=%s",
                     unsigned(source), unsigned(target), usb ? "USB" : speaker ? "speaker" : "BT TX");
        }
        ok=s_network_sink_converter.configure(source,2,16,target,target_bits,speaker) &&
            s_network_sink_converter.process(data,size_t(length),&output,&frames) && write_pcm(output,frames,target_bits);
    }
    // Queue the recovered PCM before printing; diagnostics must not extend an
    // already empty DMA interval. Counters cover the interval since last log.
    if (report) {
        ESP_LOGW(TAG, "radio PCM supply gap: %u ms DMA_capacity=%u ms gaps=%u task_prio=%u window=%u ms http_bytes=%u http_wait_max=%u ms http_buf_before=%u input_bytes=%u input_wait_max=%u ms input_buf_before=%u",
                 unsigned(now-previous),unsigned(dma_ms),s_network_gap_count,
                 unsigned(uxTaskPriorityGet(nullptr)),unsigned(window_ms),
                 unsigned(s_http_read_stats.bytes.exchange(0)),
                 unsigned(s_http_read_stats.max_wait_us.exchange(0)/1000),
                 unsigned(s_http_read_stats.buffer_before.load()),
                 unsigned(s_input_read_stats.bytes.exchange(0)),
                 unsigned(s_input_read_stats.max_wait_us.exchange(0)/1000),
                 unsigned(s_input_read_stats.buffer_before.load()));
        const uint32_t last_read = s_http_fetch_stats.last_done_ms.load();
        const uint32_t log_now = uint32_t(esp_timer_get_time()/1000);
        ESP_LOGW(TAG, "radio HTTP producer: window=%u ms read_bytes=%u reads=%u read_max=%u ms errors=%u active=%u since_done=%u ms",
                 unsigned(window_ms), unsigned(s_http_fetch_stats.read.bytes.exchange(0)),
                 unsigned(s_http_fetch_stats.calls.exchange(0)),
                 unsigned(s_http_fetch_stats.read.max_wait_us.exchange(0)/1000),
                 unsigned(s_http_fetch_stats.errors.exchange(0)), unsigned(s_http_fetch_stats.active.load()),
                 unsigned(last_read ? log_now-last_read : 0));
    }
    if (ok) network_pcm_checkpoint();
    s_network_last_pcm_ms.store(uint32_t(esp_timer_get_time() / 1000));
    return ok ? length : -1;
}

int network_prepare(esp_asp_handle_t *handle, void *)
{
    s_network_pcm_rate.store(s_output_rate.load());
    s_network_last_pcm_ms.store(0);
    s_network_gap_log_ms = uint32_t(esp_timer_get_time()/1000);
    s_network_gap_count = 0;
    s_network_rate_timing = {};
    s_network_rate_timing.last_log_ms = s_network_gap_log_ms;
    s_network_rate_timing.last_yield_ms = s_network_gap_log_ms;
    s_network_live_http.store(nullptr);
    s_network_live_preview.store(false);
    s_network_live_primed = false;
    // The ASP callback passes its opaque handle directly (same API as P4).
    esp_gmf_pipeline_handle_t pipeline = nullptr;
    esp_gmf_element_handle_t rate = nullptr, channel = nullptr, bits = nullptr;
    if (esp_audio_simple_player_get_pipeline(reinterpret_cast<esp_asp_handle_t>(handle), &pipeline) != ESP_GMF_ERR_OK ||
        !pipeline ||
        esp_gmf_pipeline_get_el_by_name(pipeline, "aud_rate_cvt", &rate) != ESP_GMF_ERR_OK || !rate ||
        esp_gmf_pipeline_get_el_by_name(pipeline, "aud_ch_cvt", &channel) != ESP_GMF_ERR_OK || !channel ||
        esp_gmf_pipeline_get_el_by_name(pipeline, "aud_bit_cvt", &bits) != ESP_GMF_ERR_OK || !bits) return -1;
    auto *rate_element = static_cast<esp_gmf_element_t *>(rate);
    if (!OBJ_GET_CFG(rate) || !rate_element->ops.open || !rate_element->ops.process) return -1;
    if (rate_element->ops.open != network_rate_open) {
        s_network_rate_open = rate_element->ops.open;
        rate_element->ops.open = network_rate_open;
    }
    if (rate_element->ops.process != network_rate_process) {
        s_network_rate_process = rate_element->ops.process;
        rate_element->ops.process = network_rate_process;
    }
    esp_gmf_io_handle_t input=nullptr;
    if (esp_gmf_pipeline_get_in(pipeline,&input)==ESP_GMF_ERR_OK && input) {
        auto *io=static_cast<esp_gmf_io_t *>(input);
        if (std::strcmp(OBJ_GET_TAG(input),"io_hls")==0 && io->io_cfg.buffer_cfg.read_filter) {
            s_input_read_filter=io->io_cfg.buffer_cfg.read_filter;
            io->io_cfg.buffer_cfg.read_filter=network_input_read_filter;
        } else if (std::strcmp(OBJ_GET_TAG(input),"io_http")==0) {
            s_network_live_http.store(input);
            io->io_cfg.buffer_cfg.read_filter=network_live_http_read_filter;
        }
    }
    // Follow the decoder through GMF; convert once at the shared PCM sink.
    // The ceiling also bounds memory for unusually high rate streams.
    if (esp_gmf_rate_cvt_set_max_dest_rate(rate, 96000) != ESP_GMF_ERR_OK ||
        esp_gmf_ch_cvt_set_dest_channel(channel, 2) != ESP_GMF_ERR_OK ||
        esp_gmf_bit_cvt_set_dest_bits(bits, 16) != ESP_GMF_ERR_OK) return -1;
    ESP_LOGI(TAG, "radio pipeline PCM: adaptive stereo 16 bit -> %s",
             s_active_usb.load() ? "USB" : "BH1098G");
    return 0;
}

int network_event(esp_asp_event_pkt_t *event, void *)
{
    if (!event || !event->payload || !s_network_active.load()) return 0;
    if (event->type == ESP_ASP_EVENT_TYPE_STATE) {
        // Pauses, first playback and teardown are intentional supply gaps.
        s_network_last_pcm_ms.store(0);
        const auto state = *static_cast<esp_asp_state_t *>(event->payload);
        if (state == ESP_ASP_STATE_RUNNING) s_state.store(AUDIO_PLAYBACK_PLAYING);
        else if (state == ESP_ASP_STATE_PAUSED) s_state.store(AUDIO_PLAYBACK_PAUSED);
        else if (state == ESP_ASP_STATE_STOPPED) s_state.store(AUDIO_PLAYBACK_STOPPED);
        else if (state == ESP_ASP_STATE_FINISHED || state == ESP_ASP_STATE_ERROR) {
            s_network_write_enabled.store(false);
            s_state.store(state == ESP_ASP_STATE_ERROR ? AUDIO_PLAYBACK_ERROR : AUDIO_PLAYBACK_FINISHED);
            pa_set(false);
            if (state == ESP_ASP_STATE_ERROR) network_log_link("error");
        }
        ESP_LOGI(TAG, "radio state: %s", esp_audio_simple_player_state_to_str(state));
    } else if (event->type == ESP_ASP_EVENT_TYPE_MUSIC_INFO) {
        auto *info = static_cast<esp_asp_music_info_t *>(event->payload);
        ESP_LOGI(TAG, "radio decoded PCM: %d Hz %u ch %u bit", info->sample_rate,
                 (unsigned)info->channels, (unsigned)info->bits);
    }
    return 0;
}

int network_hls_format(esp_hls_file_seg_info_t *info, void *context)
{
    if (!info || !context || !info->format || info->format == UINT32_MAX) return -1;
    if (s_hls_format == info->format) return 0;
    esp_gmf_pipeline_handle_t pipeline = nullptr;
    esp_gmf_element_handle_t decoder = nullptr;
    if (esp_audio_simple_player_get_pipeline(context, &pipeline) != ESP_GMF_ERR_OK || !pipeline ||
        esp_gmf_pipeline_get_el_by_name(pipeline, "aud_dec", &decoder) != ESP_GMF_ERR_OK || !decoder) return -1;
    esp_gmf_info_sound_t sound = {};
    sound.format_id = info->format;
    sound.sample_rates = s_output_rate.load();
    sound.channels = 2;
    sound.bits = 16;
    if (esp_gmf_audio_dec_reconfig_by_sound_info(decoder, &sound) != ESP_GMF_ERR_OK) return -1;
    s_hls_format = info->format;
    ESP_LOGI(TAG, "radio HLS audio format: %c%c%c%c", char(info->format),
             char(info->format >> 8), char(info->format >> 16), char(info->format >> 24));
    return 0;
}

bool stop_network_locked()
{
    s_network_write_enabled.store(false);
    s_network_active.store(false);
    if (!s_network_player) { network_release_wifi(); return true; }
    esp_asp_state_t state = ESP_ASP_STATE_NONE;
    esp_audio_simple_player_get_state(s_network_player, &state);
    if (state == ESP_ASP_STATE_RUNNING || state == ESP_ASP_STATE_PAUSED) {
        // The decoder may be blocked on an empty ring while HTTP is still
        // waiting for data. Wake it so GMF can reach its socket shutdown.
        if (auto input = s_network_live_http.load()) esp_gmf_io_abort(input);
        const auto ret = esp_audio_simple_player_stop(s_network_player);
        if (ret != ESP_GMF_ERR_OK) {
            ESP_LOGE(TAG, "radio stop incomplete: %d; retaining player for retry", (int)ret);
            return false;
        }
    }
    if (esp_audio_simple_player_destroy(s_network_player) != ESP_GMF_ERR_OK) return false;
    s_network_player = nullptr;
    s_network_live_http.store(nullptr); // All source tasks have now been joined.
    s_network_live_primed = false;
    s_network_live_preview.store(false);
    s_input_read_filter = nullptr;
    // ASP unregisters the shared decoder registry when its last player dies.
    s_decoders_registered = false;
    s_hls_format = 0;
    network_release_wifi();
    return true;
}

bool create_network_locked()
{
    static bool adapter_ready = false;
    if (!adapter_ready) { media_lib_add_default_adapter(); adapter_ready = true; }
    // Local and network playback are serialized; transfer decoder-registry
    // ownership to ASP so a later destroy cannot invalidate a local decoder.
    if (s_decoders_registered) {
        esp_audio_simple_dec_unregister_default();
        esp_audio_dec_unregister_default();
        s_decoders_registered = false;
    }
    s_http_read_stats.reset();
    s_input_read_stats.reset();
    s_http_fetch_stats.reset(); // Previous ASP/HTTP/HLS tasks have been joined.
    esp_asp_cfg_t config = {};
    config.out.cb = network_write;
    config.task_prio = NETWORK_AUDIO_PRIORITY;
    config.task_core = 0;
    config.task_stack = 8192;
    config.task_stack_in_ext = true;
    config.prev = network_prepare;
    ESP_LOGI(TAG, "radio scheduling: PCM priority=%u core=0 DMA=%u ms HLS_buffer=%u KB HTTP_buffer=%u KB",
             unsigned(NETWORK_AUDIO_PRIORITY),
             unsigned(s_codec_dma_frames.load() * 1000 / s_output_rate.load()),
             128u,unsigned(NETWORK_HTTP_BUFFER_BYTES/1024));
    if (esp_audio_simple_player_new(&config, &s_network_player) != ESP_GMF_ERR_OK) return false;
    esp_gmf_pool_handle_t pool = nullptr;
    if (esp_audio_simple_player_get_pool(s_network_player, &pool) != ESP_GMF_ERR_OK || !pool) return false;
    http_io_cfg_t http = HTTP_STREAM_CFG_DEFAULT();
    http.io_cfg.buffer_cfg.buffer_size=NETWORK_HTTP_BUFFER_BYTES;
    http.crt_bundle_attach = esp_crt_bundle_attach;
    esp_gmf_io_handle_t http_io = nullptr;
    if (network_http_io_init(&http, &http_io) != ESP_GMF_ERR_OK) return false;
    if (esp_audio_simple_player_register_io(s_network_player, http_io) != ESP_GMF_ERR_OK) {
        esp_gmf_obj_delete(http_io);
        return false;
    }
    esp_hls_io_cfg_t hls = {};
    hls.name = "io_hls";
    hls.pool = pool;
    hls.file_seg_cb = network_hls_format;
    hls.ctx = s_network_player;
    hls.io_cfg.thread.stack = 20 * 1024;
    hls.io_cfg.thread.prio = 9;
    hls.io_cfg.thread.core = 0;
    hls.io_cfg.thread.stack_in_ext = true;
    hls.io_cfg.buffer_cfg.buffer_size = 128 * 1024;
    esp_gmf_io_handle_t hls_io = nullptr;
    if (esp_gmf_io_hls_init(&hls, &hls_io) != ESP_GMF_ERR_OK) return false;
    if (esp_audio_simple_player_register_io(s_network_player, hls_io) != ESP_GMF_ERR_OK) {
        esp_gmf_obj_delete(hls_io);
        return false;
    }
    return esp_audio_simple_player_set_event(s_network_player, network_event, nullptr) == ESP_GMF_ERR_OK;
}

bool join_worker_locked()
{
    s_speaker_retry.store(false);
    // Cancel metadata work before changing or stopping the current song.
    ++s_duration_generation;
    s_stop.store(true);
    if (!stop_network_locked()) return false;
    s_network_sink_converter.close();
    s_usb_loss_pause.store(false);
    if (s_worker == nullptr) {
        { std::lock_guard<std::mutex> pcm(s_pcm_mutex);
          usb_audio_output_stop(); s_usb_streaming=false; s_active_usb.store(false);
          s_source_pcm_bits=16; s_source_rate=0; }
        (void)xSemaphoreTake(s_exited, 0);
        s_ringtone_playback.store(false);
        s_stop.store(false);
        s_pause.store(false);
        return true;
    }
    s_stop.store(true);
    if (xSemaphoreTake(s_exited, pdMS_TO_TICKS(3000)) != pdTRUE) {
        // A stuck write with no master clock would otherwise freeze the UI.
        ESP_LOGE(TAG, "worker did not stop in time; keeping its resources alive");
        return false;
    }
    s_worker = nullptr;
    s_ringtone_playback.store(false);
    { std::lock_guard<std::mutex> pcm(s_pcm_mutex);
      usb_audio_output_stop(); s_usb_streaming=false; s_active_usb.store(false);
      s_source_pcm_bits=16; s_source_rate=0; }
    s_stop.store(false);
    s_pause.store(false);
    return true;
}

struct DurationJob {
    char *path;
    uint32_t generation;
};
struct DurationScan {
    uint32_t generation;
    int64_t last_yield;
};

bool duration_progress(void *context)
{
    auto *scan = static_cast<DurationScan *>(context);
    if (scan->generation != s_duration_generation.load() || !s_initialized.load()) return false;
    const int64_t now = esp_timer_get_time();
    if (now - scan->last_yield >= 20000) {
        vTaskDelay(1);
        scan->last_yield = esp_timer_get_time();
    }
    return scan->generation == s_duration_generation.load();
}

void duration_task(void *)
{
    DurationJob job = {};
    for (;;) {
        if (xQueueReceive(s_duration_queue, &job, portMAX_DELAY) != pdTRUE) continue;
        DurationScan scan{job.generation, esp_timer_get_time()};
        // Allow decoding/output to start before metadata scans compete for SD.
        while (duration_progress(&scan) && s_played_frames.load() == 0 &&
               s_state.load() == AUDIO_PLAYBACK_PLAYING) vTaskDelay(pdMS_TO_TICKS(20));
        uint32_t duration = 0;
        AudioFileDurationDetails details;
        const int64_t begin = esp_timer_get_time();
        if (duration_progress(&scan)) {
            FILE *file = fopen(job.path, "rb");
            if (file) {
                audio_file_duration_read(file, job.path, &duration, duration_progress, &scan, &details);
                fclose(file);
            }
        }
        xSemaphoreTake(s_lock, portMAX_DELAY);
        const bool current = job.generation == s_duration_generation.load() && s_initialized.load();
        if (current && duration) s_duration_ms.store(duration);
        xSemaphoreGive(s_lock);
        ESP_LOGI(TAG, "duration metadata: applied=%d duration=%u ms time=%lld ms path=%s",
                 current && duration != 0, (unsigned)duration,
                 (long long)((esp_timer_get_time() - begin) / 1000), job.path);
        if (current && !duration) {
            ESP_LOGW(TAG, "duration unavailable: stage=%s reason=%s first=%ld frames=%u reads=%u",
                     details.stage, details.failure, details.first_frame,
                     (unsigned)details.frames, (unsigned)details.reads);
        }
        free(job.path);
    }
}

// Called with s_lock held. Queue owns the path until consumed/replaced.
void queue_duration(const char *path)
{
    if (!s_duration_queue) {
        s_duration_queue = xQueueCreate(1, sizeof(DurationJob));
        if (!s_duration_queue) return;
        if (xTaskCreate(duration_task, "s31_duration", 4096, nullptr, 2, nullptr) != pdPASS) {
            vQueueDelete(s_duration_queue);
            s_duration_queue = nullptr;
            ESP_LOGW(TAG, "duration worker creation failed");
            return;
        }
    }
    DurationJob job{strdup(path), s_duration_generation.load()};
    if (!job.path) return;
    DurationJob pending = {};
    if (xQueueReceive(s_duration_queue, &pending, 0) == pdTRUE) free(pending.path);
    if (xQueueSend(s_duration_queue, &job, 0) != pdTRUE) free(job.path);
}

// Finds the byte offset of the frame at target_ms. Uses `buf` as scratch space.
bool find_amr_offset(FILE *f, bool wb, uint32_t target_ms,
                     uint8_t *buf, size_t cap, long &offset)
{
    // Frame sizes including the header byte; 0 = invalid
    static constexpr uint8_t NB[16] = {13,14,16,18,20,21,27,32,6,0,0,0,0,0,0,1};
    static constexpr uint8_t WB[16] = {18,24,33,37,41,47,51,59,61,6,0,0,0,0,1,1};
    const uint8_t *sizes = wb ? WB : NB;
    const char *magic = wb ? "#!AMR-WB\n" : "#!AMR\n";
    const size_t header = strlen(magic);

    if (fseek(f, 0, SEEK_SET) || fread(buf, 1, header, f) != header ||
        memcmp(buf, magic, header)) return false;

    uint32_t frames = target_ms / 20;
    long base = header;   // file position of the current block
    size_t at = 0;        // next frame, relative to the block
    while (frames && !s_stop.load()) {
        const size_t n = fread(buf, 1, cap, f);
        if (!n) break;
        while (frames && at < n) {
            const uint8_t size = sizes[(buf[at] >> 3) & 15];
            if (!size) return false;
            at += size;
            --frames;
        }
        if (!frames) break;
        at -= n;          // the last frame may cross into the next block
        base += n;
    }
    offset = base + at;
    return frames == 0 && !ferror(f);
}

void worker_task(void *arg)
{
    auto *job = static_cast<Job *>(arg);
    esp_audio_simple_dec_handle_t decoder = nullptr;
    Converters converters;
    uint8_t *input = static_cast<uint8_t *>(malloc(INPUT_CHUNK_BYTES));
    uint8_t *output = static_cast<uint8_t *>(malloc(OUTPUT_CHUNK_INITIAL));
    size_t output_capacity = OUTPUT_CHUNK_INITIAL;
    bool ok = input != nullptr && output != nullptr;
    bool failed = false;
    // Resume offset for compressed streams; raw WAV seeks by file offset.
    uint64_t skip_us = job->wav.rate ? 0 : uint64_t(job->start_ms) * 1000;

    if (!s_decoders_registered) {
        esp_audio_dec_register_default();
        esp_audio_simple_dec_register_default();
        s_decoders_registered = true;
    }
    if (ok && !job->wav.rate) {
        esp_audio_simple_dec_cfg_t cfg = {};
        cfg.dec_type = job->type;
        cfg.use_frame_dec = false;
        if (esp_audio_simple_dec_open(&cfg, &decoder) != ESP_AUDIO_ERR_OK) {
            ESP_LOGE(TAG, "simple decoder open failed for type %d", (int)job->type);
            ok = false;
            failed = true;
        }
    }

    if (ok) {
        // The first playback is also what powers the BT/PA rail and applies
        // mode 1 (see bt_init_task).  Do not feed I2S until that finished:
        // writing without a master clock only spins on timeouts.
        const int64_t wait_started = esp_timer_get_time();
        while (!s_active_usb.load() && !s_bt_ready.load() && !s_stop.load() &&
               esp_timer_get_time() - wait_started < BT_INIT_TIMEOUT_US) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
        ESP_LOGI(TAG, "PCM path %s after %lld ms (rate=%u Hz, volume=%d)",
                 s_bt_ready.load() ? "ready" : "NOT ready",
                 (long long)((esp_timer_get_time() - wait_started) / 1000),
                 (unsigned)s_output_rate.load(), s_volume.load());
        {
            std::lock_guard<std::mutex> pcm(s_pcm_mutex);
            ok=select_sink_locked()==ESP_OK || s_tx_pending.load();
        }
        if (!ok) failed=true;

        size_t prefix = 0;
        const bool nb = job->type == ESP_AUDIO_SIMPLE_DEC_TYPE_AMRNB;
        const bool wb = job->type == ESP_AUDIO_SIMPLE_DEC_TYPE_AMRWB;
        if (ok && (nb || wb) && job->start_ms) {
            long offset = 0;
            if (find_amr_offset(job->file, wb, job->start_ms, input, INPUT_CHUNK_BYTES, offset) &&
                !fseek(job->file, offset, SEEK_SET)) {
                prefix = wb ? 9 : 6;
                memcpy(input, wb ? "#!AMR-WB\n" : "#!AMR\n", prefix);
                skip_us = 0;
            } else {
                clearerr(job->file);
                rewind(job->file);   // fall back to decode-and-discard
            }
        }

        while (ok && !s_stop.load()) {
            if (pcm_held()) {
                vTaskDelay(pdMS_TO_TICKS(20));
                continue;
            }
            if (job->wav.rate) {
                const int32_t requested = s_wav_seek.exchange(-1);
                if (requested >= 0) {
                    const uint32_t offset = std::min<uint64_t>(job->wav.bytes,
                        uint64_t(requested) * job->wav.rate / 1000 * 2);
                    if (fseek(job->file, 44 + offset, SEEK_SET)) { failed = true; break; }
                    s_played_time_us.store(uint64_t(offset) * 500000 / job->wav.rate);
                    converters.close();
                }
                const long at = ftell(job->file);
                if (at < 44) { failed = true; break; }
                const size_t remaining = job->wav.bytes - size_t(at - 44);
                if (!remaining) break;
                const size_t count = fread(input, 2, std::min(remaining, size_t(INPUT_CHUNK_BYTES)) / 2, job->file);
                if (!count) { failed = true; break; }
                std::unique_lock<std::mutex> pcm(s_pcm_mutex, std::defer_lock);
                if (!lock_file_pcm(pcm)) break;
                s_source_pcm_bits=16;
                if (!adapt_playback_locked(job->wav.rate)) { failed=true; break; }
                const uint8_t bits = s_active_usb.load() ? s_usb_bits : 16;
                const uint8_t *converted = nullptr;
                uint32_t frames = 0;
                failed = !converters.configure(job->wav.rate, 1, 16, s_active_rate.load(), bits) ||
                         !converters.process(input, count * 2, &converted, &frames) ||
                         (!s_stop.load() && !write_pcm(converted, frames, bits));
                if (failed) break;
                s_file_pos.store(uint32_t(ftell(job->file)));
                continue;
            }
            const size_t got = fread(input + prefix, 1, INPUT_CHUNK_BYTES - prefix, job->file);
            const size_t length = got + prefix;
            prefix = 0;
            if (length == 0) {
                if (ferror(job->file)) {
                    ESP_LOGE(TAG, "file read failed");
                    failed = true;
                }
                break;
            }
            const bool eos = length < INPUT_CHUNK_BYTES || feof(job->file);
            esp_audio_simple_dec_raw_t raw = {};
            raw.buffer = input;
            raw.len = length;
            raw.eos = eos;

            while (raw.len > 0 && !s_stop.load()) {
                esp_audio_simple_dec_out_t frame = {};
                frame.buffer = output;
                frame.len = output_capacity;
                const esp_audio_err_t result =
                    esp_audio_simple_dec_process(decoder, &raw, &frame);
                if (result == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
                    if (frame.needed_size <= output_capacity ||
                        frame.needed_size > OUTPUT_CHUNK_MAX) {
                        ESP_LOGE(TAG, "decoder needs an unusable output buffer (%u)",
                                 (unsigned)frame.needed_size);
                        failed = true;
                        break;
                    }
                    auto *grown = static_cast<uint8_t *>(realloc(output, frame.needed_size));
                    if (grown == nullptr) {
                        ESP_LOGE(TAG, "decoder output buffer allocation failed");
                        failed = true;
                        break;
                    }
                    output = grown;
                    output_capacity = frame.needed_size;
                    continue;
                }
                if (result != ESP_AUDIO_ERR_OK) {
                    ESP_LOGE(TAG, "decode failed: %d", (int)result);
                    failed = true;
                    break;
                }
                if (frame.decoded_size > 0) {
                    const uint8_t *pcm = frame.buffer;
                    size_t pcm_bytes = frame.decoded_size;
                    if (skip_us) {
                        while (skip_us && pcm_held() && !s_stop.load())
                            vTaskDelay(pdMS_TO_TICKS(20));
                        skip_decoded_audio(decoder, pcm, pcm_bytes, skip_us);
                        if (!skip_us)
                            ESP_LOGI(TAG, "resume position reached: %u ms",
                                     unsigned(job->start_ms));
                    }
                    if (pcm_bytes &&
                        !play_pcm(converters, decoder, pcm, pcm_bytes)) {
                        if (!s_stop.load()) {
                            ESP_LOGE(TAG, "PCM output failed");
                            failed = true;
                        }
                        break;
                    }
                }
                const uint32_t consumed = raw.consumed;
                raw.buffer += consumed;
                raw.len -= consumed;
                // No progress means the decoder wants more input.
                if (consumed == 0 && frame.decoded_size == 0) break;
            }
            s_file_pos.store((uint32_t)ftell(job->file));
            if (failed || s_stop.load()) break;
            if (eos) break;
        }
        // Let the DMA ring drain before cutting the amplifier, otherwise the
        // last fraction of a second is lost.
        if (!s_stop.load()) {
            const unsigned drain_ms = s_codec_dma_frames.load() * 1000 / s_active_rate.load() + 20;
            vTaskDelay(pdMS_TO_TICKS(s_active_usb.load() ? 250 : std::max(120u, drain_ms)));
        }
        pa_set(false);
    }

    if (decoder) esp_audio_simple_dec_close(decoder);
    converters.close();
    free(input);
    free(output);
    if (job->file) fclose(job->file);
    delete job;

    s_wav_playback.store(false);
    const audio_playback_state_t final_state =
        failed ? AUDIO_PLAYBACK_ERROR
               : (s_stop.load() ? AUDIO_PLAYBACK_STOPPED : AUDIO_PLAYBACK_FINISHED);
    s_state.store(final_state);
    xSemaphoreGive(s_exited);
    vTaskDelete(nullptr);
}

}  // namespace

// ------------------------------------------------------------------- API ----

extern "C" {

static esp_err_t initialize_audio(bool use_usb, bool call_recording = false)
{
    if (s_call_audio.load() != call_recording) return ESP_ERR_INVALID_STATE;
    if (s_speaker_restore_pending.load()) {
        std::lock_guard<std::mutex> route(s_pa_mutex);
        if (!restore_speaker_locked()) return ESP_FAIL;
    }
    if (s_initialized.load()) {
        const auto mode = s_bt_mode.load();
        if ((mode == BLUETOOTH_AUDIO_LOCAL ||
             (mode == BLUETOOTH_AUDIO_TRANSMIT && s_bt_connected.load())) &&
            !s_bt_running.load() && !s_tx && !s_active_usb.load()) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            const bool ready = configure_sink_clock();
            s_bt_ready.store(ready);
            xSemaphoreGive(s_lock);
            if (!ready && !use_usb) return s_i2s_error.load();
        }
        return ESP_OK;
    }
    ensure_sync();
    load_settings();

    if (use_usb) (void)ensure_usb_host();
    if (!sink_init(call_recording)) {
        sink_deinit();
        if (use_usb) finish_usb_host();
        return ESP_FAIL;
    }
    s_initialized.store(true);
    s_state.store(AUDIO_PLAYBACK_IDLE);
    s_played_frames.store(0);
    s_played_time_us.store(0);
    s_file_pos.store(0);
    s_file_size.store(0);

    if (!s_bt_running.exchange(true)) {
        (void)xSemaphoreTake(s_bt_done, 0);
        s_bt_ready.store(false);
        if (xTaskCreate(bt_init_task, "s31_bt_init", 4096, nullptr, 3, nullptr) != pdPASS) {
            ESP_LOGW(TAG, "BT init task creation failed");
            s_bt_ready.store(true);  // do not make playback wait for nothing
            s_bt_running.store(false);
            xSemaphoreGive(s_bt_done);
        }
    }
    ESP_LOGI(TAG, "ready: BH1098G backend, PA on PCA9535 P0.4, volume=%d",
             s_volume.load());
    return ESP_OK;
}

esp_err_t audio_radio_init(void)
{
    if (s_bt_firmware_busy.load()) return ESP_ERR_INVALID_STATE;
    std::lock_guard<std::mutex> backend(s_backend_mutex);
    return initialize_audio(true);
}

esp_err_t audio_radio_play(const char *url)
{
    if (!url || (strncmp(url, "http://", 7) && strncmp(url, "https://", 8))) return ESP_ERR_INVALID_ARG;
    if (s_bt_mode.load() == BLUETOOTH_AUDIO_RECEIVE || s_bt_mode.load() == BLUETOOTH_KEYBOARD_MIC) return ESP_ERR_INVALID_STATE;
    const esp_err_t init = audio_radio_init();
    if (init != ESP_OK) return init;
    if (s_output_mode.load()==AUDIO_OUTPUT_USB && !force_speaker_output())
        usb_audio_output_wait_connected(1500);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_call_audio.load() || s_bt_switching.load()
#if CONFIG_MYPAPER_S31_CELLULAR
        || pins::phone::busy()
#endif
    ) {
        xSemaphoreGive(s_lock);
        return ESP_ERR_INVALID_STATE;
    }
    if (!join_worker_locked()) {
        xSemaphoreGive(s_lock);
        return ESP_FAIL;
    }
    s_played_frames.store(0);
    s_played_time_us.store(0);
    s_duration_ms.store(0);
    s_file_pos.store(0);
    s_file_size.store(0);
    {
        std::lock_guard<std::mutex> pcm(s_pcm_mutex);
        (void)select_sink_locked();
    }
    const int64_t deadline = esp_timer_get_time() + BT_INIT_TIMEOUT_US;
    while (!s_active_usb.load() && !s_bt_ready.load() && esp_timer_get_time() < deadline) vTaskDelay(pdMS_TO_TICKS(20));
    esp_err_t route=ESP_FAIL;
    { std::lock_guard<std::mutex> pcm(s_pcm_mutex); route=select_sink_locked(); }
    if (route==ESP_OK) network_acquire_wifi();
    if (route!=ESP_OK || !create_network_locked()) {
        ESP_LOGE(TAG, "Radio startup failed: stage=%s result=%s internal_free=%u dma_free=%u",
                 route != ESP_OK ? "audio-output" : "player-create",
                 esp_err_to_name(route != ESP_OK ? route : ESP_FAIL),
                 unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                 unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)));
        stop_network_locked();
        s_state.store(AUDIO_PLAYBACK_ERROR);
        xSemaphoreGive(s_lock);
        return route != ESP_OK ? route : ESP_FAIL;
    }
    s_state.store(AUDIO_PLAYBACK_PLAYING);
    s_network_active.store(true);
    s_network_write_enabled.store(true);
    const auto result = esp_audio_simple_player_run(s_network_player, url, nullptr);
    if (result != ESP_GMF_ERR_OK) {
        ESP_LOGE(TAG, "radio start failed: %d", (int)result);
        stop_network_locked();
        pa_set(false);
        s_state.store(AUDIO_PLAYBACK_ERROR);
    }
    xSemaphoreGive(s_lock);
    return result == ESP_GMF_ERR_OK ? ESP_OK : ESP_FAIL;
}

static esp_err_t play_file(const char *path, bool ringtone, int32_t wav_position = -1)
{
    if (path == nullptr) return ESP_ERR_INVALID_ARG;
    if (s_bt_mode.load() == BLUETOOTH_AUDIO_RECEIVE || s_bt_mode.load() == BLUETOOTH_KEYBOARD_MIC) return ESP_ERR_INVALID_STATE;
    if (ringtone) s31_recorder::stop();
    if (ringtone && !s_ringtone_requested.load()) return ESP_ERR_INVALID_STATE;
    const esp_audio_simple_dec_type_t type = type_from_path(path);
    if (type == ESP_AUDIO_SIMPLE_DEC_TYPE_NONE) return ESP_ERR_NOT_SUPPORTED;

    const auto err = audio_radio_init();
    if (err != ESP_OK) return err;
    if (!ringtone && s_output_mode.load() == AUDIO_OUTPUT_USB && !force_speaker_output())
        usb_audio_output_wait_connected(1500);

    FILE *file = fopen(path, "rb");
    if (file == nullptr) {
        ESP_LOGE(TAG, "cannot open %s", path);
        return ESP_ERR_NOT_FOUND;
    }
    fseek(file, 0, SEEK_END);
    const long size = ftell(file);
    rewind(file);
    if (size <= 0) {
        fclose(file);
        return ESP_ERR_INVALID_SIZE;
    }

    auto *job = new (std::nothrow) Job();
    if (job == nullptr) {
        fclose(file);
        return ESP_ERR_NO_MEM;
    }
    job->file = file;
    job->type = type;
    job->size = (uint32_t)size;
    if (wav_position >= 0) {
        if (job->wav.read(file)) {
            job->start_ms = std::min(uint32_t(wav_position), job->wav.duration());
        } else {
            // Compressed formats are decoded from the beginning and the output
            // up to start_ms is discarded in worker_task.
            job->wav = {};
            clearerr(file);
            if (fseek(file, 0, SEEK_SET) != 0) {
                fclose(file);
                delete job;
                return ESP_ERR_INVALID_RESPONSE;
            }
            job->start_ms = uint32_t(wav_position);
        }
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool cancelled = s_call_audio.load() || s_bt_switching.load() ||
        (ringtone && !s_ringtone_requested.load());
    if (cancelled || !join_worker_locked()) {
        xSemaphoreGive(s_lock);
        fclose(file);
        delete job;
        return cancelled ? ESP_ERR_INVALID_STATE : ESP_FAIL;
    }
    if (ringtone && !s_ringtone_requested.load()) {
        s_state.store(AUDIO_PLAYBACK_STOPPED);
        xSemaphoreGive(s_lock);
        fclose(file);
        delete job;
        return ESP_ERR_INVALID_STATE;
    }
    s_ringtone_playback.store(ringtone);
    s_played_frames.store(0);
    s_played_time_us.store(uint64_t(job->start_ms) * 1000);
    s_duration_ms.store(job->wav.duration());
    s_file_pos.store(0);
    s_file_size.store((uint32_t)size);
    s_state.store(AUDIO_PLAYBACK_PLAYING);
    {
        std::lock_guard<std::mutex> pcm(s_pcm_mutex);
        const esp_err_t route=select_sink_locked();
        if (route!=ESP_OK && (s_output_mode.load()==AUDIO_OUTPUT_USB && !force_speaker_output())) {
            s_state.store(AUDIO_PLAYBACK_ERROR); xSemaphoreGive(s_lock);
            fclose(file); delete job; return route;
        }
    }
    TaskHandle_t handle = nullptr;
    s_wav_seek.store(job->wav.rate ? int32_t(job->start_ms) : -1);
    s_wav_playback.store(job->wav.rate != 0);
    const bool raw_wav = job->wav.rate != 0;
    const BaseType_t created = xTaskCreate(worker_task, "s31_audio", WORKER_STACK_BYTES,
                                           job, WORKER_PRIORITY, &handle);
    if (created != pdPASS) {
        s_wav_playback.store(false);
        s_ringtone_playback.store(false);
        s_state.store(AUDIO_PLAYBACK_ERROR);
        xSemaphoreGive(s_lock);
        fclose(file);
        delete job;
        return ESP_ERR_NO_MEM;
    }
    s_worker = handle;
    if (!ringtone && !raw_wav) queue_duration(path);
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "playing %s (%u bytes, type %d)", path, (unsigned)size, (int)type);
    return ESP_OK;
}

esp_err_t audio_radio_play_file(const char *path)
{
    return play_file(path, false);
}

esp_err_t audio_radio_play_file_at(const char *path, uint32_t position_ms)
{
    if (!position_ms) return play_file(path, false);
    return play_file(path, false, int32_t(std::min<uint32_t>(position_ms, INT32_MAX)));
}

esp_err_t audio_radio_play_default(void)
{
    return audio_radio_play("http://ngcdn001.cnr.cn/live/zgzs/index.m3u8");
}

void audio_radio_force_speaker(bool force)
{
    s_force_speaker.store(force);
}

esp_err_t audio_radio_stop(void)
{
    if (!s_initialized.load()) return ESP_OK;
    ensure_sync();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    pa_set(false); // Mute before stopping PCM/HTTP, not after a potentially slow join.
    const bool stopped = join_worker_locked();
    s_state.store(stopped ? AUDIO_PLAYBACK_STOPPED : AUDIO_PLAYBACK_ERROR);
    xSemaphoreGive(s_lock);
    return stopped ? ESP_OK : ESP_FAIL;
}

esp_err_t audio_radio_pause(void)
{
    if (!s_initialized.load()) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const int state = s_state.load();
    esp_err_t result = ESP_ERR_INVALID_STATE;
    // A ringing call may already own the shared file decoder.
    if (s_ringtone_playback.load()) result = ESP_ERR_INVALID_STATE;
    else if (state == AUDIO_PLAYBACK_PAUSED) result = ESP_OK;
    else if (state == AUDIO_PLAYBACK_PLAYING) {
        if (s_network_player) result = esp_audio_simple_player_pause(s_network_player) == ESP_GMF_ERR_OK ? ESP_OK : ESP_FAIL;
        else if (s_worker) { s_pause.store(true); result = ESP_OK; }
        if (result == ESP_OK) s_state.store(AUDIO_PLAYBACK_PAUSED);
    }
    xSemaphoreGive(s_lock);
    return result;
}

esp_err_t audio_radio_resume(void)
{
    if (!s_initialized.load()) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t result = ESP_ERR_INVALID_STATE;
    if (s_state.load() == AUDIO_PLAYBACK_PAUSED) {
        if (s_speaker_retry.load()) {
            // Mode changes normally take backend before s_lock. Never wait
            // for it in the opposite order.
            std::unique_lock<std::mutex> backend(s_backend_mutex, std::try_to_lock);
            if (backend.owns_lock() && !s_call_audio.load() && !s_call_audio_requested.load()) {
                result = return_playback_to_speaker();
                if (result == ESP_OK) {
                    s_speaker_retry.store(false);
                    s_state.store(AUDIO_PLAYBACK_PLAYING);
                    s_pause.store(false);
                }
            }
        }
        else if (s_usb_loss_pause.load()) {
            std::lock_guard<std::mutex> pcm(s_pcm_mutex);
            result=select_sink_locked(!usb_audio_output_is_connected());
            if (result==ESP_OK) { s_usb_loss_pause.store(false); s_pause.store(false); }
        }
        else if (s_network_player) result = esp_audio_simple_player_resume(s_network_player) == ESP_GMF_ERR_OK ? ESP_OK : ESP_FAIL;
        else if (s_worker) { s_pause.store(false); result = ESP_OK; }
        if (result == ESP_OK) s_state.store(AUDIO_PLAYBACK_PLAYING);
    }
    xSemaphoreGive(s_lock);
    return result;
}

audio_playback_state_t audio_radio_get_state(void)
{
    return (audio_playback_state_t)s_state.load();
}

bool audio_radio_is_playback_ready(void)
{
    return s_initialized.load() && (s_network_active.load()
        ? s_network_write_enabled.load() && s_played_frames.load() > 0 : s_worker != nullptr);
}

esp_err_t audio_radio_get_file_progress(uint32_t *progress_permille)
{
    if (progress_permille == nullptr) return ESP_ERR_INVALID_ARG;
    const uint32_t size = s_file_size.load();
    if (size == 0) {
        *progress_permille = 0;
        return ESP_ERR_NOT_SUPPORTED;
    }
    uint64_t position = s_file_pos.load();
    if (position > size) position = size;
    *progress_permille = (uint32_t)(position * 1000 / size);
    return ESP_OK;
}

esp_err_t audio_radio_get_file_timing(uint32_t *elapsed_ms, uint32_t *duration_ms)
{
    if (elapsed_ms == nullptr || duration_ms == nullptr) return ESP_ERR_INVALID_ARG;
    *elapsed_ms = uint32_t(s_played_time_us.load()/1000);
    *duration_ms = s_duration_ms.load();
    return s_initialized.load() ? ESP_OK : ESP_ERR_NOT_SUPPORTED;
}

esp_err_t audio_radio_set_volume(int volume)
{
    if (volume < 0 || volume > 100) return ESP_ERR_INVALID_ARG;
#if CONFIG_MYPAPER_S31_CELLULAR
    if (pins::phone::call_volume() >= 0) return pins::phone::set_call_volume(volume);
#endif
    load_settings();
    const bool usb=!force_speaker_output() && (s_active_usb.load() ||
        (!s_initialized.load() && s_output_mode.load()==AUDIO_OUTPUT_USB));
    if (usb) {
        s_usb_volume.store(volume);
        usb_audio_output_set_volume(uint8_t(volume));
    } else s_volume.store(volume);
    save_u8(usb ? NVS_USB_VOLUME_KEY : NVS_SPK_VOLUME_KEY, (uint8_t)volume);
    ESP_LOGI(TAG, "%s volume %d", usb ? "USB" : "speaker", volume);
    return ESP_OK;
}

int audio_radio_get_volume(void)
{
#if CONFIG_MYPAPER_S31_CELLULAR
    const int call_volume = pins::phone::call_volume();
    if (call_volume >= 0) return call_volume;
#endif
    load_settings();
    return !force_speaker_output() && (s_active_usb.load() ||
        (!s_initialized.load() && s_output_mode.load()==AUDIO_OUTPUT_USB)) ? s_usb_volume.load() : s_volume.load();
}

esp_err_t audio_radio_set_output_mode(audio_output_mode_t mode)
{
    if (mode < AUDIO_OUTPUT_SPEAKER || mode > AUDIO_OUTPUT_AUTO) {
        return ESP_ERR_INVALID_ARG;
    }
    load_settings();
    ensure_sync();
    xSemaphoreTake(s_lock,portMAX_DELAY);
    const int previous=s_output_mode.exchange(mode);
    if (mode!=AUDIO_OUTPUT_SPEAKER) {
        (void)ensure_usb_host();
        if (mode==AUDIO_OUTPUT_USB && s_initialized.load())
            usb_audio_output_wait_connected(1500);
    }
    esp_err_t ret=ESP_OK;
    if (s_initialized.load() && (s_worker || s_network_active.load())) {
        std::lock_guard<std::mutex> pcm(s_pcm_mutex);
        ret=select_sink_locked();
        if (ret!=ESP_OK) { s_output_mode.store(previous); (void)select_sink_locked(); }
        else {
            // A newer explicit USB selection wins over a delayed BT link.
            if (mode==AUDIO_OUTPUT_USB) s_tx_pending.store(false);
            if (s_usb_loss_pause.exchange(false)) {
                s_pause.store(false);
                s_state.store(AUDIO_PLAYBACK_PLAYING);
            }
        }
    }
    if (s_output_mode.load()==AUDIO_OUTPUT_SPEAKER) {
        finish_usb_host();
    }
    xSemaphoreGive(s_lock);
    if (ret==ESP_OK) save_u8(NVS_MODE_KEY, (uint8_t)mode);
    return ret;
}

audio_output_mode_t audio_radio_get_output_mode(void)
{
    load_settings();
    return (audio_output_mode_t)s_output_mode.load();
}

const char *audio_radio_get_output_mode_name(void)
{
    switch (audio_radio_get_output_mode()) {
        case AUDIO_OUTPUT_USB: return "USB";
        case AUDIO_OUTPUT_AUTO: return "AUTO";
        case AUDIO_OUTPUT_SPEAKER:
        default: return bluetooth_audio_headphones_connected() ? "BT" : "SPK";
    }
}

const char *audio_radio_get_active_output_name(void)
{
    if (s_active_usb.load()) return "USB";
    return bluetooth_audio_headphones_connected() ? "BT" : "SPK";
}

bool audio_radio_usb_connected(void)
{
    return usb_audio_output_is_connected();
}

void audio_radio_service_output(void)
{
    // Enumerate on the music/radio page, including before the first track. A
    // charger connected at entry prevents OTG; retry only while USB/AUTO is set.
    ensure_sync();
    if (xSemaphoreTake(s_lock,0)!=pdTRUE) return;
    const uint32_t now=uint32_t(esp_timer_get_time()/1000);
    if (!force_speaker_output() && s_output_mode.load()!=AUDIO_OUTPUT_SPEAKER &&
        (s_usb_retry_ms.load()==0 || now-s_usb_retry_ms.load()>=5000))
        (void)ensure_usb_host();
    if (s_initialized.load()) {
        const bool connected=usb_audio_output_is_connected();
        if (s_active_usb.load() && !connected && s_state.load()==AUDIO_PLAYBACK_PLAYING) {
            s_usb_loss_pause.store(true); s_pause.store(true);
            s_state.store(AUDIO_PLAYBACK_PAUSED);
            pa_set(false);
            ESP_LOGI(TAG,"USB unplugged: playback paused");
        }
        if (connected && !force_speaker_output() && s_output_mode.load()!=AUDIO_OUTPUT_SPEAKER) {
            std::lock_guard<std::mutex> pcm(s_pcm_mutex);
            // Driver disconnect may occur before the PCM sink sees it.
            if (s_usb_loss_pause.load()) s_usb_streaming=false;
            if (select_sink_locked()==ESP_OK && s_usb_loss_pause.exchange(false)) {
                s_pause.store(false); s_state.store(AUDIO_PLAYBACK_PLAYING);
            }
        }
    }
    xSemaphoreGive(s_lock);
}

esp_err_t audio_radio_record_wav(const char *, uint32_t)
{
    return ESP_ERR_NOT_SUPPORTED;
}

static void deinitialize_audio(bool use_usb)
{
    if (!s_initialized.exchange(false)) {
        if (use_usb) finish_usb_host();
        return;
    }
    ensure_sync();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!join_worker_locked()) {
        // Keep the sink alive if the network tasks could not be joined safely.
        s_initialized.store(true);
        s_state.store(AUDIO_PLAYBACK_ERROR);
        pa_set(false);
        xSemaphoreGive(s_lock);
        return;
    }
    s_tx_pending.store(false);
    s_state.store(AUDIO_PLAYBACK_IDLE);
    pa_set(false);
    xSemaphoreGive(s_lock);

    if (s_bt_running.load()) {
        if (xSemaphoreTake(s_bt_done, pdMS_TO_TICKS(BT_INIT_TIMEOUT_MS)) != pdTRUE) {
            ESP_LOGW(TAG, "BT init task still running during deinit");
            s_initialized.store(true);
            return;
        }
    }
    s_bt_ready.store(false);
    sink_deinit();
    { std::lock_guard<std::mutex> pcm(s_pcm_mutex);
      usb_audio_output_stop(); s_usb_streaming=false; s_active_usb.store(false);
      s_source_pcm_bits=16; s_source_rate=0;
      heap_caps_free(s_pcm_workspace); s_pcm_workspace=nullptr; }
    if (use_usb) finish_usb_host();
    ESP_LOGI(TAG, "deinitialized");
}

void audio_radio_deinit(void)
{
    std::lock_guard<std::mutex> backend(s_backend_mutex);
    deinitialize_audio(true);
}

void *audio_radio_get_player(void)
{
    return s_network_player;
}

}  // extern "C"

namespace {
bool valid_bt_address(std::string_view address)
{
    return address.size() == 12 && std::all_of(address.begin(), address.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f');
    });
}

enum class BtLinkEvent { None, Connected, Disconnected };
constexpr std::string_view reconnect_name_prefix = "RECONNECT DEVICE NAME";
constexpr std::string_view connected_name_prefix = "CONNECTED DEVICE NAME";

std::string_view reported_peer_name(std::string_view line)
{
    if (line.starts_with(reconnect_name_prefix)) line.remove_prefix(reconnect_name_prefix.size());
    else if (line.starts_with(connected_name_prefix)) line.remove_prefix(connected_name_prefix.size());
    else if (line.starts_with("CONNECT SUCCESS:") || line.starts_with("CONNECT SUCCESS=") ||
             line.starts_with("CONNECTED:") || line.starts_with("A2DP CONNECTED:"))
        line.remove_prefix(line.find_first_of(":=")+1);
    else return {};
    const auto first = line.find_first_not_of(" :=\t");
    if (first == std::string_view::npos) return {};
    line.remove_prefix(first);
    size_t length = std::min(line.size(), sizeof(s_bt_peer_name) - 1);
    while (length && length < line.size() && (static_cast<unsigned char>(line[length]) & 0xc0) == 0x80) --length;
    return line.substr(0, length);
}

// An address sometimes arrives instead of a name. Match it to the exact
// device, never assume that the most recent headset is the current one.
std::string_view peer_address(std::string_view value, char (&address)[13])
{
    size_t n=0;
    for (char c : value) {
        if (c==':' || c=='-') continue;
        if (n==12) return {};
        address[n++]=(c>='a' && c<='f') ? char(c-'a'+'A') : c;
    }
    address[n]=0;
    return valid_bt_address({address,n}) ? std::string_view(address,n) : std::string_view{};
}

void publish_bt_link(bool connected, std::string_view reported_name = {})
{
    char address[13]{}, resolved[64]{};
    const auto id = peer_address(reported_name,address);
    if (connected && !id.empty() && s_bt_mode.load()==BLUETOOTH_AUDIO_TRANSMIT) {
        bluetooth_audio_device_t saved[4]{};
        const size_t count = bluetooth_audio_recent(saved,4);
        for (size_t i=0;i<count;++i) {
            char key[13]{};
            if (peer_address(saved[i].address,key)==id && saved[i].name[0]) {
                snprintf(resolved,sizeof(resolved),"%s",saved[i].name);
                break;
            }
        }
    }
    std::lock_guard<std::mutex> lock(s_bt_devices_mutex);
    const bool was_connected = s_bt_connected.load();
    std::string_view name;
    if (connected) {
        if (!id.empty()) {
            for (size_t i=0;i<s_bt_device_count;++i) {
                char key[13]{};
                if (peer_address(s_bt_devices[i].address,key)==id && s_bt_devices[i].name[0]) {
                    name=s_bt_devices[i].name;
                    break;
                }
            }
            if (name.empty()) name=resolved;
            if (name.empty()) name=s_bt_pending_name;
            if (name.empty()) name=reported_name;
        }
        else if (!reported_name.empty()) name = reported_name;
        else if (s_bt_pending_name[0]) name = s_bt_pending_name;
        else if (was_connected) name = s_bt_peer_name;
    }
    const bool name_changed = name != s_bt_peer_name;
    if (name_changed) {
        if (name.empty()) s_bt_peer_name[0] = '\0';
        else snprintf(s_bt_peer_name, sizeof(s_bt_peer_name), "%.*s", int(name.size()), name.data());
    }
    s_bt_pending_name[0] = '\0';
    s_bt_connected.store(connected);
    if (name_changed || was_connected != connected) s_bt_link_revision.fetch_add(1);
    if (was_connected != connected) {
        ESP_LOGI(TAG, "BT link: mode=%d connected=%d", int(s_bt_mode.load()), connected);
    }
}

BtLinkEvent bt_link_event(std::string_view line)
{
    if (line.starts_with("AT+BT:") || line.starts_with("AT+LOCAL_NAME=") ||
        line.starts_with("AT+SHORTCUT=")) return BtLinkEvent::None;
    if (line.starts_with(reconnect_name_prefix) || line.starts_with(connected_name_prefix)) {
        return BtLinkEvent::Connected;
    }
    if (line == "REMOTE DISCON" || line.find("DISCONNECT") != std::string_view::npos ||
        line.find("CONNECT TIMEOUT") != std::string_view::npos ||
        line.find("CONNECT FAIL") != std::string_view::npos) return BtLinkEvent::Disconnected;
    if (line.find("CONNECT SUCCESS") != std::string_view::npos || line == "CONNECTED" ||
        line.starts_with("CONNECTED:") || line.starts_with("CONNECTED DEVICE") ||
        line == "A2DP CONNECTED" || line.starts_with("A2DP CONNECTED:")) return BtLinkEvent::Connected;
    return BtLinkEvent::None;
}

bool observe_bt_line(std::string_view line)
{
    // A phone can upgrade the module without rebooting the ESP. Wait until
    // the next use to query the rebooted module, never inside the UART parser.
    if (line == "AT+UPDATE=100" && s_bt_mode.load() == BLUETOOTH_AUDIO_RECEIVE) {
        cache_bt_version("");
        ESP_LOGI(TAG, "BH1098G phone update complete, invalidated version cache");
        return false;
    }
    // A2DP can become ready after CONNECT SUCCESS without changing the
    // connected flag or peer name. Recheck the module clock on the next PCM
    // block, also when returning to music after a voice session.
    if (s_bt_mode.load() == BLUETOOTH_AUDIO_TRANSMIT &&
        (line == "A2DP CONNECTED" || line.starts_with("A2DP CONNECTED:") ||
         line == "SETUP SCO" || line == "DISC SCO")) {
        const auto path = line.substr(0, line.find(':'));
        ESP_LOGI(TAG, "BT TX audio path: %.*s, rechecking I2S clock", int(path.size()), path.data());
        s_bt_link_revision.fetch_add(1);
    }
    constexpr std::string_view local_name = "AT+LOCAL_NAME=";
    if (line.starts_with(local_name)) {
        const auto name = line.substr(local_name.size());
        if (!name.empty() && name.size()<sizeof(s_bt_name) && !name.starts_with("AT+SLBN=")) {
            std::lock_guard<std::mutex> lock(s_bt_devices_mutex);
            if (name != s_bt_name) s_bt_link_revision.fetch_add(1);
            snprintf(s_bt_name, sizeof(s_bt_name), "%.*s", int(name.size()), name.data());
        }
        return false;
    }
    constexpr std::string_view device_prefix = "AT+BT:";
    if (!line.starts_with(device_prefix)) {
        const auto event = bt_link_event(line);
        if (event != BtLinkEvent::None) {
            publish_bt_link(event == BtLinkEvent::Connected, reported_peer_name(line));
        } else if (!line.empty() && s_bt_mode.load() == BLUETOOTH_AUDIO_RECEIVE) {
            static int64_t next_log = 0;
            const auto now = esp_timer_get_time();
            if (now >= next_log) {
                next_log = now + 1000000;
                if (std::all_of(line.begin(), line.end(), [](unsigned char c) {
                    return c >= 0x20 && c < 0x7f;
                })) {
                    ESP_LOGI(TAG, "BT receive UART: %.*s", int(std::min<size_t>(line.size(), 64)), line.data());
                } else {
                    ESP_LOGI(TAG, "BT receive UART: %u bytes", unsigned(line.size()));
                }
            }
        }
        return false;
    }
    if (line.size() < device_prefix.size() + 12) return false;
    const auto address = line.substr(device_prefix.size(), 12);
    if (!valid_bt_address(address)) return false;
    std::lock_guard<std::mutex> lock(s_bt_devices_mutex);
    const auto end = s_bt_devices.begin() + s_bt_device_count;
    const auto item = std::find_if(s_bt_devices.begin(), end, [&](const auto &device) {
        return address == device.address;
    });
    if (item == end && end == s_bt_devices.end()) return true;
    const auto name = line.substr(device_prefix.size() + address.size(), sizeof(item->name) - 1);
    if (item != end && name == item->name) return true;
    if (item == end) ++s_bt_device_count;
    snprintf(item->address, sizeof(item->address), "%.*s", int(address.size()), address.data());
    snprintf(item->name, sizeof(item->name), "%.*s", int(name.size()), name.data());
    s_bt_scan_revision.fetch_add(1);
    return true;
}

struct BtScanReply {
    size_t bytes = 0;
    bool started = false;
};

// The audio backend lock gives the UART a single reader during mode changes,
// discovery, pairing and asynchronous connection notifications.
esp_err_t read_bt_events(const char *expected, uint32_t timeout_ms, bool interrupt_for_call = false,
                         BtScanReply *scan = nullptr, bluetooth_audio_probe_t *probe = nullptr,
                         unsigned *spp_echoes = nullptr)
{
    unsigned match = 0;
    const auto started_at = esp_timer_get_time();
    const auto deadline = started_at + int64_t(timeout_ms) * 1000;
    do {
        if (interrupt_for_call && s_call_audio_requested.load()) return ESP_ERR_INVALID_STATE;
        uint8_t bytes[128];
        const int size = uart_read_bytes(UART_NUM_1, bytes, sizeof(bytes),
                                         timeout_ms ? pdMS_TO_TICKS(20) : 0);
        if (size < 0) return ESP_FAIL;
        if (scan) scan->bytes += size;
        if (spp_echoes) {
            // Count the exact binary query only. Preserve ordinary UART link events.
            for (int i = 0; i < size; ++i) {
                if (bytes[i] == 1) match = 1;
                else if (match && !bytes[i]) {
                    if (++match == 4) { ++*spp_echoes; match = 0; }
                } else match = 0;
            }
        }
        esp_err_t result = ESP_ERR_NOT_FINISHED;
        for (int i = 0; i < size; ++i) {
            const char c = char(bytes[i]);
            if (c != '\r' && c != '\n') {
                if (s_bt_line_size < sizeof(s_bt_line) - 1) s_bt_line[s_bt_line_size++] = c;
                else s_bt_line_overflow = true;
                continue;
            }
            if (!s_bt_line_overflow && s_bt_line_size) {
                std::string_view line(s_bt_line, s_bt_line_size);
                const auto first = line.find_first_not_of(" \t");
                const auto last = line.find_last_not_of(" \t");
                line = first == std::string_view::npos ? std::string_view{} : line.substr(first, last - first + 1);
                constexpr std::string_view version_prefix = "AT+GVER=";
                if (probe && line.starts_with(version_prefix)) {
                    const auto version = line.substr(version_prefix.size());
                    if (version.size() >= 2 && version.size() < sizeof(probe->version) &&
                        version.front() == 'V' &&
                        version.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.-_+") ==
                            std::string_view::npos) {
                        snprintf(probe->version, sizeof(probe->version), "%.*s", int(version.size()), version.data());
                        result = ESP_OK;
                    }
                    s_bt_line_size = 0;
                    continue;
                }
                // The name of an attempted reconnect alone does not confirm a link.
                if (scan && line.starts_with(reconnect_name_prefix) && !s_bt_connected.load()) {
                    const auto name = reported_peer_name(line);
                    if (!name.empty()) {
                        std::lock_guard<std::mutex> lock(s_bt_devices_mutex);
                        snprintf(s_bt_pending_name,sizeof(s_bt_pending_name),"%.*s",int(name.size()),name.data());
                    }
                    s_bt_line_size = 0;
                    continue;
                }
                const bool device = observe_bt_line(line);
                if (scan && !scan->started &&
                    (device || line.find("INQUIRING START") != std::string_view::npos)) {
                    scan->started = true;
                    ESP_LOGI(TAG, "BT scan started: reply=%s", device ? "device" : "inquiry");
                }
                if (expected && std::string_view(expected) == "AT+SHORTCUT=OK" &&
                    (line == "AT+SHORTCUT=ERR" || line == "AT+SHORTCUT=DISCONNECTED")) {
                    if (line == "AT+SHORTCUT=DISCONNECTED") publish_bt_link(false);
                    result = ESP_FAIL;
                } else if (expected && std::string_view(expected)=="AT+LOCAL_NAME=" && line.starts_with(expected)) {
                    const auto value=line.substr(strlen(expected));
                    if (!value.empty() && value.size()<sizeof(s_bt_name) && !value.starts_with("AT+SLBN="))
                        result=ESP_OK;
                } else if (expected && (line == expected ||
                    (scan && !device && line.find(expected) != std::string_view::npos) ||
                    (std::string_view(expected) == "CONNECT SUCCESS" && bt_link_event(line) == BtLinkEvent::Connected))) result = ESP_OK;
                else if (expected && (line == "ERROR" || line == "AT ERROR" || line == "CONNECT FAIL")) result = ESP_FAIL;
                else if (expected && line == "CONNECT TIMEOUT") result = ESP_ERR_TIMEOUT;
            }
            s_bt_line_size = 0;
            s_bt_line_overflow = false;
        }
        // A successful automatic connection can end inquiry without INQ COMPLETE.
        // Process the whole UART batch first, including a possible disconnect.
        if (scan && s_bt_connected.load()) return ESP_OK;
        if (result != ESP_ERR_NOT_FINISHED) return result;
        if (scan && !scan->started && esp_timer_get_time() - started_at >= 3000000) {
            return scan->bytes ? ESP_ERR_NOT_FINISHED : ESP_ERR_TIMEOUT;
        }
    } while (timeout_ms && esp_timer_get_time() < deadline);
    return expected ? ESP_ERR_TIMEOUT : ESP_OK;
}

esp_err_t request_bt_mode(bluetooth_audio_mode_t mode, bool interrupt_for_call = false, uint32_t timeout_ms = 1600)
{
    if (mode == BLUETOOTH_KEYBOARD_MIC) {
        if (!uart_send("AT+MODE=5\r\n")) return ESP_FAIL;
        return read_bt_events("SET MODE 5", 2000, interrupt_for_call);
    }
    if (mode < BLUETOOTH_AUDIO_LOCAL || mode > BLUETOOTH_AUDIO_RECEIVE) return ESP_ERR_INVALID_ARG;
    const char *prepare[] = {"AT+RX=2\r\n", "AT+TX=1\r\n", "AT+RX=1\r\n"};
    const char *commands[] = {"AT+MODE=1\r\n", "AT+MODE=2\r\n", "AT+MODE=3\r\n"};
    const char *replies[] = {"SET MODE 1", "SET MODE 2", "SET MODE 3"};
    const int index = int(mode) - 1;
    if (!uart_send(prepare[index])) return ESP_FAIL;
    if (interrupt_for_call) {
        const auto ready_at = esp_timer_get_time() + 700000;
        while (esp_timer_get_time() < ready_at) {
            if (s_call_audio_requested.load()) return ESP_ERR_INVALID_STATE;
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    } else {
        vTaskDelay(pdMS_TO_TICKS(700));
    }
    if (mode == BLUETOOTH_AUDIO_LOCAL && s_bt_mode.load() == BLUETOOTH_AUDIO_TRANSMIT &&
        !interrupt_for_call) {
        // As on cold startup, SET MODE 1 alone does not prove the module
        // selected the local I2S input. Repeat RX=2 once on a silent UART.
        if (!uart_log_reply(150)) {
            ESP_LOGI(TAG, "BT -> speaker: retry local I2S input");
            if (!uart_send(prepare[index])) return ESP_FAIL;
            vTaskDelay(pdMS_TO_TICKS(700));
            (void)uart_log_reply(150);
        }
    }
    if (!uart_send(commands[index])) return ESP_FAIL;
    return read_bt_events(replies[index], timeout_ms, interrupt_for_call);
}

enum class SampleReply { Unknown, Rejected, Ok, Echo, TxFailed };

SampleReply probe_sample_command(uint32_t target, uint32_t &measured, bool crlf, bool switching = false)
{
    char cmd[32];
    snprintf(cmd, sizeof(cmd), "AT+SAMPLE=%u%s", unsigned(target), crlf ? "\r\n" : "\r");
    uart_flush_input(UART_NUM_1);
    const bool sent = uart_send(cmd);
    vTaskDelay(pdMS_TO_TICKS(switching ? 100 : 300));
    char buffer[128]{};
    const int size = uart_read_bytes(UART_NUM_1, buffer, sizeof(buffer)-1, pdMS_TO_TICKS(50));
    const std::string_view reply(buffer, size > 0 ? size : 0);
    if (!reply.empty()) ESP_LOGI(TAG, "BH1098G sample RX: %s", buffer);
    // The protocol does not specify a positive reply. Keep UART status
    // separate from the physical clock, especially when already at 16 kHz.
    auto status = SampleReply::Unknown;
    if (!sent) status = SampleReply::TxFailed;
    else if (reply.find("ERROR") != std::string_view::npos) status = SampleReply::Rejected;
    else if (reply.starts_with(std::string_view(cmd).substr(0, strlen(cmd) - (crlf ? 2 : 1)))) status = SampleReply::Echo;
    else if (reply.find("OK") != std::string_view::npos) status = SampleReply::Ok;
    measure_master_rate(&measured, switching);
    ESP_LOGI(TAG, "BH1098G sample test: target=%u ending=%s reply=%s measured=%u clock_match=%d",
             unsigned(target), crlf ? "CRLF" : "CR",
             status == SampleReply::Rejected ? "ERROR" : status == SampleReply::Ok ? "OK" :
             status == SampleReply::Echo ? "ECHO" :
             status == SampleReply::TxFailed ? "TX_FAILED" : "UNKNOWN",
             unsigned(measured), int(probe_matches(measured, target)));
    return status;
}

constexpr uint32_t playback_clock(uint32_t source)
{
    switch (source) {
    case 22050: case 44100: case 88200: return 44100;
    case 24000: case 32000: case 48000: case 96000: return 48000;
    default: return DEFAULT_OUTPUT_RATE;
    }
}

// Called only by the PCM owner or with playback quiescent. The module is
// I2S master; the ESP slave keeps its existing slots and DMA allocation.
bool set_local_clock(uint32_t target)
{
    uint32_t measured = 0;
    s_clock_uncertain = true;
    // Early firmware has no SAMPLE command, including SAMPLE=16000.
    if (s_local_sample_supported) {
        const auto reply = probe_sample_command(target, measured, false, true);
        if (target != DEFAULT_OUTPUT_RATE &&
            (reply == SampleReply::Rejected || reply == SampleReply::TxFailed)) return false;
    } else {
        if (target != DEFAULT_OUTPUT_RATE) return false;
        measure_master_rate(&measured, true);
    }
    if (!probe_matches(measured, target)) return false;
    s_output_rate.store(target);
    s_clock_uncertain = false;
    return true;
}

bool restore_local_clock()
{
    if (!s_local_slave || (!s_clock_uncertain && s_output_rate.load() == DEFAULT_OUTPUT_RATE)) return true;
    pa_set(false);
    if (set_local_clock(DEFAULT_OUTPUT_RATE)) return true;
    ESP_LOGE(TAG, "BH1098G could not verify 16 kHz restore");
    return false;
}

// SAMPLE is documented for mode 1 only. In mode 2 follow the negotiated
// I2S clock. Do not send a mode-1 command or restart TX on every song.
bool adapt_transmit_locked(uint32_t source)
{
    if (!s_bt_connected.load() || !s_tx || !s_rx) return false;
    auto revision = s_bt_link_revision.load();
    if (revision == s_tx_clock_revision && !s_clock_uncertain) return true;
    s_clock_uncertain = true;
    uint32_t measured = 0;
    auto actual = measure_master_rate(&measured, true);
    // CONNECT SUCCESS and A2DP readiness can arrive in separate UART batches
    // during the same measurement. Discard a window spanning a route change.
    if (revision != s_bt_link_revision.load() && s_bt_connected.load() &&
        !s_stop.load() && !s_call_audio_requested.load()) {
        revision = s_bt_link_revision.load();
        actual = measure_master_rate(&measured, true);
    }
    if (!s_bt_connected.load() || revision != s_bt_link_revision.load() ||
        (!s_slave_high_rate && actual > DEFAULT_OUTPUT_RATE) ||
        (actual != DEFAULT_OUTPUT_RATE && actual != 44100 && actual != 48000) ||
        !probe_matches(measured, actual)) {
        ESP_LOGE(TAG, "BT TX clock unconfirmed: measured=%u; PCM stopped", unsigned(measured));
        return false;
    }
    s_output_rate.store(actual);
    s_active_rate.store(actual);
    s_tx_clock_revision = revision;
    s_clock_uncertain = false;
    ESP_LOGI(TAG, "BT TX PCM: source=%u measured=%u output=%u",
             unsigned(source), unsigned(measured), unsigned(actual));
    return !s_stop.load() && !s_call_audio_requested.load();
}

bool adapt_playback_locked(uint32_t source)
{
    if (!source) return false;
    const bool first_block = s_source_rate == 0;
    s_source_rate = source;
    if (s_active_usb.load()) {
        if (s_usb_streaming && s_usb_preferred_rate==source &&
            s_usb_preferred_bits==s_source_pcm_bits) return true;
        if (!usb_audio_output_is_connected()) return false;
        return select_sink_locked()==ESP_OK && s_usb_streaming;
    }
    if (s_stop.load() || s_call_audio.load()) return false;
    if (first_block) {
        // A failed clock change suppresses retries within this track only.
        // A transient failure must not pin subsequent tracks to 16 kHz.
        ESP_LOGI(TAG, "PCM route: mode=%d connected=%d tx_slave=%d local_slave=%d source=%u current=%u prior_rejects=0x%x",
                 int(s_bt_mode.load()), int(s_bt_connected.load()), int(s_transmit_slave),
                 int(s_local_slave), unsigned(source), unsigned(s_output_rate.load()), s_rejected_rates);
        s_rejected_rates = 0;
    }
    if (s_transmit_slave && s_bt_mode.load()==BLUETOOTH_AUDIO_TRANSMIT)
        return adapt_transmit_locked(source);
    if (!s_local_slave || s_bt_mode.load()!=BLUETOOTH_AUDIO_LOCAL) {
        ESP_LOGE(TAG, "PCM has no matching BH1098G slave route, stopping playback");
        return false;
    }
    const bool adaptive = s_local_sample_supported && s_slave_high_rate && !s_ringtone_playback.load();
    const uint32_t standard = adaptive ? playback_clock(source) : DEFAULT_OUTPUT_RATE;
    const bool native = adaptive && s_native_96 && (source == 88200 || source == 96000);
    uint32_t target = native ? source : standard;
    // Reject a failed rate for this track only. Try the verified half-rate
    // converter before falling back to 16 kHz. Keep PA muted across retries.
    while (s_clock_uncertain || target != s_output_rate.load()) {
        const unsigned bit = target == 96000 ? 8u : target == 88200 ? 4u :
                             target == 48000 ? 2u : target == 44100 ? 1u : 0u;
        if (!(s_rejected_rates & bit)) {
            pa_set(false);
            s_pending_unmute = true;
            if (set_local_clock(target)) break;
            if (!bit) {
                ESP_LOGE(TAG, "BH1098G unknown clock, stopping PCM");
                return false;
            }
            s_rejected_rates |= bit;
            ESP_LOGW(TAG, "BH1098G %u Hz unconfirmed, trying %u Hz", unsigned(target),
                     unsigned(target > 48000 ? standard : DEFAULT_OUTPUT_RATE));
        }
        target = target > 48000 ? standard : DEFAULT_OUTPUT_RATE;
    }
    s_active_rate.store(s_output_rate.load());
    if (s_stop.load() || s_call_audio_requested.load()) return false;
    if (s_pending_unmute && s_state.load() == AUDIO_PLAYBACK_PLAYING && !s_pause.load()) {
        ESP_LOGI(TAG, "adaptive PCM: source=%u output=%u DMA=%u ms", unsigned(source),
                 unsigned(s_active_rate.load()), unsigned(s_codec_dma_frames.load()*1000/s_active_rate.load()));
        if (!pa_set(true) && !pa_set(true)) {
            ESP_LOGE(TAG, "speaker PA enable failed, stopping PCM");
            return false;
        }
        s_pending_unmute = false;
        uint8_t pins0 = 0;
        const bool read = m5::In_I2C.readRegister(pins::io_address, 0, &pins0, 1, 100000);
        ESP_LOGI(TAG, "speaker pins: read=%d PA=%d modem_route=%d elapsed=%llu ms",
                 int(read), int((pins0 & PCA_PA_MASK)!=0), int((pins0 & PCA_CALL_ROUTE_MASK)!=0),
                 (unsigned long long)(s_played_time_us.load()/1000));
    }
    return true;
}

esp_err_t query_bt_version(bluetooth_audio_probe_t &report, uint32_t timeout_ms, bool refresh)
{
    if (!refresh && bluetooth_audio_cached_version(report.version, sizeof(report.version))) return ESP_OK;
    report.version[0] = 0;
    if (s_bt_mode.load() == BLUETOOTH_AUDIO_LOCAL) {
        uart_flush_input(UART_NUM_1);
        s_bt_line_size = 0;
        s_bt_line_overflow = false;
    }
    if (!uart_send("AT+GVER=1\r\n")) return ESP_FAIL;
    const auto result = read_bt_events("AT+GVER=", timeout_ms, true, nullptr, &report);
    if (result != ESP_OK) return result;
    if (!bt_version_at_least(report.version, 0, 0)) return ESP_ERR_INVALID_VERSION;
    cache_bt_version(report.version);
    return ESP_OK;
}

esp_err_t probe_local_audio(uint32_t rate, bluetooth_audio_probe_t &report)
{
    const auto version = query_bt_version(report, 1000, rate == 0);
    ESP_LOGI(TAG, "BH1098G firmware: %s", report.version[0] ? report.version : "unknown");
    if (!rate || version != ESP_OK) return version;
    if (!bt_can_set_sample(report.version)) return ESP_ERR_INVALID_VERSION;
    if (s_call_audio_requested.load()) return ESP_ERR_INVALID_STATE;
    const auto mode = request_bt_mode(BLUETOOTH_AUDIO_LOCAL, true);
    if (mode != ESP_OK) return mode;
    // Never supply BCLK/WS while testing a module that can change its own clock.
    auto err = create_i2s(CODEC_DMA_FALLBACK_DESC_NUM, CODEC_DMA_FALLBACK_FRAME_NUM,
                          true, rate > MAX_SLAVE_RATE);
    if (err != ESP_OK) return err;
    measure_master_rate(&report.baseline_hz);
    if (s_call_audio_requested.load()) return ESP_ERR_INVALID_STATE;
    if (!probe_matches(report.baseline_hz, DEFAULT_OUTPUT_RATE)) {
        // A previous interrupted test may have left the module at a high rate.
        // Recover the standard clock before allowing another test.
        if (!probe_matches(report.baseline_hz, 44100) && !probe_matches(report.baseline_hz, 48000) &&
            !probe_matches(report.baseline_hz, 88200) && !probe_matches(report.baseline_hz, 96000))
            return ESP_ERR_INVALID_RESPONSE;
        probe_sample_command(DEFAULT_OUTPUT_RATE, report.restored_hz, true);
        if (!probe_matches(report.restored_hz, DEFAULT_OUTPUT_RATE)) {
            report.restore_required = true;
            return ESP_ERR_INVALID_RESPONSE;
        }
        if (s_call_audio_requested.load()) return ESP_ERR_INVALID_STATE;
    }

    // No early returns after changing the clock. Even a failed UART write
    // could have reached the module, so restore and verify the normal rate.
    report.restore_required = true;
    auto reply = probe_sample_command(rate, report.measured_hz, false);
    const bool retry = reply == SampleReply::Rejected &&
        probe_matches(report.measured_hz, DEFAULT_OUTPUT_RATE) && !s_call_audio_requested.load();
    if (retry) reply = probe_sample_command(rate, report.measured_hz, true);
    const bool matched = reply != SampleReply::Rejected && reply != SampleReply::TxFailed &&
                         probe_matches(report.measured_hz, rate);
    if (reply == SampleReply::Rejected && probe_matches(report.measured_hz, DEFAULT_OUTPUT_RATE)) {
        // Both the rejection and the measured baseline indicate no switch.
        // Recheck instead of sending another unsupported command.
        measure_master_rate(&report.restored_hz);
    } else {
        probe_sample_command(DEFAULT_OUTPUT_RATE, report.restored_hz, retry);
    }
    if (!probe_matches(report.restored_hz, DEFAULT_OUTPUT_RATE)) {
        ESP_LOGW(TAG, "BH1098G restoring 16 kHz via local mode reset");
        (void)request_bt_mode(BLUETOOTH_AUDIO_LOCAL, true);
        probe_sample_command(DEFAULT_OUTPUT_RATE, report.restored_hz, !retry);
    }
    ESP_LOGI(TAG, "BH1098G final clock: measured=%u", unsigned(report.restored_hz));
    report.restore_required = !probe_matches(report.restored_hz, DEFAULT_OUTPUT_RATE);
    if (report.restore_required) return ESP_ERR_INVALID_RESPONSE;
    if (reply == SampleReply::TxFailed) return ESP_FAIL;
    if (reply == SampleReply::Rejected) return ESP_ERR_NOT_SUPPORTED;
    return matched ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

// Caller holds backend and s_lock. Stop only at a PCM block boundary:
// the decoder, file offset, playback counters and pause state stay alive.
esp_err_t return_playback_to_speaker()
{
    std::unique_lock<std::mutex> pcm(s_pcm_mutex, std::defer_lock);
    const auto deadline = esp_timer_get_time() + 1200000;
    while (!pcm.try_lock()) {
        if (esp_timer_get_time() >= deadline) return ESP_ERR_TIMEOUT;
        vTaskDelay(1);
    }
    if (s_call_audio_requested.load() || !s_uart_installed) return ESP_ERR_INVALID_STATE;
    const auto elapsed = s_played_time_us.load();
    const bool usb = s_active_usb.load();
    if (!pa_set(false)) return ESP_FAIL;
    s_tx_pending.store(false);
    // Stop DMA while the old master clock is still running. Do not leave
    // the TX peripheral driving the module across a mode change.
    s_bt_ready.store(false);
    destroy_i2s();
    s_transmit_slave = false;
    s_local_slave = false;
    s_pending_unmute = false;
    esp_err_t result = ESP_FAIL;
    for (unsigned attempt=1; attempt<=2; ++attempt) {
        if (s_call_audio_requested.load()) break;
        uart_flush_input(UART_NUM_1);
        s_bt_line_size = 0;
        s_bt_line_overflow = false;
        result = request_bt_mode(BLUETOOTH_AUDIO_LOCAL);
        ESP_LOGI(TAG, "BT -> speaker: attempt=%u mode_ack=%s", attempt, esp_err_to_name(result));
        if (result != ESP_OK) continue;
        s_bt_mode.store(BLUETOOTH_AUDIO_LOCAL);
        publish_bt_link(false);
        s_local_return_pending.store(true);
        result = ESP_FAIL;
        {
            std::lock_guard<std::mutex> route(s_pa_mutex);
            if (!restore_speaker_locked()) continue;
        }
        if (configure_sink_clock()) { result=ESP_OK; break; }
        destroy_i2s();
    }
    if (result != ESP_OK) {
        // Keep the open file, decoder and timeline for an explicit resume.
        if (!usb && s_worker && !s_stop.load()) {
            s_speaker_retry.store(true);
            s_pause.store(true);
            s_state.store(AUDIO_PLAYBACK_PAUSED);
        }
        ESP_LOGE(TAG, "BT -> speaker: recovery failed at %llu ms, retry=%d",
                 (unsigned long long)(elapsed/1000), int(s_speaker_retry.load()));
        return result;
    }
    s_bt_ready.store(true);
    s_speaker_retry.store(false);
    if (!usb) {
        s_active_rate.store(s_output_rate.load());
        // Only the first real PCM block may enable PA (also after resume).
        s_pending_unmute = true;
    }
    ESP_LOGI(TAG, "BT -> speaker: playback preserved at %llu ms, paused=%d USB=%d",
             (unsigned long long)(elapsed/1000), int(s_pause.load()), int(usb));
    return ESP_OK;
}

// Same lock order as the reverse handoff. Never join the decoder here.
esp_err_t begin_playback_to_bt()
{
    std::unique_lock<std::mutex> pcm(s_pcm_mutex, std::defer_lock);
    const auto deadline = esp_timer_get_time() + 1200000;
    while (!pcm.try_lock()) {
        if (esp_timer_get_time() >= deadline) return ESP_ERR_TIMEOUT;
        vTaskDelay(1);
    }
    if (s_call_audio_requested.load() || !s_uart_installed) return ESP_ERR_INVALID_STATE;
    if (!pa_set(false)) return ESP_FAIL;
    s_bt_ready.store(false);
    destroy_i2s();
    s_local_slave = s_transmit_slave = s_pending_unmute = false;
    uart_flush_input(UART_NUM_1);
    s_bt_line_size = 0;
    s_bt_line_overflow = false;
    publish_bt_link(false);
    const auto result = request_bt_mode(BLUETOOTH_AUDIO_TRANSMIT);
    if (result != ESP_OK) {
        pcm.unlock();
        (void)return_playback_to_speaker();
        return result;
    }
    s_bt_mode.store(BLUETOOTH_AUDIO_TRANSMIT);
    s_local_return_pending.store(false);
    s_speaker_retry.store(false);
    s_tx_pending.store(true);
    ESP_LOGI(TAG, "output -> BT: waiting for link at %llu ms, paused=%d USB=%d",
             (unsigned long long)(s_played_time_us.load()/1000), int(s_pause.load()), int(s_active_usb.load()));
    return ESP_OK;
}

// Called after the UART link event with backend, player and PCM locked.
bool finish_playback_to_bt()
{
    if (!s_bt_connected.load() || s_bt_mode.load()!=BLUETOOTH_AUDIO_TRANSMIT ||
        s_call_audio_requested.load() || s_stop.load()) return false;
    if (!s_tx && !configure_sink_clock()) return false;
    if (s_clock_uncertain && !adapt_transmit_locked(s_source_rate)) {
        destroy_i2s();
        return false;
    }
    s_bt_ready.store(true);
    if (s_tx_pending.load()) {
        const int previous = s_output_mode.load();
        // A new control-center request takes priority over the current USB
        // route. Keep the saved startup preference unchanged.
        if (previous == AUDIO_OUTPUT_USB) s_output_mode.store(AUDIO_OUTPUT_AUTO);
        if (select_sink_locked()!=ESP_OK) {
            s_output_mode.store(previous);
            return false;
        }
        if (s_usb_loss_pause.exchange(false)) {
            s_pause.store(false);
            s_state.store(AUDIO_PLAYBACK_PLAYING);
        }
        s_tx_pending.store(false);
        ESP_LOGI(TAG, "output -> BT: playback preserved at %llu ms, paused=%d",
                 (unsigned long long)(s_played_time_us.load()/1000), int(s_pause.load()));
    }
    return true;
}

esp_err_t change_bt_mode(bluetooth_audio_mode_t mode, bool alert = false)
{
    if (s_bt_firmware_busy.load()) return ESP_ERR_INVALID_STATE;
    std::lock_guard<std::mutex> backend(s_backend_mutex);
    const auto previous = s_bt_mode.load();
    if (mode == previous) return ESP_OK;
    if (s_call_audio.load() || s_call_audio_requested.load() ||
        (!alert && s_bt_alert_restore.load() != BLUETOOTH_AUDIO_LOCAL) ||
        (mode != BLUETOOTH_AUDIO_LOCAL && wifi_setting_airplane_mode())) return ESP_ERR_INVALID_STATE;

    s_bt_switching.store(true);
    if (!alert && previous <= BLUETOOTH_AUDIO_TRANSMIT && mode <= BLUETOOTH_AUDIO_TRANSMIT &&
        s_initialized.load() && s_lock) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        const auto state = s_state.load();
        ESP_LOGI(TAG, "output handoff %d -> %d worker=%d radio=%d state=%d elapsed=%llu ms",
                 int(previous), int(mode),
                 int(s_worker!=nullptr), int(s_network_active.load()), int(state),
                 (unsigned long long)(s_played_time_us.load()/1000));
        if ((s_worker || s_network_active.load()) &&
            (state == AUDIO_PLAYBACK_PLAYING || state == AUDIO_PLAYBACK_PAUSED)) {
            const auto until = esp_timer_get_time() + 2200000;
            while (s_bt_running.load() && esp_timer_get_time() < until) vTaskDelay(1);
            const auto result = s_bt_running.load() ? ESP_ERR_INVALID_STATE :
                (mode == BLUETOOTH_AUDIO_TRANSMIT ? begin_playback_to_bt() : return_playback_to_speaker());
            xSemaphoreGive(s_lock);
            s_bt_switching.store(false);
            return result;
        }
        xSemaphoreGive(s_lock);
    }
    deinitialize_audio(false);
    if (s_initialized.load()) {
        s_bt_switching.store(false);
        return ESP_ERR_INVALID_STATE;
    }
    const bool had_uart = s_uart_installed;
    if (!sink_init()) {
        pa_set(false);
        s_bt_switching.store(false);
        return ESP_FAIL;
    }
    if (!had_uart) vTaskDelay(pdMS_TO_TICKS(BT_BOOT_SETTLE_MS));
    uart_flush_input(UART_NUM_1);
    s_bt_line_size = 0;
    s_bt_line_overflow = false;
    publish_bt_link(false);

    const auto result = request_bt_mode(mode);
    s_local_return_pending.store(result == ESP_OK && mode == BLUETOOTH_AUDIO_LOCAL &&
                                 previous == BLUETOOTH_AUDIO_TRANSMIT);
    if (result == ESP_OK) {
        s_bt_mode.store(mode);
    } else if (request_bt_mode(previous) != ESP_OK) {
        ESP_LOGW(TAG, "BH1098G audio mode rollback unconfirmed");
    }
    if (s_bt_mode.load() == BLUETOOTH_AUDIO_LOCAL) {
        sink_deinit();
        if (s_local_return_pending.load()) {
            std::lock_guard<std::mutex> route(s_pa_mutex);
            // Reassert the BH1098G side of the analog switch with PA muted.
            // On I2C error init will retry before starting any playback.
            if (!s_call_audio.load() && !s_call_audio_requested.load()) {
                const bool restored = restore_speaker_locked();
                ESP_LOGI(TAG, "BT -> speaker: local analog route restored=%d", int(restored));
            }
        }
    } else {
        pa_set(false);
        if (result == ESP_OK && !s_call_audio_requested.load()) {
            uart_send("AT+GLBN=1\r\n");
            (void)read_bt_events("AT+LOCAL_NAME=", 400, true);
        }
    }
    s_bt_switching.store(false);
    ESP_LOGI(TAG, "Bluetooth audio mode=%d requested=%d result=%s",
             int(s_bt_mode.load()), int(mode), esp_err_to_name(result));
    return result;
}

void restore_bt_after_alert()
{
    if (s_call_audio.load()) return;
    const auto mode = s_bt_alert_restore.exchange(BLUETOOTH_AUDIO_LOCAL);
    if (mode != BLUETOOTH_AUDIO_LOCAL && !wifi_setting_airplane_mode()) {
        (void)change_bt_mode(mode, true);
    }
}
}  // namespace

extern "C" bool bluetooth_audio_cached_version(char *version, size_t capacity)
{
    if (!version || !capacity) return false;
    std::lock_guard<std::mutex> lock(s_version_mutex);
    const int len = snprintf(version, capacity, "%s", s_bt_version);
    return len > 0 && size_t(len) < capacity;
}

extern "C" void bluetooth_audio_init_version()
{
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
        char version[sizeof(s_bt_version)]{};
        size_t size = sizeof(version);
        const auto result = nvs_get_str(handle, NVS_BT_VERSION_KEY, version, &size);
        nvs_close(handle);
        if (result == ESP_OK && bt_version_at_least(version, 0, 0)) {
            std::lock_guard<std::mutex> lock(s_version_mutex);
            snprintf(s_bt_version, sizeof(s_bt_version), "%s", version);
            ESP_LOGI(TAG, "BH1098G firmware from NVS: %s", version);
            return;
        }
    }
    if (wifi_setting_airplane_mode()) return;
    // Board startup has already raised P1.4. Wait off the UI thread and
    // borrow just UART1 if idle. Audio initialization can fill a miss too.
    if (xTaskCreate([](void *) {
        vTaskDelay(pdMS_TO_TICKS(BT_BOOT_SETTLE_MS));
        {
            std::unique_lock<std::mutex> backend(s_backend_mutex, std::try_to_lock);
            bluetooth_audio_probe_t report{};
            if (backend.owns_lock() && !s_initialized.load() && !s_bt_running.load() &&
                !s_uart_installed && !s_call_audio.load() && !s_call_audio_requested.load() &&
                !wifi_setting_airplane_mode() && s_bt_mode.load() == BLUETOOTH_AUDIO_LOCAL &&
                !bluetooth_audio_cached_version(report.version, sizeof(report.version)) && start_uart()) {
                const auto result = query_bt_version(report, 500);
                uart_driver_delete(UART_NUM_1);
                s_uart_installed = false;
                ESP_LOGI(TAG, "BH1098G boot version: %s", result == ESP_OK ? report.version : "unknown");
            }
        }
        vTaskDelete(nullptr);
    }, "bt_version", 4096, nullptr, 2, nullptr) != pdPASS)
        ESP_LOGW(TAG, "BH1098G version deferred until audio startup");
}

void bluetooth_firmware::invalidate_version() { cache_bt_version(""); }

bool bluetooth_firmware::busy() { return s_bt_firmware_busy.load(); }

template<typename Operation>
static esp_err_t with_firmware_uart(Operation operation)
{
    std::unique_lock<std::mutex> backend(s_backend_mutex, std::try_to_lock);
    if (!backend.owns_lock() || s_initialized.load() || s_bt_running.load() || s_uart_installed ||
        s_bt_mode.load() != BLUETOOTH_AUDIO_LOCAL || s_call_audio.load() || s_call_audio_requested.load() ||
        s_bt_alert_restore.load() != BLUETOOTH_AUDIO_LOCAL || wifi_setting_airplane_mode()) {
        return ESP_ERR_INVALID_STATE;
    }

    s_bt_firmware_busy.store(true);
    s_bt_switching.store(true);
    struct Finish {
        ~Finish() {
            sink_deinit();
            s_bt_switching.store(false);
            s_bt_firmware_busy.store(false);
        }
    } finish;
    if (!sink_init() || !s_uart_installed) return ESP_FAIL;
    vTaskDelay(pdMS_TO_TICKS(BT_BOOT_SETTLE_MS));
    if (s_call_audio_requested.load()) return ESP_ERR_INVALID_STATE;

    return operation();
}

esp_err_t bluetooth_firmware::probe_uart(UartProbe &report)
{
    report = {};
    return with_firmware_uart([&report]() -> esp_err_t {
        bluetooth_audio_probe_t version{};
        for (int attempt = 0; attempt < 2; ++attempt) {
            const auto result = query_bt_version(version, 1000, true);
            if (result == ESP_OK) {
                ESP_LOGI(TAG, "UART state=AT version=%s", version.version);
                return ESP_OK;
            }
            if (result != ESP_ERR_TIMEOUT) return result;
            if (attempt == 0) vTaskDelay(pdMS_TO_TICKS(500));
        }
        if (s_call_audio_requested.load()) return ESP_ERR_INVALID_STATE;
        const auto result = query_ota_state(report);
        if (result != ESP_OK) ESP_LOGW(TAG, "UART state unknown: %s", esp_err_to_name(result));
        return result;
    });
}

esp_err_t bluetooth_firmware::install(const char *path, std::atomic<int> &progress)
{
    return with_firmware_uart([&]() -> esp_err_t {
        const auto result = transfer_image(path, progress);
        if (result != ESP_OK) return result;

        bluetooth_audio_probe_t report{};
        vTaskDelay(pdMS_TO_TICKS(BT_BOOT_SETTLE_MS));
        for (int attempt = 0; attempt < 3; ++attempt) {
            if (query_bt_version(report, 1000, true) == ESP_OK) return ESP_OK;
            vTaskDelay(pdMS_TO_TICKS(500));
        }
        return ESP_ERR_NOT_FINISHED;
    });
}

extern "C" esp_err_t bluetooth_probe_wireless(bt_ota_probe_t *report, bt_probe_mode_t operation)
{
    if (!report) return ESP_ERR_INVALID_ARG;
    *report = {};
    report->stage = "busy";
    std::unique_lock<std::mutex> backend(s_backend_mutex, std::try_to_lock);
    if (!backend.owns_lock()) return ESP_ERR_INVALID_STATE;
    const auto mode = s_bt_mode.load();
    const bool receiving = mode == BLUETOOTH_AUDIO_RECEIVE;
    if (s_initialized.load() || s_bt_running.load() ||
        (receiving ? !s_uart_installed : (mode != BLUETOOTH_AUDIO_LOCAL || s_uart_installed)) ||
        s_call_audio.load() || s_call_audio_requested.load() ||
        s_bt_alert_restore.load() != BLUETOOTH_AUDIO_LOCAL || wifi_setting_airplane_mode())
        return ESP_ERR_INVALID_STATE;

    auto probe = [report, operation]() -> esp_err_t {
        char name[64]{};
        if (uart_send("AT+GLBN=1\r\n") && read_bt_events("AT+LOCAL_NAME=", 600, true) == ESP_OK)
            bluetooth_audio_get_name(name, sizeof(name));
        if (s_bt_connected.load()) {
            report->stage = "phone";
            return ESP_ERR_INVALID_STATE;
        }
        const auto result = bluetooth_probe_transport(name, report, operation);
        if (operation == BT_PROBE_SPP) {
            unsigned echoes = 0;
            (void)read_bt_events(nullptr, 120, false, nullptr, nullptr, &echoes);
            ESP_LOGI(TAG, "SPP query pattern on UART=%u", echoes);
        }
        return result;
    };

    s_bt_firmware_busy.store(true);
    s_bt_switching.store(true);
    report->stage = "UART";
    esp_err_t result = ESP_FAIL;
    if (receiving) {
        // Borrow the existing UART without changing the user's route or PA.
        (void)read_bt_events(nullptr, 0);
        if (s_bt_connected.load()) {
            report->stage = "phone";
            result = ESP_ERR_INVALID_STATE;
        } else {
            result = probe();
            (void)read_bt_events(nullptr, 0);
        }
    } else if (sink_init() && s_uart_installed) {
        vTaskDelay(pdMS_TO_TICKS(BT_BOOT_SETTLE_MS));
        uart_flush_input(UART_NUM_1);
        s_bt_line_size = 0;
        s_bt_line_overflow = false;
        report->stage = "MODE 3";
        result = request_bt_mode(BLUETOOTH_AUDIO_RECEIVE, true);
        if (result == ESP_OK) result = probe();
        // A lost MODE 3 reply does not prove the command was ignored.
        uart_flush_input(UART_NUM_1);
        s_bt_line_size = 0;
        s_bt_line_overflow = false;
        if (request_bt_mode(BLUETOOTH_AUDIO_LOCAL) != ESP_OK) {
            report->stage = "restore MODE 1";
            result = ESP_ERR_NOT_FINISHED;
        }
        publish_bt_link(false);
    }
    if (!receiving) sink_deinit();
    s_bt_switching.store(false);
    s_bt_firmware_busy.store(false);
    ESP_LOGI(TAG, "Wireless OTA probe: stage=%s status=%d MTU=%u result=%s",
             report->stage, report->status, report->mtu, esp_err_to_name(result));
    return result;
}

extern "C" esp_err_t bluetooth_audio_probe(uint32_t rate, bluetooth_audio_probe_t *report)
{
    if (!report || (rate && rate != 44100 && rate != 48000 && rate != 88200 && rate != 96000))
        return ESP_ERR_INVALID_ARG;
    *report = {};
    std::unique_lock<std::mutex> backend(s_backend_mutex, std::try_to_lock);
    if (!backend.owns_lock() || s_initialized.load() || s_bt_running.load() ||
        s_call_audio.load() || s_call_audio_requested.load() ||
        s_bt_alert_restore.load() != BLUETOOTH_AUDIO_LOCAL) return ESP_ERR_INVALID_STATE;
    if (s_bt_mode.load() != BLUETOOTH_AUDIO_LOCAL || s_uart_installed) return ESP_ERR_INVALID_STATE;
    s_bt_switching.store(true);
    esp_err_t result = ESP_FAIL;
    if (sink_init() && s_uart_installed) {
        const auto ready = esp_timer_get_time() + BT_BOOT_SETTLE_MS * 1000;
        while (!s_call_audio_requested.load() && esp_timer_get_time() < ready)
            vTaskDelay(pdMS_TO_TICKS(20));
        result = s_call_audio_requested.load() ? ESP_ERR_INVALID_STATE : probe_local_audio(rate, *report);
    }
    sink_deinit();
    s_bt_switching.store(false);
    return result;
}

extern "C" bool bluetooth_radio_available() { return true; }
extern "C" bool bluetooth_radio_is_enabled() { return s_bt_mode.load() != BLUETOOTH_AUDIO_LOCAL; }
extern "C" bluetooth_audio_mode_t bluetooth_audio_mode() { return s_bt_mode.load(); }
extern "C" bool bluetooth_audio_connected() { return s_bt_connected.load(); }
extern "C" bool bluetooth_audio_headphones_connected()
{
    return s_bt_mode.load() == BLUETOOTH_AUDIO_TRANSMIT && s_bt_connected.load();
}

extern "C" esp_err_t bluetooth_audio_set_mode(bluetooth_audio_mode_t mode)
{
    if (mode != BLUETOOTH_KEYBOARD_MIC &&
        (mode < BLUETOOTH_AUDIO_LOCAL || mode > BLUETOOTH_AUDIO_RECEIVE)) return ESP_ERR_INVALID_ARG;
    return change_bt_mode(mode);
}

extern "C" esp_err_t bluetooth_radio_set_enabled(bool enabled)
{
    if (enabled == bluetooth_radio_is_enabled()) return ESP_OK;
    return bluetooth_audio_set_mode(enabled ? BLUETOOTH_AUDIO_TRANSMIT : BLUETOOTH_AUDIO_LOCAL);
}

extern "C" esp_err_t bluetooth_audio_scan(bool disconnect_first)
{
    // Only a tap on the explicitly labelled disconnect action may drop a link.
    if (disconnect_first && s_bt_connected.load()) {
        if (s_bt_mode.load()!=BLUETOOTH_AUDIO_TRANSMIT || s_call_audio_requested.load() ||
            s_call_audio.load() || wifi_setting_airplane_mode()) return ESP_ERR_INVALID_STATE;
        auto result = change_bt_mode(BLUETOOTH_AUDIO_LOCAL);
        if (result != ESP_OK) return result;
        result = change_bt_mode(BLUETOOTH_AUDIO_TRANSMIT);
        if (result != ESP_OK) return result;
    }
    std::lock_guard<std::mutex> backend(s_backend_mutex);
    if (s_bt_mode.load() != BLUETOOTH_AUDIO_TRANSMIT || !s_uart_installed ||
        wifi_setting_airplane_mode() || s_call_audio.load()) return ESP_ERR_INVALID_STATE;
    // Drain pending events before clearing the results for this scan.
    (void)read_bt_events(nullptr, 0);
    if (s_call_audio_requested.load()) return ESP_ERR_INVALID_STATE;
    if (s_bt_connected.load()) return ESP_OK;
    {
        std::lock_guard<std::mutex> lock(s_bt_devices_mutex);
        s_bt_device_count = 0;
        s_bt_scan_revision.fetch_add(1);
    }
    s_bt_line_size = 0;
    s_bt_line_overflow = false;
    const auto scan_once = [](BtScanReply &reply) -> esp_err_t {
        if (!uart_send("AT+INQUIRING\r\n")) return ESP_FAIL;
        const auto result = read_bt_events("INQ COMPLETE", 20000, true, &reply);
        std::lock_guard<std::mutex> lock(s_bt_devices_mutex);
        ESP_LOGI(TAG, "BT scan: rx=%u started=%d devices=%u connected=%d result=%s",
                 unsigned(reply.bytes), reply.started, unsigned(s_bt_device_count),
                 int(s_bt_connected.load()), esp_err_to_name(result));
        if (result == ESP_OK && s_bt_connected.load()) return ESP_OK;
        if (result == ESP_OK && !s_bt_device_count) return ESP_ERR_NOT_FOUND;
        if (result != ESP_ERR_TIMEOUT || !reply.bytes) return result;
        return s_bt_device_count ? ESP_OK : ESP_ERR_NOT_FINISHED;
    };
    BtScanReply reply;
    auto result = scan_once(reply);
    if (result != ESP_ERR_TIMEOUT || reply.bytes || s_call_audio_requested.load()) return result;

    ESP_LOGW(TAG, "BT scan: no UART reply; reapplying transmit mode once");
    result = request_bt_mode(BLUETOOTH_AUDIO_TRANSMIT, true);
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "BT scan: transmit mode reply=%s", esp_err_to_name(result));
        return result;
    }
    if (s_call_audio_requested.load()) return ESP_ERR_INVALID_STATE;
    if (s_bt_connected.load()) return ESP_OK;
    reply = {};
    return scan_once(reply);
}

extern "C" esp_err_t bluetooth_send_shortcut(const char *key)
{
    static constexpr const char *keys[] = {"LEFT","RIGHT","UP","DOWN","ENTER","SPACE","ESC",
        "TAB","BACKSPACE","DELETE","CTRL+A","CTRL+C","CTRL+V","ALT+TAB","WIN+D","RELEASE"};
    if (!key || std::none_of(std::begin(keys), std::end(keys),
                             [key](const char *k){ return strcmp(k,key)==0; })) return ESP_ERR_INVALID_ARG;
    std::lock_guard<std::mutex> backend(s_backend_mutex);
    if (s_bt_mode.load()!=BLUETOOTH_KEYBOARD_MIC || !s_uart_installed || s_call_audio.load() ||
        s_call_audio_requested.load() || wifi_setting_airplane_mode()) return ESP_ERR_INVALID_STATE;
    (void)read_bt_events(nullptr, 0);
    char command[40];
    snprintf(command, sizeof(command), "AT+SHORTCUT=%s\r", key);
    if (!uart_send(command)) return ESP_FAIL;
    const auto result = read_bt_events("AT+SHORTCUT=OK", 800, true);
    if (result == ESP_OK && !s_bt_connected.load()) publish_bt_link(true);
    return result;
}

// A short reconnect list, independent of the module's pairing store.
using RecentBt = std::array<bluetooth_audio_device_t, 4>;
extern "C" size_t bluetooth_audio_recent(bluetooth_audio_device_t *devices, size_t capacity)
{
    nvs_handle_t handle;
    if (!devices || !capacity || nvs_open(NVS_NAMESPACE,NVS_READONLY,&handle)!=ESP_OK) return 0;
    RecentBt entries{};
    size_t bytes = sizeof(entries);
    const auto result = nvs_get_blob(handle,"bt_recent",entries.data(),&bytes);
    nvs_close(handle);
    if (result!=ESP_OK || bytes!=sizeof(entries)) return 0;
    size_t count=0;
    for (auto &entry : entries) {
        entry.address[12]=0;
        entry.name[sizeof(entry.name)-1]=0;
        if (valid_bt_address(entry.address) && count<capacity) devices[count++]=entry;
    }
    return count;
}

static void remember_bt_device(const char *address, const char *name)
{
    RecentBt entries{};
    const size_t count = bluetooth_audio_recent(entries.data(),entries.size());
    const auto found = std::find_if(entries.begin(),entries.begin()+count,
        [address](const auto &d){return strcmp(d.address,address)==0;});
    if (found==entries.begin() && count && strcmp(found->name,name)==0) return;
    const auto last = found==entries.end() ? entries.end()-1 : found;
    std::move_backward(entries.begin(),last,last+1);
    entries.front() = {};
    snprintf(entries.front().address,sizeof(entries.front().address),"%s",address);
    snprintf(entries.front().name,sizeof(entries.front().name),"%s",name);
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE,NVS_READWRITE,&handle)!=ESP_OK) return;
    if (nvs_set_blob(handle,"bt_recent",entries.data(),sizeof(entries))!=ESP_OK || nvs_commit(handle)!=ESP_OK)
        ESP_LOGW(TAG,"Failed to save Bluetooth device history");
    nvs_close(handle);
}

extern "C" esp_err_t bluetooth_audio_connect(const char *address)
{
    if (!address || !valid_bt_address(address)) return ESP_ERR_INVALID_ARG;
    std::lock_guard<std::mutex> backend(s_backend_mutex);
    if (s_bt_mode.load() != BLUETOOTH_AUDIO_TRANSMIT || !s_uart_installed ||
        wifi_setting_airplane_mode() || s_call_audio.load() || s_bt_connected.load()) return ESP_ERR_INVALID_STATE;
    // The link event completes the pending I2S handoff without closing USB
    // or discarding the current file and decoder.
    (void)read_bt_events(nullptr, 0);
    if (s_bt_connected.load()) return ESP_ERR_INVALID_STATE;
    RecentBt saved{};
    const auto count = bluetooth_audio_recent(saved.data(),saved.size());
    const char *fallback = address;
    char selected[64]{};
    for (size_t i=0;i<count;++i)
        if (strcmp(saved[i].address,address)==0 && saved[i].name[0]) fallback=saved[i].name;
    {
        std::lock_guard<std::mutex> lock(s_bt_devices_mutex);
        const auto end = s_bt_devices.begin() + s_bt_device_count;
        const auto device = std::find_if(s_bt_devices.begin(), end, [address](const auto &item) {
            return strcmp(item.address, address) == 0;
        });
        const char *name = device != end && device->name[0] ? device->name : fallback;
        snprintf(selected,sizeof(selected),"%s",name);
        snprintf(s_bt_pending_name, sizeof(s_bt_pending_name), "%s", name);
    }
    char command[32];
    snprintf(command, sizeof(command), "AT+CONNECT=%s\r\n", address);
    const auto result = uart_send(command) ? read_bt_events("CONNECT SUCCESS", 15000, true) : ESP_FAIL;
    if (result != ESP_OK && !s_bt_connected.load()) publish_bt_link(false);
    if (result == ESP_OK && s_bt_connected.load()) {
        char name[64]{};
        if (!bluetooth_audio_get_peer_name(name,sizeof(name))) {
            // A disconnect notice from the previous peer may have cleared
            // the pending label between AT+CONNECT and CONNECT SUCCESS.
            snprintf(name,sizeof(name),"%s",selected);
            publish_bt_link(true,name);
        }
        remember_bt_device(address,name);
    }
    return result;
}

extern "C" uint32_t bluetooth_audio_link_revision()
{
    return s_bt_link_revision.load();
}

extern "C" bool bluetooth_audio_get_peer_name(char *name, size_t capacity)
{
    if (!name || !capacity) return false;
    std::lock_guard<std::mutex> lock(s_bt_devices_mutex);
    if (!s_bt_connected.load() || !s_bt_peer_name[0]) {
        name[0] = '\0';
        return false;
    }
    snprintf(name, capacity, "%s", s_bt_peer_name);
    return true;
}

extern "C" uint32_t bluetooth_audio_scan_revision()
{
    return s_bt_scan_revision.load();
}

extern "C" size_t bluetooth_audio_devices(bluetooth_audio_device_t *devices, size_t capacity)
{
    std::lock_guard<std::mutex> lock(s_bt_devices_mutex);
    const auto count = std::min(capacity, s_bt_device_count);
    std::copy_n(s_bt_devices.begin(), count, devices);
    return count;
}

extern "C" void bluetooth_audio_get_name(char *name, size_t capacity)
{
    std::lock_guard<std::mutex> lock(s_bt_devices_mutex);
    snprintf(name, capacity, "%s", s_bt_name);
}

extern "C" bool bluetooth_audio_valid_name(const char *name)
{
    if (!name) return false;
    const std::string_view value(name);
    return !value.empty() && value.size()<sizeof(s_bt_name) &&
        value.front()!=' ' && value.back()!=' ' && !value.starts_with("AT+SLBN=") &&
        std::none_of(value.begin(),value.end(),[](unsigned char c){return c<32 || c==127;});
}

static bool bt_can_rename(std::string_view version)
{
    return bt_version_at_least(version, 1, 4);
}

extern "C" esp_err_t bluetooth_audio_set_name(const char *name)
{
    if (!bluetooth_audio_valid_name(name)) return ESP_ERR_INVALID_ARG;
    std::lock_guard<std::mutex> backend(s_backend_mutex);
    const auto original=s_bt_mode.load();
    if (original==BLUETOOTH_AUDIO_LOCAL || !s_uart_installed || s_initialized.load() ||
        s_bt_running.load() || s_call_audio.load() || s_call_audio_requested.load() ||
        s_bt_alert_restore.load()!=BLUETOOTH_AUDIO_LOCAL || wifi_setting_airplane_mode())
        return ESP_ERR_INVALID_STATE;
    s_bt_switching.store(true);
    struct Finish { ~Finish(){s_bt_switching.store(false);} } finish;
    bluetooth_audio_probe_t report{};
    const auto version = query_bt_version(report, 1000);
    if (version != ESP_OK) return version;
    if (!bt_can_rename(report.version)) return ESP_ERR_NOT_SUPPORTED;
    auto query=[](char (&out)[64]) {
        if (!uart_send("AT+GLBN=1\r\n") ||
            read_bt_events("AT+LOCAL_NAME=",500,true)!=ESP_OK) return false;
        bluetooth_audio_get_name(out,sizeof(out));
        return true;
    };
    char current[64]{};
    if (!query(current)) return ESP_ERR_TIMEOUT;
    if (strcmp(current,name)==0) return ESP_OK;
    if (s_call_audio_requested.load()) return ESP_ERR_INVALID_STATE;
    // PA must be muted even in receive mode, where pa_set(false) keeps it on.
    {
        std::lock_guard<std::mutex> route(s_pa_mutex);
        if (!restore_speaker_locked()) return ESP_FAIL;
    }
    char command[80];
    snprintf(command,sizeof(command),"AT+SLBN=%s\r\n",name);
    const bool sent=uart_send(command);
    publish_bt_link(false);
    {
        std::lock_guard<std::mutex> lock(s_bt_devices_mutex);
        s_bt_name[0]=0;
    }
    vTaskDelay(pdMS_TO_TICKS(BT_BOOT_SETTLE_MS));
    // Discard the command echo and boot banner before asking for a fresh identity.
    uart_flush_input(UART_NUM_1);
    s_bt_line_size=0;
    s_bt_line_overflow=false;
    bool verified=false;
    for (int i=0;i<2 && !s_call_audio_requested.load();++i) {
        if (query(current) && strcmp(current,name)==0) { verified=true; break; }
    }
    // Reapply even if verification failed. The normal setter would short-circuit
    // because the cached mode still equals the one selected before reboot.
    const auto restored=request_bt_mode(original,true);
    ESP_LOGI(TAG,"BT rename: sent=%d verified=%d restore mode=%d result=%s",
             int(sent),int(verified),int(original),esp_err_to_name(restored));
    if (restored!=ESP_OK || (original==BLUETOOTH_AUDIO_RECEIVE &&
        !s_call_audio_requested.load() && !pa_set(true))) {
        s_bt_mode.store(BLUETOOTH_AUDIO_LOCAL);
        publish_bt_link(false);
        sink_deinit();
        return ESP_ERR_NOT_FINISHED;
    }
    return verified ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

extern "C" void bluetooth_audio_service()
{
    static int64_t next_poll = 0;
    const auto now = esp_timer_get_time();
    if (!bluetooth_radio_is_enabled() || now < next_poll) return;
    next_poll = now + 100000;
    std::unique_lock<std::mutex> backend(s_backend_mutex, std::try_to_lock);
    if (backend.owns_lock() && !s_bt_running.load() && s_uart_installed) {
        (void)read_bt_events(nullptr, 0);
        if (s_bt_mode.load()!=BLUETOOTH_AUDIO_TRANSMIT || !s_bt_connected.load() ||
            !s_initialized.load() || !s_lock || xSemaphoreTake(s_lock,0)!=pdTRUE) return;
        {
            std::unique_lock<std::mutex> pcm(s_pcm_mutex, std::try_to_lock);
            if (pcm.owns_lock() && (s_tx_pending.load() || (!s_tx && s_active_usb.load())) &&
                !finish_playback_to_bt()) next_poll = esp_timer_get_time()+1000000;
        }
        xSemaphoreGive(s_lock);
    }
}

namespace s31_call_audio {
namespace {
using s31_recorder::directory;
std::atomic_bool stand_alone{false};
std::atomic_bool capture_paused{false};
std::atomic<uint32_t> capture_elapsed{0};
std::atomic<unsigned> capture_peak{0};


std::atomic<Recording> recorder{Recording::Idle};
std::atomic_bool recording_requested{false};
std::mutex recording_mutex;

bool capture_running(bool for_call)
{
    return recording_requested.load() && s_call_audio.load() == for_call;
}

bool wav_header(FILE *file, uint32_t bytes, uint32_t rate)
{
    uint8_t header[44]{};
    auto put = [&](int offset, uint32_t value, int length) {
        for (int index = 0; index < length; ++index) header[offset + index] = value >> (8 * index);
    };
    memcpy(header, "RIFF", 4);
    memcpy(header + 8, "WAVEfmt ", 8);
    memcpy(header + 36, "data", 4);
    put(4, bytes + 36, 4);
    put(16, 16, 4);
    put(20, 1, 2);
    put(22, 1, 2);
    put(24, rate, 4);
    put(28, rate * 2, 4);
    put(32, 2, 2);
    put(34, 16, 2);
    put(40, bytes, 4);
    return fseek(file, 0, SEEK_SET) == 0 && fwrite(header, 1, sizeof(header), file) == sizeof(header);
}

bool capture_wav(FILE *file, uint32_t &bytes, uint32_t &rate, bool for_call)
{
    const auto deadline = esp_timer_get_time() + BT_INIT_TIMEOUT_US;
    while (capture_running(for_call) && !s_bt_ready.load() &&
           esp_timer_get_time() < deadline) vTaskDelay(pdMS_TO_TICKS(20));
    if (!capture_running(for_call)) return true;
    if (!s_bt_ready.load() || !s_rx) return false;
    if (for_call) {
        if (s_clock_uncertain || s_output_rate.load() != DEFAULT_OUTPUT_RATE) return false;
    } else if (!restore_local_clock()) return false;
    rate = s_output_rate.load();
    if (!rate || !wav_header(file, 0, rate)) return false;
    int32_t slots[512];
    int16_t samples[256];
    auto last_read = esp_timer_get_time();
    while (capture_running(for_call) && bytes < 0x70000000u) {
        size_t received = 0;
        const auto result = i2s_channel_read(s_rx, slots, sizeof(slots), &received, 50);
        if (result != ESP_OK && result != ESP_ERR_TIMEOUT) return false;
        const size_t frames = received / (2 * sizeof(slots[0]));
        if (!frames) {
            if (esp_timer_get_time() - last_read > 500000) return false;
            vTaskDelay(1);
            continue;
        }
        last_read = esp_timer_get_time();
        if (!for_call && capture_paused.load()) continue;
        unsigned level = 0;
        for (size_t index = 0; index < frames; ++index) {
            samples[index] = static_cast<int16_t>(std::clamp<int32_t>(slots[2 * index] >> 12,
                                                                    -INT16_MAX, INT16_MAX));
            level = std::max(level, unsigned(abs(int(samples[index]))));
        }
        if (!for_call) capture_peak.store(level);
        const size_t written = fwrite(samples, sizeof(samples[0]), frames, file);
        bytes += written * sizeof(samples[0]);
        if (!for_call) capture_elapsed.store(uint64_t(bytes) * 500 / rate);
        if (written != frames) return false;
        Recording expected = Recording::Starting;
        recorder.compare_exchange_strong(expected, Recording::Active);
    }
    return true;
}

void record_call(void *)
{
    char path[128], staged[136];
    const bool for_call = !stand_alone.load();
    snprintf(path, sizeof(path), "%s/%s-%lld-%08lx.wav", directory, for_call ? "call" : "rec",
             static_cast<long long>(time(nullptr)), static_cast<unsigned long>(esp_random()));
    snprintf(staged, sizeof(staged), "%s.part", path);
    bool ok = false;
    uint32_t bytes = 0, rate = 0;
    if (mkdir(directory, 0775) == 0 || errno == EEXIST) {
        const int fd = open(staged, O_WRONLY | O_CREAT | O_EXCL, 0664);
        if (fd >= 0) {
            FILE *file = fdopen(fd, "wb");
            if (file) {
                {
                    std::lock_guard<std::mutex> backend(s_backend_mutex);
                    if (!capture_running(for_call)) {
                        ok = true;
                    } else if (s_bt_mode.load() == BLUETOOTH_AUDIO_LOCAL) {
                        const bool owns_backend = !s_initialized.load();
                        if (initialize_audio(false, for_call) == ESP_OK) {
                            if (!for_call) xSemaphoreTake(s_lock, portMAX_DELAY);
                            const int state = s_state.load();
                            if (for_call || (state != AUDIO_PLAYBACK_PLAYING &&
                                state != AUDIO_PLAYBACK_PAUSED && join_worker_locked())) {
                                ok = capture_wav(file, bytes, rate, for_call);
                            }
                            if (!for_call) xSemaphoreGive(s_lock);
                            if (owns_backend) deinitialize_audio(false);
                        }
                    }
                }
                const bool finalized = bytes && wav_header(file, bytes, rate);
                const bool closed = fclose(file) == 0;
                if (finalized && closed && rename(staged, path) == 0) {
                    ESP_LOGI(TAG, "Recording saved: %s (%lu bytes)", path, (unsigned long)bytes);
                } else {
                    remove(staged);
                    ok = ok && !bytes;
                }
            } else {
                close(fd);
                remove(staged);
            }
        }
    }
    {
        std::lock_guard<std::mutex> guard(recording_mutex);
        recording_requested.store(false);
        recorder.store(ok ? Recording::Idle : Recording::Failed);
    }
    if (!ok) ESP_LOGW(TAG, "Recording stopped with an audio or SD write error");
    vTaskDelete(nullptr);
}
} // namespace

Recording recording_state() { return recorder.load(); }

esp_err_t start_wav_recording(bool for_call)
{
    std::lock_guard<std::mutex> guard(recording_mutex);
    if (s_call_audio.load() != for_call || s_bt_mode.load() != BLUETOOTH_AUDIO_LOCAL) return ESP_ERR_INVALID_STATE;
    const auto state = recorder.load();
    if (state != Recording::Idle && state != Recording::Failed) return ESP_ERR_INVALID_STATE;
    stand_alone.store(!for_call);
    capture_paused.store(false);
    capture_elapsed.store(0);
    capture_peak.store(0);
    recording_requested.store(true);
    recorder.store(Recording::Starting);
    if (xTaskCreate(record_call, "s31_call_rec", 8192, nullptr, 4, nullptr) == pdPASS) return ESP_OK;
    recording_requested.store(false);
    recorder.store(Recording::Failed);
    return ESP_ERR_NO_MEM;
}

esp_err_t start_recording() { return start_wav_recording(true); }

void stop_wav_recording(bool for_call)
{
    std::lock_guard<std::mutex> guard(recording_mutex);
    if (stand_alone.load() == for_call || !recording_requested.exchange(false)) return;
    recorder.store(Recording::Saving);
}

void stop_recording() { stop_wav_recording(true); }

void request_ringtone(bool enabled)
{
    s_ringtone_requested.store(enabled);
}

esp_err_t play_ringtone(const char *path)
{
    if (!s_ringtone_requested.load()) return ESP_ERR_INVALID_STATE;
    const auto mode = s_bt_mode.load();
    if (mode != BLUETOOTH_AUDIO_LOCAL) {
        const auto result = change_bt_mode(BLUETOOTH_AUDIO_LOCAL, true);
        if (result != ESP_OK) return result;
        s_bt_alert_restore.store(mode);
    }
    return play_file(path, true);
}

bool ringtone_playing() { return s_ringtone_playback.load(); }

void stop_ringtone()
{
    if (s_ringtone_playback.load()) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (s_ringtone_playback.load()) {
            pa_set(false);
            const bool stopped = join_worker_locked();
            s_state.store(stopped ? AUDIO_PLAYBACK_STOPPED : AUDIO_PLAYBACK_ERROR);
        }
        xSemaphoreGive(s_lock);
    }
    restore_bt_after_alert();
}

esp_err_t start()
{
    if (s_bt_firmware_busy.load()) return ESP_ERR_INVALID_STATE;
    if (s_call_audio_requested.exchange(true)) return ESP_ERR_INVALID_STATE;
    s31_recorder::stop();
    std::unique_lock<std::mutex> backend(s_backend_mutex, std::defer_lock);
    const auto deadline = esp_timer_get_time() + (s_bt_switching.load() ? 7000000 : 500000);
    while (!backend.try_lock()) {
        if (esp_timer_get_time() >= deadline) {
            s_call_audio_requested.store(false);
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    s_call_audio_requested.store(false);
    if (s_call_audio.load()) return ESP_ERR_INVALID_STATE;
    // Playback starts that already passed audio_radio_init() can still be
    // waiting on s_lock. Set the route before releasing that semaphore.
    const bool initialized = s_initialized.load();
    if (s_lock && xSemaphoreTake(s_lock, pdMS_TO_TICKS(2000)) != pdTRUE) return ESP_ERR_TIMEOUT;
    esp_err_t result = ESP_FAIL;
    pa_set(false);
    if (!initialized || join_worker_locked()) {
        if (initialized) {
            s_state.store(AUDIO_PLAYBACK_STOPPED);
            // Reset before selecting the modem route; do not delay a later
            // in-call recording with a clock change while the PA is live.
            if (s_bt_ready.load()) (void)restore_local_clock();
        }
        std::lock_guard<std::mutex> route(s_pa_mutex);
        if (pca_output_bit(PCA_PORT0_OUTPUT, PCA_PORT0_CONFIG, PCA_PA_MASK, false) &&
            pca_output_bit(PCA_PORT0_OUTPUT, PCA_PORT0_CONFIG, PCA_CALL_ROUTE_MASK, true) &&
            pca_output_bit(PCA_PORT0_OUTPUT, PCA_PORT0_CONFIG, PCA_PA_MASK, true)) {
            s_speaker_restore_pending.store(false);
            s_call_audio.store(true);
            result = ESP_OK;
        } else {
            restore_speaker_locked();
        }
    }
    if (s_lock) xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "NT26 call audio start: %s", esp_err_to_name(result));
    return result;
}

esp_err_t stop()
{
    stop_recording();
    bool restored = false;
    {
        std::lock_guard<std::mutex> route(s_pa_mutex);
        for (int attempt = 0; attempt < 3 && !restored; ++attempt) restored = restore_speaker_locked();
        s_call_audio.store(false);
    }
    if (s_bt_mode.load() == BLUETOOTH_AUDIO_RECEIVE) pa_set(false);
    restore_bt_after_alert();
    ESP_LOGI(TAG, "NT26 call audio restore: %s", restored ? "speaker path" : "failed");
    return restored ? ESP_OK : ESP_FAIL;
}

} // namespace s31_call_audio

namespace s31_microphone {

esp_err_t capture(CaptureControl &control, int16_t *pcm, size_t capacity, size_t *samples)
{
    constexpr int64_t ready_timeout_us = 30 * 1000 * 1000;
    constexpr int64_t no_clock_timeout_us = 350 * 1000;
    constexpr size_t min_samples = sample_rate / 4;
    if (!pcm || !samples || capacity < min_samples || capacity > max_samples) {
        return ESP_ERR_INVALID_ARG;
    }
    *samples = 0;
    std::lock_guard<std::mutex> backend(s_backend_mutex);
    if (s_bt_mode.load() != BLUETOOTH_AUDIO_LOCAL) return ESP_ERR_INVALID_STATE;
    const bool owns_backend = !s_initialized.load();
    const auto init = initialize_audio(false);
    if (init != ESP_OK) return init;
    xSemaphoreTake(s_lock, portMAX_DELAY);

    const auto record = [&]() -> esp_err_t {
        if (s_worker || s_network_active.load() ||
            s_state.load() == AUDIO_PLAYBACK_PLAYING ||
            s_state.load() == AUDIO_PLAYBACK_PAUSED) return ESP_ERR_INVALID_STATE;

        const int64_t startup_deadline = esp_timer_get_time() + BT_INIT_TIMEOUT_US;
        while (!s_bt_ready.load() && !control.cancel.load() &&
               esp_timer_get_time() < startup_deadline) vTaskDelay(pdMS_TO_TICKS(10));
        if (control.cancel.load()) return ESP_OK;
        if (!s_bt_ready.load() || !s_rx || !restore_local_clock() || s_output_rate.load() != sample_rate) {
            return ESP_ERR_INVALID_STATE;
        }
        pa_set(false);

        int32_t slots[512];
        const int64_t ready_deadline = esp_timer_get_time() + ready_timeout_us;
        int64_t last_read = esp_timer_get_time();
        while (!control.cancel.load() && !control.release.load() && *samples < capacity) {
            const bool recording = control.start.load();
            if (!recording && esp_timer_get_time() >= ready_deadline) return ESP_ERR_TIMEOUT;
            size_t bytes = 0;
            const auto error = i2s_channel_read(s_rx, slots, sizeof(slots), &bytes, 50);
            if (error != ESP_OK && error != ESP_ERR_TIMEOUT) return error;
            if (!bytes) {
                if (esp_timer_get_time() - last_read > no_clock_timeout_us) return ESP_ERR_INVALID_RESPONSE;
                vTaskDelay(1);
                continue;
            }
            last_read = esp_timer_get_time();
            control.ready.store(true);
            if (!recording) continue; // Drain pre-press samples from the DMA ring.

            const size_t frames = std::min(bytes / (2 * sizeof(slots[0])), capacity - *samples);
            for (size_t i = 0; i < frames; ++i) {
                // BH1098G sends microphone on the left and echo reference on
                // the right. Match the board codec's gain and saturation.
                pcm[*samples + i] = static_cast<int16_t>(
                    std::clamp<int32_t>(slots[2 * i] >> 12, -INT16_MAX, INT16_MAX));
            }
            *samples += frames;
        }
        return control.cancel.load() || *samples >= min_samples ? ESP_OK : ESP_ERR_INVALID_SIZE;
    };

    const auto error = record();
    xSemaphoreGive(s_lock);
    if (owns_backend) deinitialize_audio(false);
    ESP_LOGI(TAG, "microphone capture: samples=%u result=%s", unsigned(*samples), esp_err_to_name(error));
    return error;
}

}  // namespace s31_microphone

namespace s31_recorder {
esp_err_t start() { return s31_call_audio::start_wav_recording(false); }
void pause(bool paused) { s31_call_audio::capture_paused.store(paused); }
void stop() { s31_call_audio::stop_wav_recording(false); }
uint32_t elapsed() { return s31_call_audio::capture_elapsed.load(); }
unsigned peak() { return s31_call_audio::capture_peak.exchange(0); }
esp_err_t play(const char *path, uint32_t position_ms) { return play_file(path, false, position_ms); }
bool is_playing() { return s_wav_playback.load(); }
bool seek(uint32_t position_ms)
{
    if (!is_playing()) return false;
    s_wav_seek.store(position_ms);
    return true;
}
}
