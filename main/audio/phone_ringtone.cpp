#include "audio/phone_ringtone.h"

#include "audio/audio_file_formats.h"
#include "audio/audio_radio.h"
#include <sdkconfig.h>
#if CONFIG_IDF_TARGET_ESP32S31
#include "audio/S31CallAudio.h"
#endif

#include <atomic>
#include <cstdio>
#include <esp_timer.h>
#include <cstring>
#include <sys/stat.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"

namespace {

constexpr char TAG[] = "PHONE_RING";
constexpr char NVS_NAMESPACE[] = "phone";
constexpr char VIBRATION_KEY[] = "vibrate";
constexpr char SMS_VIBRATION_KEY[] = "sms_vibrate";
constexpr size_t PATH_SIZE = 384;

struct Tone {
    const char *path_key;
    const char *enable_key;
    const char *storage = NVS_NAMESPACE;
    std::atomic<bool> muted{false};
};
Tone s_phone_tone{"ringtone", "ring_enabled"};
Tone s_sms_tone{"sms_tone", "sms_enabled"};
// The clock owns its alert mode. An empty path selects the generated chime.
Tone s_alarm_tone{"tone", nullptr, "clock_alarm"};

enum class CommandType : uint8_t { Start, Stop, SmsTone, Alarm };
std::atomic<bool> alarm_requested{false};
constexpr char alarm_path[]="/sdcard/.reader/clock-alert-v1.wav";

// Cache a short two-note chime lazily, outside the UI and without a decoder-sized task buffer.
bool ensure_chime()
{
    constexpr uint32_t samples=16000, bytes=samples*2;
    struct stat st{};
    if (stat(alarm_path,&st)==0 && st.st_size==44+bytes) return true;
    FILE *f=std::fopen(alarm_path,"wb");
    if (!f) return false;
    const uint32_t header[]={0x46464952,bytes+36,0x45564157,0x20746d66,16,0x00010001,
                             16000,32000,0x00100002,0x61746164,bytes};
    bool ok=std::fwrite(header,sizeof(header),1,f)==1;
    int16_t pcm[128];
    for (unsigned i=0;ok && i<samples;i+=128) {
        for (unsigned j=0;j<128;++j) {
            int t=int(i+j)%8000;
            int period=i+j<8000?24:18;
            int wave=4*(t%period)-period;
            if (wave>period) wave=2*period-wave;
            int gain=t<160?t:(t<4800?(4800-t)*160/4640:0);
            pcm[j]=int16_t(wave*gain*60/period);
        }
        ok=std::fwrite(pcm,sizeof(pcm),1,f)==1;
    }
    if (std::fclose(f)!=0 || !ok) { std::remove(alarm_path); return false; }
    return true;
}
struct Command {
    CommandType type;
    char path[PATH_SIZE];
};

QueueHandle_t s_commands = nullptr;
std::atomic<bool> s_sms_tone_active{false};

bool playable_file(const char *path)
{
    if (!path || std::strncmp(path, "/sdcard/", 8) != 0 ||
        !audio_file_formats::is_supported(path)) return false;
    struct stat st{};
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

bool resolve_alarm_path(Command &command)
{
    if (playable_file(command.path)) return true;
    if (!ensure_chime()) return false;
    std::snprintf(command.path, sizeof(command.path), "%s", alarm_path);
    return true;
}

esp_err_t play(const char *path)
{
#if CONFIG_IDF_TARGET_ESP32S31
    return s31_call_audio::play_ringtone(path);
#else
    audio_radio_force_speaker(true);
    return audio_radio_play_file(path);
#endif
}

void stop_playback()
{
#if CONFIG_IDF_TARGET_ESP32S31
    s31_call_audio::stop_ringtone();
#else
    audio_radio_stop();
    audio_radio_deinit();
    audio_radio_force_speaker(false);
#endif
}

void worker(void *)
{
    bool active = false;
    bool repeat = false;
    bool alarm = false;
    int64_t alarm_deadline = 0;
    int64_t sms_deadline = 0;
    char current[PATH_SIZE]{};
    for (;;) {
        Command command{};
        if (xQueueReceive(s_commands, &command, active ? pdMS_TO_TICKS(100) : portMAX_DELAY) == pdTRUE) {
            const bool sms = command.type == CommandType::SmsTone;
            const bool chime = command.type == CommandType::Alarm;
#if CONFIG_IDF_TARGET_ESP32S31
            if (chime && s31_call_audio::recording_state()!=s31_call_audio::Recording::Idle) continue;
#endif
            if (chime && (active || !alarm_requested.load() ||
                audio_radio_get_state()==AUDIO_PLAYBACK_PLAYING ||
                audio_radio_get_state()==AUDIO_PLAYBACK_PAUSED ||
                !resolve_alarm_path(command) || !alarm_requested.load())) {
                ESP_LOGW(TAG,"Alarm sound skipped: active=%d media=%d requested=%d (check SD chime if idle)",
                         active,int(audio_radio_get_state()),int(alarm_requested.load()));
                continue;
            }
            if (sms && ((active && repeat) || audio_radio_get_state() == AUDIO_PLAYBACK_PLAYING ||
                        audio_radio_get_state() == AUDIO_PLAYBACK_PAUSED)) {
                s_sms_tone_active.store(false);
                continue;
            }
            if (command.type == CommandType::Stop) {
                if (active) stop_playback();
                active = false;
                current[0] = '\0';
                s_sms_tone_active.store(false);
            } else if (chime || (!(sms ? s_sms_tone : s_phone_tone).muted.load() && playable_file(command.path))) {
                if (active && repeat && !sms && std::strcmp(current, command.path) == 0) continue;
                if (active) stop_playback();
#if !CONFIG_IDF_TARGET_ESP32S31
                else if (audio_radio_get_state() == AUDIO_PLAYBACK_PLAYING ||
                         audio_radio_get_state() == AUDIO_PLAYBACK_PAUSED) {
                    audio_radio_stop();
                }
#endif
                std::snprintf(current, sizeof(current), "%s", command.path);
                repeat = !sms;
                alarm = chime;
                if (alarm) alarm_deadline = esp_timer_get_time() + 30000000;
#if CONFIG_IDF_TARGET_ESP32S31
                if (sms || alarm) s31_call_audio::request_ringtone(true);
#endif
                const esp_err_t ret = play(current);
                active = ret == ESP_OK;
                if (sms) sms_deadline = esp_timer_get_time() + 2000000;
                if (!active) {
                    ESP_LOGW(TAG, "Alert playback stopped: %s", esp_err_to_name(ret));
                    stop_playback();
                }
                if (!active || repeat) s_sms_tone_active.store(false);
            } else if (sms) {
                s_sms_tone_active.store(false);
            } else if (active && !repeat) {
                stop_playback();
                active = false;
                s_sms_tone_active.store(false);
            }
        }
        if (active && (alarm ? (!alarm_requested.load() || esp_timer_get_time() >= alarm_deadline)
                             : (repeat ? s_phone_tone : s_sms_tone).muted.load())) {
            stop_playback();
            active = false;
            s_sms_tone_active.store(false);
        }
        if (active) {
            const auto state = audio_radio_get_state();
            if (!repeat && (state == AUDIO_PLAYBACK_FINISHED || state == AUDIO_PLAYBACK_STOPPED ||
                            state == AUDIO_PLAYBACK_ERROR || esp_timer_get_time() >= sms_deadline)) {
                stop_playback();
                active = false;
                s_sms_tone_active.store(false);
            } else if (repeat && (state == AUDIO_PLAYBACK_FINISHED || state == AUDIO_PLAYBACK_STOPPED)) {
                const auto ret = play(current);
                if (ret != ESP_OK) {
                    ESP_LOGW(TAG, "Ringtone repeat stopped: %s", esp_err_to_name(ret));
                    stop_playback();
                    active = false;
                }
            } else if (state == AUDIO_PLAYBACK_ERROR) {
                ESP_LOGW(TAG, "Ringtone decoder stopped with an error");
                stop_playback();
                active = false;
            }
        }
    }
}

bool ensure_worker()
{
    if (s_commands) return true;
    s_commands = xQueueCreate(1, sizeof(Command));
    if (!s_commands) return false;
    // audio_radio_play_file() reads NVS and may disable the SPI flash/PSRAM
    // cache. A task executing that path must have an internal-RAM stack.
    if (xTaskCreatePinnedToCore(worker, "phone_ring", 8192, nullptr, 4,
                                nullptr, 0) == pdPASS) return true;
    vQueueDelete(s_commands);
    s_commands = nullptr;
    return false;
}

esp_err_t set_path(Tone &tone, const char *path)
{
    if (!path || std::strlen(path) >= PATH_SIZE ||
        (path[0] && !playable_file(path))) return ESP_ERR_INVALID_ARG;
    nvs_handle_t handle = 0;
    esp_err_t ret = nvs_open(tone.storage, NVS_READWRITE, &handle);
    if (ret != ESP_OK) return ret;
    ret = path[0] ? nvs_set_str(handle, tone.path_key, path) : nvs_erase_key(handle, tone.path_key);
    if (ret == ESP_ERR_NVS_NOT_FOUND && !path[0]) ret = ESP_OK;
    if (ret == ESP_OK && tone.enable_key) ret = nvs_set_u8(handle, tone.enable_key, path[0] ? 1 : 0);
    if (ret == ESP_OK) ret = nvs_commit(handle);
    nvs_close(handle);
    if (ret == ESP_OK) tone.muted.store(!path[0]);
    return ret;
}

esp_err_t get_path(const Tone &tone, char *path, unsigned size, bool require_enabled = false)
{
    if (!path || size == 0) return ESP_ERR_INVALID_ARG;
    path[0] = '\0';
    nvs_handle_t handle = 0;
    esp_err_t ret = nvs_open(tone.storage, NVS_READONLY, &handle);
    if (ret == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (ret != ESP_OK) return ret;
    if (require_enabled && tone.enable_key) {
        uint8_t enabled = 0;
        ret = nvs_get_u8(handle, tone.enable_key, &enabled);
        // A legacy saved path was audible before the separate switch existed.
        if (ret != ESP_ERR_NVS_NOT_FOUND && (ret != ESP_OK || !enabled)) {
            nvs_close(handle);
            return ret;
        }
    }
    size_t length = size;
    ret = nvs_get_str(handle, tone.path_key, path, &length);
    nvs_close(handle);
    if (ret == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (ret != ESP_OK) path[0] = '\0';
    return ret;
}

bool vibration_enabled(const char *key)
{
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) return true;
    uint8_t enabled = 1;
    const auto result = nvs_get_u8(handle, key, &enabled);
    nvs_close(handle);
    return result != ESP_OK || enabled != 0;
}

esp_err_t set_switch(const char *key, bool enabled)
{
    nvs_handle_t handle;
    auto result = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (result != ESP_OK) return result;
    result = nvs_set_u8(handle, key, enabled ? 1 : 0);
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    return result;
}

bool tone_enabled(const Tone &tone)
{
    char path[PATH_SIZE];
    return get_path(tone, path, sizeof(path), true) == ESP_OK && path[0];
}

esp_err_t set_tone_enabled(Tone &tone, bool enabled)
{
    if (enabled) {
        char path[PATH_SIZE];
        const auto result = get_path(tone, path, sizeof(path));
        if (result != ESP_OK) return result;
        if (!playable_file(path)) return ESP_ERR_NOT_FOUND;
    }
    const auto result = set_switch(tone.enable_key, enabled);
    if (result == ESP_OK) tone.muted.store(!enabled);
    return result;
}

} // namespace

extern "C" esp_err_t phone_ringtone_set_path(const char *path) { return set_path(s_phone_tone, path); }
extern "C" esp_err_t phone_ringtone_get_path(char *path, unsigned size) { return get_path(s_phone_tone, path, size); }
extern "C" bool phone_ringtone_enabled(void) { return tone_enabled(s_phone_tone); }
extern "C" esp_err_t phone_ringtone_set_enabled(bool enabled) { return set_tone_enabled(s_phone_tone, enabled); }
extern "C" esp_err_t sms_notification_set_path(const char *path) { return set_path(s_sms_tone, path); }
extern "C" esp_err_t sms_notification_get_path(char *path, unsigned size) { return get_path(s_sms_tone, path, size); }
extern "C" bool sms_notification_enabled(void) { return tone_enabled(s_sms_tone); }
extern "C" esp_err_t sms_notification_set_enabled(bool enabled) { return set_tone_enabled(s_sms_tone, enabled); }

extern "C" bool phone_incoming_vibration_enabled(void) { return vibration_enabled(VIBRATION_KEY); }
extern "C" esp_err_t phone_set_incoming_vibration(bool enabled) { return set_switch(VIBRATION_KEY, enabled); }
extern "C" bool sms_vibration_enabled(void) { return vibration_enabled(SMS_VIBRATION_KEY); }
extern "C" esp_err_t sms_set_vibration(bool enabled) { return set_switch(SMS_VIBRATION_KEY, enabled); }

extern "C" esp_err_t clock_alarm_set_path(const char *path) { return set_path(s_alarm_tone, path); }
extern "C" esp_err_t clock_alarm_get_path(char *path, unsigned size) { return get_path(s_alarm_tone, path, size); }

extern "C" void clock_alarm_sound_start(void)
{
    if (!ensure_worker()) {
        ESP_LOGW(TAG,"Alarm audio worker unavailable");
        return;
    }
    Command command{};
    command.type=CommandType::Alarm;
    clock_alarm_get_path(command.path, sizeof(command.path));
    alarm_requested.store(true);
    if (xQueueSend(s_commands,&command,0)!=pdTRUE) {
        ESP_LOGW(TAG,"Alarm audio queue busy");
        alarm_requested.store(false);
    }
}

extern "C" void clock_alarm_sound_stop(void)
{
    alarm_requested.store(false);
}

extern "C" void phone_ringtone_start(void)
{
    clock_alarm_sound_stop();
    Command command{};
    if (get_path(s_phone_tone, command.path, sizeof(command.path), true) != ESP_OK || !command.path[0]) {
        if (s_sms_tone_active.load()) phone_ringtone_stop();
        return;
    }
    if (!ensure_worker()) {
        ESP_LOGW(TAG, "Ringtone worker unavailable");
        return;
    }
    command.type = CommandType::Start;
#if CONFIG_IDF_TARGET_ESP32S31
    s31_call_audio::request_ringtone(true);
#endif
    xQueueOverwrite(s_commands, &command);
}

extern "C" void phone_ringtone_stop(void)
{
#if CONFIG_IDF_TARGET_ESP32S31
    s31_call_audio::request_ringtone(false);
#endif
    if (!s_commands) return;
    Command command{};
    command.type = CommandType::Stop;
    xQueueOverwrite(s_commands, &command);
}

extern "C" void sms_notification_start(void)
{
    if (s_sms_tone_active.load() || alarm_requested.load()) return;
    Command command{};
    if (get_path(s_sms_tone, command.path, sizeof(command.path), true) != ESP_OK ||
        !command.path[0] || !ensure_worker()) return;
    command.type = CommandType::SmsTone;
    s_sms_tone_active.store(true);
    if (xQueueSend(s_commands, &command, 0) != pdTRUE) s_sms_tone_active.store(false);
}

extern "C" bool sms_notification_active(void) { return s_sms_tone_active.load(); }
