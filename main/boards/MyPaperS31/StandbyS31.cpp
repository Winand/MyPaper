#include "ui/DisplayPreferences.h"
#include "ui/AppStatusBar.h"
#include "ui/UiLocale.h"
#include <cmath>
#include "StandbyS31.h"
#include "KeysS31.h"
#include "MediaCard.h"
#include "StandbyClock.h"
#include "Pins.h"
#include "activities/ActivityManager.h"
#include "activities/recent_books.h"
#include "ui/BookshelfPreferences.h"
#include "audio/audio_radio.h"
#include "clock/CountdownTimer.h"
#include "clock/Alarm.h"
#include "frontlight/frontlight.h"
#include "input/touch_input.h"
#include "time/network_time.h"
#include "ui/standby_wallpaper.h"
#include "ui/reader_book_cover.h"
#include "wifi/wifi_setting.h"
#include "ui/ControlCenter.h"
#include "boards/MyPaperS31/BluetoothRadio.h"
#include "boards/MyPaperS31/BluetoothFirmware.h"
#include "modem/cellular_network.h"
#include "ui/SystemFont.h"
#include "ui/UiIconData.h"
#if CONFIG_MYPAPER_S31_CELLULAR
#include "cellular/PhoneCallS31.h"
#include "audio/S31CallAudio.h"
#include "cellular/NotificationsS31.h"
#include "ui/NotificationIcons.h"
#include "cellular/CellularWakeS31.h"
#include "cellular/SmsS31.h"
#endif
#include "lgfx/v1/platforms/esp32/Panel_EPD_2D.hpp"
#include <M5Unified.h>
#include <driver/gpio.h>
#include <driver/rtc_io.h>
#include <esp_sleep.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <nvs.h>
#include <algorithm>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <memory>
#include <cstdio>
#include <ctime>
#include <sys/time.h>
#include <sys/stat.h>
#include <string>

namespace mypaper::board::s31::standby {
namespace {
constexpr const char* TAG = "S31_STANDBY";
// The standby preferences share the namespace cleared by Restore Defaults.
// Clearing only the wallpaper removes its path key and leaves this timeout intact.
constexpr const char* NVS_NAMESPACE = "standby_bg";
constexpr const char* NVS_AUTO_MINUTES = "auto_min";
constexpr int64_t US_PER_MINUTE = 60 * 1000000LL;
Style general_style, reading_style;
constexpr const char *GENERAL_KEY = "style_general";
constexpr const char *READING_KEY = "style_read";

Style load_style(nvs_handle_t handle, const char *key, Style fallback) {
    uint8_t bits = 0;
    if (nvs_get_u8(handle, key, &bits) != ESP_OK || bits > 7) return fallback;
    return {bool(bits & 1), bool(bits & 2), bool(bits & 4)};
}
uint8_t idle_minutes = 0;
int64_t last_activity_us = 0;

bool valid_timeout(uint8_t minutes) {
    return std::find(auto_standby_options.begin(), auto_standby_options.end(), minutes) !=
           auto_standby_options.end();
}
bool pending = false;
bool shutdown_requested = false;
uint32_t requested_at = 0, generation = 0;
constexpr int held_pins[] = {sd_clk, sd_cmd, 20, 21, 22, 23, frontlight_cool, frontlight_warm};
void draw_shutdown_logo() {
    auto& display = M5.Display;
    const int x = display.width() / 2, y = display.height() / 2;
    display.fillCircle(x, y, 65, TFT_WHITE);
    // Leave a gap at the top of the ring for the power stroke.
    for (int degree = 36; degree <= 324; ++degree) {
        const float angle = degree * 0.017453293f;
        display.fillCircle(x + lroundf(42 * sinf(angle)), y - lroundf(42 * cosf(angle)), 5, TFT_BLACK);
    }
    display.fillRoundRect(x - 5, y - 52, 11, 53, 5, TFT_BLACK);
}

// Show feedback in the current page's status bar while the shutdown waits for
// I/O and network teardown. Only replace the centered title; the clock,
// indicators and any existing separator stay untouched.
void draw_shutdown_status_hint() {
    auto &display = M5.Display;
    const int width = display.width();
    const int height = app_status_bar::height;
    const int pixels = app_status_bar_layout::pixels;
    const auto indicators = shelf_status_bar::indicator_state();
    const auto clock = status_clock::text();
    const auto box = app_status_bar_layout::title(width, status_clock::right_edge(clock),
        indicators & shelf_status_bar::cell_visible,
        indicators & shelf_status_bar::bluetooth_visible,
        notification_icons::status_width(shelf_status_bar::notices(indicators)),
        shelf_status_bar::battery_extra());
    if (box.w <= 0) return;
    const std::string title = ui_locale::text(ui_locale::TextId::ShuttingDown);
    const auto label = app_status_bar::fit(title, box.w, pixels);
    const auto mode = display.getEpdMode();
    const auto dither = display.getDither();
    display.waitDisplay();
    display.startWrite();
    display.setEpdMode(lgfx::epd_mode_t::epd_text);
    display.setDither(false);
    display.fillRect(box.x, 0, box.w, height, TFT_WHITE);
    system_font::draw_on_background(display, label,
        width / 2 - system_font::measure(label, pixels) / 2,
        system_font::centered_y(label, app_status_bar_layout::center_y, pixels),
        pixels, TFT_BLACK, TFT_WHITE);
    display.display(box.x, 0, box.w, height);
    display.endWrite();
    display.waitDisplay();
    display.setEpdMode(mode);
    display.setDither(dither);
}

enum class StandbyImage { None, SystemWallpaper, ShutdownWallpaper, BookCover, EmbeddedCover };

// Complete the white waveform before drawing or restoring the page. Otherwise
// the asynchronous panel can merge the two submissions into a single frame.
void clear_for_standby() {
    auto &d = M5.Display;
    d.waitDisplay();
    d.startWrite();
    d.setDither(false);
    d.setEpdMode(lgfx::epd_mode_t::epd_quality);
    d.fillScreen(TFT_WHITE);
    d.display();
    d.endWrite();
    d.waitDisplay();
}

struct StandbyScreen {
    StandbyClock clock;
    static constexpr int panel_width = 1216, panel_height = 684;
    static constexpr size_t bytes = size_t(panel_width) * panel_height / 2;
    lgfx::Panel_EPD_2D *panel = static_cast<lgfx::Panel_EPD_2D *>(M5.Display.panel());
    std::unique_ptr<uint8_t, decltype(&heap_caps_free)> snapshot{nullptr, heap_caps_free};

    bool capture() {
        if (snapshot) return true;
        snapshot.reset(static_cast<uint8_t *>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
        if (snapshot && panel->copyPhysicalGrayscale4(snapshot.get(), bytes)) return true;
        snapshot.reset();
        return false;
    }

    void restore() {
        if (!snapshot) return;
        clear_for_standby();
        auto &display = M5.Display;
        display.startWrite();
        display.setEpdMode(lgfx::epd_mode_t::epd_quality);
        display.setDither(false);
        panel->writePhysicalGrayscale4(snapshot.get(), panel_width, panel_height, display.getRotation());
        display.display();
        display.endWrite();
        display.waitDisplay();
    }

#if CONFIG_MYPAPER_S31_CELLULAR
    notifications::Counts shown_notices{};
#endif
    bool snapshot_error = false;
    bool notices_above_clock = false;
    int shown_charge = -1;
    int shown_width = 0;
    int64_t charge_deadline = 0;
    std::unique_ptr<lgfx::rgb565_t, decltype(&heap_caps_free)> strip{nullptr, heap_caps_free};

    void refresh_notices(bool playback = false) {
        const auto battery = M5.Power.sample();
        const int charge = battery.charging() ? battery.level : -1;
        // Share minute ticks. Only arm a separate timer while charging
        // without a valid minute clock (e.g. date-only standby).
        charge_deadline = charge >= 0 && !(clock.displays_time() && clock.deadline())
            ? esp_timer_get_time() + US_PER_MINUTE : 0;
        int count = 0;
#if CONFIG_MYPAPER_S31_CELLULAR
        notifications::save_pending();
        const auto counts = notifications::counts();
        if (counts == shown_notices && charge == shown_charge) return;
        count = bool(counts.unread_sms) + bool(counts.missed_calls);
#else
        if (charge == shown_charge) return;
#endif
        if (!playback && !capture()) {
            if (!snapshot_error) ESP_LOGW(TAG, "standby notice skipped: page snapshot unavailable");
            snapshot_error = true;
            return;
        }
        auto &display = M5.Display;
        constexpr int item_width = 124, height = card::notice_height, charge_width = 144;
        const int width = item_width * count + (charge >= 0 ? charge_width : 0);
        const int x = (display.width() - width) / 2;
        const int cy = notices_above_clock ? 35 : display.height() / 3;
        const int y = cy - height / 2;
        const int dirty = std::max(width, shown_width);
        // Save just the untouched standby background, separate from the app snapshot.
        constexpr int span = 2 * item_width + charge_width;
        const int left_edge = (display.width() - span) / 2;
        if (!strip) {
            strip.reset(static_cast<lgfx::rgb565_t *>(heap_caps_malloc(
                span * height * sizeof(lgfx::rgb565_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
            if (!strip) return;
            display.readRect(left_edge, y, span, height, strip.get());
        }
        display.startWrite();
        display.setEpdMode(width < shown_width ? lgfx::epd_mode_t::epd_quality : lgfx::epd_mode_t::epd_text);
        display.setDither(false);
        if (width < shown_width) display.pushImage(left_edge, y, span, height, strip.get());
        if (width) display.fillRoundRect(x, y, width, height, 10, TFT_WHITE);
        int item_x = x;
#if CONFIG_MYPAPER_S31_CELLULAR
        const auto draw_item = [&](uint8_t kind, uint16_t count) {
            const auto label = std::to_string(count);
            constexpr int pixels = 30, icon_and_gap = 48;
            const int text_width = system_font::measure(label, pixels);
            const int left = item_x + (item_width - icon_and_gap - text_width) / 2;
            const auto &icon = kind == notification_icons::sms ? ui_icons::notice_sms : ui_icons::notice_call;
            draw_icon_1bpp(display, icon, left + 18, cy, TFT_BLACK, TFT_WHITE, 36, 36);
            system_font::draw_on_background(display, label, left + icon_and_gap,
                system_font::centered_y(label, cy, pixels), pixels, TFT_BLACK, TFT_WHITE);
            item_x += item_width;
        };
        if (counts.unread_sms) draw_item(notification_icons::sms, counts.unread_sms);
        if (counts.missed_calls) draw_item(notification_icons::call, counts.missed_calls);
        shown_notices = counts;
#endif
        if (charge >= 0) {
            const auto label = std::to_string(charge) + "%";
            constexpr int pixels = 32, gap = 32;
            const int left = item_x + (charge_width - gap - system_font::measure(label, pixels)) / 2;
            draw_icon_1bpp(display, ui_icons::charging, left + 10, cy, TFT_BLACK, TFT_WHITE, 20, 34);
            system_font::draw_on_background(display, label, left + gap,
                system_font::centered_y(label, cy, pixels), pixels, TFT_BLACK, TFT_WHITE);
        }
        display.display((display.width() - dirty) / 2, y, dirty, height);
        display.endWrite();
        display.waitDisplay();
        shown_charge = charge;
        shown_width = width;
        if (!width) strip.reset();
    }
};

#if CONFIG_MYPAPER_S31_CELLULAR
bool return_after_incoming_call = false;
#endif

bool enabled = false;
bool show_lyrics = false;
struct PlaybackScreen {
    bool active = false;
    bool dirty = false;
    bool duration_known = false;
    uint32_t displayed_ms = 0;
    std::string lyric;
    bool sleep_due = false;
    bool resume_allowed = false;
    uint32_t revision = 0;
    int64_t idle_since = 0;
    card::State shown = card::State::Playing;
    MediaInfo info;
    std::unique_ptr<StandbyScreen> notices;
    lgfx::epd_mode_t mode{};
    bool dither = false;
} media;

void consume_inputs() {
    auto &manager = ActivityManager::instance();
    manager.reset_input_context();
    keys::sync_context(manager.generation());
    touch_input_cancel_until_release();
    note_user_activity();
}

void paint_media(MediaPlayer &player, bool entering) {
    auto &d = M5.Display;
    const auto status = card::state(player);
    const bool changed = entering || media.revision != player.media_revision;
    if (changed) media.info = player.media_info();
    uint32_t elapsed = 0, duration = 0;
    const bool timed = !media.info.radio && audio_radio_get_file_timing(&elapsed, &duration) == ESP_OK;
    const bool known = timed && duration;
    const bool sync = show_lyrics && timed && status != card::State::Failed;
    const auto lyric = sync ? player.lyric_at(elapsed) : std::string_view{};
    const bool caption = changed || lyric != media.lyric;
    const bool buttons = changed || media.dirty || media.shown != status;
    // Align progress with each new line, with a bounded gap during instrumental passages.
    const bool tick = timed && known && status == card::State::Playing &&
                      (elapsed < media.displayed_ms || elapsed - media.displayed_ms >= 5000);
    if (!caption && !buttons && !tick && media.duration_known == known) return;
    if (caption) media.lyric = lyric;
    const bool wallpaper = entering && general_style.wallpaper && standby_wallpaper_enabled() &&
                           standby_wallpaper_prepare(d.width(), d.height());
    if (entering) clear_for_standby();
    d.startWrite();
    d.setDither(false);
    d.setEpdMode(entering || (changed && !media.info.cover.empty()) ?
        lgfx::epd_mode_t::epd_quality : lgfx::epd_mode_t::epd_text);
    if (entering) {
        if (!wallpaper || !standby_wallpaper_draw_media(d, d.width(), d.height()))
            d.fillScreen(TFT_WHITE);
        media.notices->clock.begin(general_style.time, general_style.date);
    }
    if (changed) card::frame(media.info, entering);
    if (caption) card::caption(media.info, media.lyric);
    card::progress(media.info.radio, status, elapsed, duration);
    if (buttons) card::buttons(status);
    media.displayed_ms = elapsed;
    if (entering) d.display();
    else if (caption) d.display(72, card::info_top, 540, buttons ? 277 : 171);
    else d.display(76, card::controls_top, 532, buttons ? 166 : 60);
    d.endWrite();
    if (entering) standby_wallpaper_release();
    media.resume_allowed = status == card::State::Playing || status == card::State::Connecting;
    media.shown = status;
    media.revision = player.media_revision;
    media.duration_known = known;
    media.dirty = false;
}

void enter_media(MediaPlayer &player) {
    media.active = player.standby_visible = true;
    media.mode = M5.Display.getEpdMode();
    media.dither = M5.Display.getDither();
    media.notices = std::make_unique<StandbyScreen>();
    frontlight_set_suspended(true);
    consume_inputs();
    paint_media(player, true);
}

void leave_media(MediaPlayer &player, bool redraw, bool restore_light = true) {
    player.standby_visible = false;
    M5.Display.waitDisplay();
    M5.Display.setEpdMode(media.mode);
    M5.Display.setDither(media.dither);
    media = {};
    consume_inputs();
    if (restore_light) frontlight_set_suspended(false);
    if (redraw) player.redraw_player();
}

bool try_media_entry(Activity &activity, bool manual) {
    if (!manual || !enabled || audio_radio_get_state() != AUDIO_PLAYBACK_PLAYING) return false;
    auto *player = activity.media_player();
    if (!player || !player->has_selection() || player->connecting() || player->start_failed) return false;
    pending = false;
    enter_media(*player);
    return true;
}

StandbyImage prepare_standby_image(const Activity &activity, bool shutting_down,
                                   int width, int height, int cover_top) {
    // A suspended/background reader must not affect another application's standby.
    if (!shutting_down) {
        const char *embedded = activity.standby_embedded_cover_path();
        if (embedded && *embedded &&
            reader_book_cover_prepare(embedded, width, height, &M5.Display, cover_top))
            return StandbyImage::EmbeddedCover;
        const char *custom = activity.standby_book_cover_path();
        if (custom && *custom && reader_book_cover_prepare(custom, width, height, &M5.Display))
            return StandbyImage::BookCover;
    }
    reader_book_cover_release();
    if (shutting_down)
        return shutdown_wallpaper_prepare(width, height) ? StandbyImage::ShutdownWallpaper : StandbyImage::None;
    return standby_wallpaper_enabled() && standby_wallpaper_prepare(width, height)
        ? StandbyImage::SystemWallpaper : StandbyImage::None;
}

void hold_pins(bool hold) {
    for (int pin : held_pins) {
        if (hold) gpio_hold_en(static_cast<gpio_num_t>(pin));
        else gpio_hold_dis(static_cast<gpio_num_t>(pin));
    }
}
// Single owner: standby UI task. No SD writes on background wakeups.
struct WakeTrace {
    const char *exit_reason = nullptr;
    const char *stage = "prepare";
    const char *timer = "none";
    int64_t start = 0, elapsed = 0, requested_us = 0, last_us = 0;
    unsigned attempts = 0, ticks = 0, sms = 0, srdy = 0, rejects = 0, shared = 0, park_retry = 0;
    unsigned causes = 0, short_waits = 0, short_retries = 0;
    int port1 = -1, irq = -1;
    int entry_irq = -1, entry_port1 = -1, entry_rtc_ctrl = -1;
    unsigned entry_retries = 0;
    esp_err_t last = ESP_OK;
    bool mark(const char *reason) { exit_reason = reason; return true; }
    void save(esp_err_t result) const {
        const char *reason = exit_reason ? exit_reason : (result == ESP_OK ? "unclassified" : "error");
        ESP_LOGI(TAG,"wake exit=%s stage=%s result=%s",reason,stage,esp_err_to_name(result));
#if 0
        constexpr char path[] = "/sdcard/s31-standby-wake.log";
        struct stat st{};
        const bool full = stat(path,&st)==0 && st.st_size>=128*1024;
        FILE *f = std::fopen(path,full ? "w" : "a");
        if (!f) { ESP_LOGW(TAG,"cannot open %s",path); return; }
        const auto utc=std::time(nullptr);
        const int written=std::fprintf(f,
            "unix=%lld exit=%s stage=%s result=%s elapsed_ms=%lld attempts=%u "
            "last_sleep=%s timer=%s requested_us=%lld slept_us=%lld causes=0x%x "
            "timer_bit=%d ext1_bit=%d gpio_bit=%d irq=%d port1=%d "
            "clock_wakes=%u sms_wakes=%u srdy=%u rejects=%u shared=%u park_retry=%u short_waits=%u short_retries=%u "
            "entry_irq=%d entry_port1=%d entry_rtc_ctrl=%d entry_retries=%u\n",
            (long long)utc,reason,stage,esp_err_to_name(result),(long long)(elapsed/1000),attempts,
            attempts ? esp_err_to_name(last) : "none",timer,(long long)requested_us,(long long)last_us,causes,
            !!(causes&(1U<<ESP_SLEEP_WAKEUP_TIMER)),!!(causes&(1U<<ESP_SLEEP_WAKEUP_EXT1)),
            !!(causes&(1U<<ESP_SLEEP_WAKEUP_GPIO)),irq,port1,ticks,sms,srdy,rejects,shared,park_retry,short_waits,short_retries,
            entry_irq,entry_port1,entry_rtc_ctrl,entry_retries);
        if (std::fclose(f)!=0 || written<0) ESP_LOGW(TAG,"cannot write %s",path);
#endif
    }
};
WakeTrace trace;
bool read_power(bool* down) {
    uint8_t ports[2];
    if (!m5::In_I2C.readRegister(io_address, 0, ports, 2, 100000)) return false;
    trace.port1 = ports[1];
    *down = (ports[1] & (1u << (power_key_io & 7))) == 0;
    return true;
}
bool power_pulse(bool high) {
    // Read/modify/write only P13 in output port 1; preserve touch reset,
    // Bluetooth power and every other output. Display/key I2C is idle here.
    constexpr uint8_t mask = 1u << (power_pulse_io & 7);
    return high ? m5::In_I2C.bitOn(io_address, 3, mask, 100000)
                : m5::In_I2C.bitOff(io_address, 3, mask, 100000);
}
esp_err_t cut_power() {
    constexpr uint8_t mask = 1u << (power_pulse_io & 7);
    // Set a low output latch before switching P13 to output (no spurious high).
    if (!power_pulse(false) || !m5::In_I2C.bitOff(io_address, 7, mask, 100000))
        return ESP_FAIL;
    ESP_LOGW(TAG, "hardware power-off: P13 15 pulses, high/low=100 ms");
    // IDF 6.1 Picolibc's fflush dereferences its FILE argument; fflush(NULL)
    // faults at address 0x14. Reading saves have already closed their files.
    // Flush only the two concrete console streams before pulsing the latch.
    if (stdout) std::fflush(stdout);
    if (stderr) std::fflush(stderr);
    // Normally power disappears during this sequence. Bound retries so a USB
    // powered board or broken power latch cannot get stuck forever.
    for (unsigned train = 0; train < 3; ++train) {
        for (unsigned pulse = 0; pulse < 15; ++pulse) {
            if (!power_pulse(true)) { power_pulse(false); return ESP_FAIL; }
            vTaskDelay(pdMS_TO_TICKS(100));
            if (!power_pulse(false)) { power_pulse(false); return ESP_FAIL; }
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    ESP_LOGE(TAG, "power remains on after pulse trains; returning to home");
    return ESP_ERR_TIMEOUT;
}
bool local_wake_pending(bool ext1_wake = false)
{
    const auto alarm = clock_alarm::wake_deadline_us();
    if (alarm && esp_timer_get_time() >= alarm && clock_alarm::wake_pending()) return trace.mark("alarm");
    const auto deadline = countdown::wake_deadline_us();
    if (deadline && esp_timer_get_time() >= deadline) return trace.mark("countdown");

    // TCA INT is shared. A low level only warrants checking the power key.
    if (ext1_wake || gpio_get_level(static_cast<gpio_num_t>(io_interrupt)) == 0) {
        bool down = false;
        if (read_power(&down) && down) return trace.mark("power_key");
        return clock_alarm::wake_pending() && trace.mark("alarm");
    }
    return false;
}

#if CONFIG_MYPAPER_S31_CELLULAR
bool phone_wake_pending() {
    return phone::busy() && trace.mark("phone_busy");
}

bool consume_sms_revision(uint32_t &revision)
{
    const auto received = sms::received_revision();
    if (received == revision) return false;
    revision = received;
    return true;
}

bool wait_for_sms_alert(uint32_t &revision)
{
    for (;;) {
        if (phone_wake_pending() || local_wake_pending()) return true;
        consume_sms_revision(revision);
        if (!sms::alert_pending()) return false;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

bool probe_sms_in_standby(uint32_t &revision)
{
    sms::request_mailbox_check();
    cellular_wake::unpark();
    const auto deadline = esp_timer_get_time() + 4500000;
    while (sms::mailbox_check_pending() && esp_timer_get_time() < deadline) {
        if (phone_wake_pending() || local_wake_pending()) return true;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return wait_for_sms_alert(revision);
}

#if CONFIG_MYPAPER_S31_CELLULAR_STANDBY_ACTIVE_TEST
void wait_for_active_cellular(StandbyScreen &screen)
{
    while (!phone_wake_pending() && !local_wake_pending()) {
        screen.clock.poll();
        screen.refresh_notices();
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}
#endif

bool check_cellular_wake(uint32_t &sms_before) {
    const auto started = esp_timer_get_time();
    const auto deadline = started + 1500000;
    const auto elapsed_ms = [started] { return long((esp_timer_get_time() - started) / 1000); };
    cellular_wake::unpark(deadline);
    for (;;) {
        if (phone_wake_pending()) {
            ESP_LOGI(TAG, "NT26 wake confirmed: call in %ld ms", elapsed_ms());
            return true;
        }
        if (consume_sms_revision(sms_before) || sms::alert_pending()) {
            ESP_LOGI(TAG, "NT26 SMS alert during standby");
            if (wait_for_sms_alert(sms_before)) return true;
            return sms::mailbox_check_pending() && probe_sms_in_standby(sms_before);
        }
        if (local_wake_pending()) return true;
        if (esp_timer_get_time() >= deadline) break;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    ESP_LOGI(TAG, "NT26 wake window expired in %ld ms", elapsed_ms());
    return false;
}
#endif

// Called once after leaving the standby loop while network_time_try_pause is held.
void correct_clock_after_sleep(int64_t elapsed_us)
{
    constexpr time_t valid_since = 1704067200; // Same UTC cutoff as S31SystemClock::begin.
    time_t utc;
    if (!M5.Rtc.readUtc(&utc) || utc < valid_since) {
        ESP_LOGW(TAG, "wake RTC invalid or unavailable, keeping system time");
        return;
    }
    const time_t now = std::time(nullptr);
    const int64_t delta = int64_t(utc) - now;
    // PCF8563 has whole-second resolution. Leave subsecond system time intact
    // when the difference can be explained by rounding or a clock tick.
    if (delta >= -1 && delta <= 1) return;

    // A stale RTC (e.g. failed write after SNTP) must not undo a valid clock.
    const int64_t tolerance = 5 + elapsed_us / 4000000;
    if (now >= valid_since && (delta > tolerance || delta < -tolerance)) {
        ESP_LOGW(TAG, "wake RTC implausible delta=%lld s, keeping system time",
                 static_cast<long long>(delta));
        return;
    }
    const timeval tv{utc, 0};
    if (settimeofday(&tv, nullptr) != 0) {
        ESP_LOGW(TAG, "wake RTC correction failed");
        return;
    }
    ESP_LOGI(TAG, "wake RTC -> system: correction=%lld s", static_cast<long long>(delta));
}

esp_err_t sleep_until_power(bool cellular, [[maybe_unused]] uint32_t sms_before,
                            [[maybe_unused]] StandbyScreen &screen) {
    const auto irq = static_cast<gpio_num_t>(io_interrupt);
    if (!esp_sleep_is_valid_wakeup_gpio(irq)) return ESP_ERR_NOT_SUPPORTED;
    gpio_config_t config{};
    config.pin_bit_mask = 1ULL << io_interrupt;
    config.mode = GPIO_MODE_INPUT;
    config.pull_up_en = GPIO_PULLUP_ENABLE;
    esp_err_t ret = gpio_config(&config);
    if (ret != ESP_OK) return ret;
    // Never drive key pins high as outputs: leave P17 and all other TCA
    // inputs in their normal mode. Other shared-INT edges are filtered below.
    // Reading both TCA ports acknowledges shared INT. Allow the line to
    // settle before treating it as an active wake source.
    constexpr unsigned max_entry_retries = 5;
    for (;;) {
        bool down = false;
        const bool read_ok = read_power(&down);
        trace.irq = gpio_get_level(irq);
        if (!trace.entry_retries) {
            trace.entry_irq = trace.irq;
            trace.entry_port1 = trace.port1;
        }
        if (read_ok && down) { trace.mark("entry_power"); return ESP_OK; }
        if (clock_alarm::wake_pending()) { trace.mark("alarm"); return ESP_OK; }
        const auto deadline = countdown::wake_deadline_us();
        if (deadline && esp_timer_get_time() >= deadline) { trace.mark("countdown"); return ESP_OK; }
#if CONFIG_MYPAPER_S31_CELLULAR
        if (cellular && phone_wake_pending()) return ESP_OK;
#endif
        if (read_ok && trace.irq) break;
        if (trace.entry_retries >= max_entry_retries) {
            if (!read_ok) { trace.mark("entry_i2c"); return ESP_ERR_INVALID_STATE; }
            // Still asserted: keep EXT1 enabled and use the normal shared
            // interrupt / sleep-reject path, never mask the power key.
            break;
        }
        if (read_ok && !(trace.port1 & (1u << (rtc_interrupt_io & 7))) &&
            trace.entry_rtc_ctrl < 0 && M5.Rtc.isEnabled()) {
            uint8_t ctrl = 0;
            if (m5::In_I2C.readRegister(rtc_address, 0x01, &ctrl, 1, 100000)) {
                trace.entry_rtc_ctrl = ctrl;
                // PCF8563 AF + AIE. Never clear an alarm armed for this sleep.
                if ((ctrl & 0x0a) == 0x0a && !clock_alarm::wake_deadline_us())
                    M5.Rtc.clearWakeAlarm();
            }
        }
        ++trace.entry_retries;
        vTaskDelay(1);
    }
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
#if CONFIG_MYPAPER_S31_CELLULAR
    auto next_sms_check = esp_timer_get_time() + sms::mailbox_check_interval_us;
#endif
    constexpr int64_t min_sleep_us = 20000;
    unsigned consecutive_short_errors = 0;
    for (;;) {
        [[maybe_unused]] const bool minute_changed = screen.clock.refresh();
#if CONFIG_MYPAPER_S31_CELLULAR
        if (cellular && phone_wake_pending()) return ESP_OK;
#endif
        screen.refresh_notices();
        if (M5.Power.configuring()) return ESP_OK;
#if CONFIG_MYPAPER_S31_CELLULAR
        if (cellular) {
            // Share the minute wake even if SRDY woke us first. Keep the
            // independent deadline for hidden/invalid clocks and time jumps.
            if (minute_changed || esp_timer_get_time() >= next_sms_check) {
                if (probe_sms_in_standby(sms_before)) return ESP_OK;
                next_sms_check = esp_timer_get_time() + sms::mailbox_check_interval_us;
            }
            // GPIO wake preserves the digital SRDY interrupt and pad setup.
            // Keep the existing RTC EXT1 source for the TCA power key.
            const bool parked = cellular_wake::park();
            if (phone_wake_pending() || local_wake_pending()) return ESP_OK;
            if (consume_sms_revision(sms_before) || sms::alert_pending()) {
                if (wait_for_sms_alert(sms_before) ||
                    (sms::mailbox_check_pending() && probe_sms_in_standby(sms_before))) return ESP_OK;
                continue;
            }
            if (!parked) {
                ++trace.park_retry;
                if (!cellular_wake::requested_for_standby()) {
                    // The modem went offline. Fall back to power-key standby.
                    cellular = false;
                } else {
                    vTaskDelay(pdMS_TO_TICKS(50));
                }
                continue;
            }
        }
#endif
        const auto timer_deadline = clock_alarm::earlier(countdown::wake_deadline_us(),
                                                         clock_alarm::wake_deadline_us());
        auto wake_deadline = timer_deadline;
        bool sms_timer = false;
#if CONFIG_MYPAPER_S31_CELLULAR
        if (cellular && (!timer_deadline || next_sms_check < timer_deadline)) {
            wake_deadline = next_sms_check;
            sms_timer = true;
        }
#endif
        // A display tick must never postpone a real alarm, countdown or SMS check.
        const auto display_tick = clock_alarm::earlier(screen.clock.deadline(), screen.charge_deadline);
        const bool clock_timer = display_tick && (!wake_deadline || display_tick < wake_deadline);
        if (clock_timer) {
            wake_deadline = display_tick;
            sms_timer = false;
        }
        // Check before enabling any wake source. A minute boundary can pass
        // while parking the modem, and a short wait needs no sleep setup.
        const int64_t left = wake_deadline - esp_timer_get_time();
        if (wake_deadline && left < min_sleep_us) {
            ++trace.short_waits;
            if (left > 0) vTaskDelay(1);
            if (local_wake_pending()) return ESP_OK;
            continue;
        }
        if (cellular) {
            trace.stage="gpio_setup";
            ret = esp_sleep_enable_gpio_wakeup();
            if (ret != ESP_OK) break;
        }
        trace.stage="ext1_setup";
        ret = esp_sleep_enable_ext1_wakeup_io(1ULL << io_interrupt, ESP_EXT1_WAKEUP_ANY_LOW);
        if (ret != ESP_OK) break;
        trace.stage="timer_setup";
        trace.timer=clock_timer ? (display_tick == screen.charge_deadline ? "charge" :
            screen.clock.displays_time() ? "minute" : "midnight") : sms_timer ? "sms" : !wake_deadline ? "none" :
            wake_deadline==clock_alarm::wake_deadline_us() ? "alarm" : "countdown";
        trace.requested_us=0;
        if (wake_deadline) {
            trace.requested_us=left;
            ret = esp_sleep_enable_timer_wakeup(left);
            if (ret != ESP_OK) break;
        }
        hold_pins(true); // Keep SD powered/mounted; retain idle bus levels.
        std::fflush(stdout);
        trace.stage="sleep";
        ++trace.attempts;
        const auto before=esp_timer_get_time();
        ret = esp_light_sleep_start();
        const auto causes = esp_sleep_get_wakeup_causes();
        trace.last_us=esp_timer_get_time()-before;
        trace.last=ret;
        trace.causes=causes;
        if (ret==ESP_ERR_SLEEP_REJECT) ++trace.rejects;
        if (ret==ESP_OK && (causes & (1U << ESP_SLEEP_WAKEUP_TIMER))) {
            if (clock_timer) ++trace.ticks;
            if (sms_timer) ++trace.sms;
        }
        hold_pins(false);
        esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_EXT1);
        if (cellular) esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_GPIO);
        if (wake_deadline) esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
        rtc_gpio_hold_dis(irq);
        rtc_gpio_deinit(irq);
        gpio_config(&config);
        trace.irq=gpio_get_level(irq);
        if (clock_alarm::wake_pending()) { trace.mark("alarm"); return ESP_OK; }
#if CONFIG_MYPAPER_S31_CELLULAR
        if (cellular && ((ret == ESP_OK && (causes & (1U << ESP_SLEEP_WAKEUP_GPIO))) ||
                         (ret == ESP_ERR_SLEEP_REJECT &&
                          gpio_get_level(static_cast<gpio_num_t>(modem_srdy)) == 0))) {
            ++trace.srdy;
            ESP_LOGI(TAG, "NT26 SRDY wake: checking call and SMS");
            if (check_cellular_wake(sms_before)) return ESP_OK;
            // Ordinary network traffic may also assert SRDY. Leave the
            // frontlight and wallpaper in their standby state in this case.
            continue;
        }
#endif
        // IDF aliases TOO_SHORT_SLEEP_DURATION to INVALID_ARG. Retry only
        // timed sleep entry, never a setup failure or an invalid untimed sleep.
        if (wake_deadline && ret == ESP_ERR_SLEEP_TOO_SHORT_SLEEP_DURATION) {
            if (local_wake_pending()) return ESP_OK;
            if (++consecutive_short_errors > 3) break;
            ++trace.short_retries;
            vTaskDelay(1);
            continue;
        }
        consecutive_short_errors = 0;
        if (ret != ESP_OK && ret != ESP_ERR_SLEEP_REJECT) break;
        if (ret == ESP_OK && wake_deadline && (causes & (1U << ESP_SLEEP_WAKEUP_TIMER))) {
#if CONFIG_MYPAPER_S31_CELLULAR
            if (sms_timer) {
                next_sms_check = esp_timer_get_time();
                continue;
            }
#endif
            if (clock_timer) {
                if (local_wake_pending((causes & (1U << ESP_SLEEP_WAKEUP_EXT1)) != 0)) return ESP_OK;
                continue;
            }
            // An early internal timer may have been rearmed against the external RTC.
            if (clock_alarm::wake_deadline_us() && !local_wake_pending()) continue;
            if (!trace.exit_reason) trace.mark("timer_exit");
            ESP_LOGI(TAG, "countdown timer wake");
            return ESP_OK;
        }
        if (local_wake_pending((causes & (1U << ESP_SLEEP_WAKEUP_EXT1)) != 0)) return ESP_OK;

        // Leave the displayed standby page in place while a shared interrupt
        // is still asserted. Wait before retrying the level-triggered sleep.
        const bool shared_irq_low = gpio_get_level(irq) == 0;
        if (shared_irq_low) ++trace.shared;
        if (shared_irq_low || ret == ESP_ERR_SLEEP_REJECT) vTaskDelay(pdMS_TO_TICKS(50));
    }
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_EXT1);
    if (cellular) esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_GPIO);
    return ret;
}
}

void init() {
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
        uint8_t value = 0;
        enabled = nvs_get_u8(handle, "media", &value) == ESP_OK && value == 1;
        show_lyrics = nvs_get_u8(handle, "lyrics", &value) == ESP_OK && value == 1;
        // Leave legacy flags unchanged so an unedited profile keeps the
        // pre-upgrade choices even after the other profile has been saved.
        Style legacy;
        legacy.wallpaper = nvs_get_u8(handle, "show_bg", &value) != ESP_OK || value != 0;
        legacy.time = nvs_get_u8(handle, "show_time", &value) != ESP_OK || value != 0;
        legacy.date = nvs_get_u8(handle, "show_date", &value) != ESP_OK || value != 0;
        general_style = load_style(handle, GENERAL_KEY, legacy);
        reading_style = load_style(handle, READING_KEY, legacy);
        uint8_t minutes = 0;
        if (nvs_get_u8(handle, NVS_AUTO_MINUTES, &minutes) == ESP_OK && valid_timeout(minutes))
            idle_minutes = minutes;
        nvs_close(handle);
    }
    note_user_activity();
}

uint8_t auto_standby_minutes() { return idle_minutes; }

esp_err_t set_auto_standby_minutes(uint8_t minutes) {
    if (!valid_timeout(minutes)) return ESP_ERR_INVALID_ARG;
    if (minutes == idle_minutes) return ESP_OK;
    nvs_handle_t handle;
    esp_err_t result = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (result != ESP_OK) return result;
    result = nvs_set_u8(handle, NVS_AUTO_MINUTES, minutes);
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    if (result == ESP_OK) {
        idle_minutes = minutes;
        note_user_activity();
    }
    return result;
}

void note_user_activity() { last_activity_us = esp_timer_get_time(); }

Style style(Profile profile) {
    return profile == Profile::Reading ? reading_style : general_style;
}

esp_err_t set_style(Profile profile, Style value) {
    const bool reading = profile == Profile::Reading;
    const uint8_t bits = (value.wallpaper ? 1 : 0) | (value.time ? 2 : 0) | (value.date ? 4 : 0);
    nvs_handle_t handle;
    auto result = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (result != ESP_OK) return result;
    result = nvs_set_u8(handle, reading ? READING_KEY : GENERAL_KEY, bits);
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    if (result == ESP_OK) (reading ? reading_style : general_style) = value;
    return result;
}

bool playback_enabled() { return enabled; }
bool lyrics_enabled() { return show_lyrics; }

static esp_err_t save_flag(const char *key, bool &setting, bool value) {
    if (value == setting) return ESP_OK;
    nvs_handle_t handle;
    auto result = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (result != ESP_OK) return result;
    result = nvs_set_u8(handle, key, value);
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    if (result == ESP_OK) setting = value;
    return result;
}

esp_err_t set_playback_enabled(bool value) { return save_flag("media", enabled, value); }
esp_err_t set_lyrics_enabled(bool value) { return save_flag("lyrics", show_lyrics, value); }

bool playing_standby() { return media.active; }

void handle_media_tap(int x, int y) {
    auto *activity = ActivityManager::instance().current();
    auto *player = activity ? activity->media_player() : nullptr;
    MediaPlayer::Action action;
    if (!player || !player->standby_visible || shutdown_requested || !card::hit(x,y,action)) return;
    if (player->connecting() && action == MediaPlayer::Action::Toggle) return;
    player->media_control(action);
    const auto status = card::state(*player);
    media.resume_allowed = status == card::State::Playing || status == card::State::Connecting;
    media.dirty = true;
    media.idle_since = 0;
}

void interrupt_for_call() {
    if (!media.active) return;
    auto *player = ActivityManager::instance().current()->media_player();
    if (!player) return;
    player->returning_from_call = true;
    player->resume_after_call = media.resume_allowed;
    if (audio_radio_get_state() == AUDIO_PLAYBACK_PLAYING && !player->connecting())
        audio_radio_pause();
    pending = shutdown_requested = false;
    leave_media(*player, false);
}

// Runs after the foreground loop has drained worker results. No Activity pointer
// survives a stack change, including leaving the call screen via Home.
bool service_media() {
    auto &manager = ActivityManager::instance();
    auto *activity = manager.current();
    auto *player = activity ? activity->media_player() : nullptr;
    if (!player) return false;
#if CONFIG_MYPAPER_S31_CELLULAR
    if (player->returning_from_call) {
        const auto call = phone::snapshot();
        if (call.phase != phone::Phase::Idle || !activity->can_standby() ||
            manager.is_blocked() || M5.Display.displayBusy() || player->connecting()) return false;
        if (s31_call_audio::ringtone_playing()) s31_call_audio::stop_ringtone();
        player->returning_from_call = false;
        if (player->resume_after_call &&
            audio_radio_get_state() != AUDIO_PLAYBACK_PLAYING)
            player->media_control(MediaPlayer::Action::Toggle);
        if (call.missed) enter_media(*player);
        else player->redraw_player();
        return true;
    }
#endif
    if (!media.active) return false;
    if (pending && !shutdown_requested) {
        pending = false;
        leave_media(*player, true);
        return true;
    }
    const auto status = card::state(*player);
    const auto now = esp_timer_get_time();
    if (status == card::State::Playing || status == card::State::Connecting)
        media.idle_since = 0;
    else if (!media.idle_since || status != media.shown)
        media.idle_since = now;
    const bool expired = media.idle_since && now - media.idle_since >= US_PER_MINUTE;
    media.sleep_due = expired || shutdown_requested;
    if (media.sleep_due) return false;
    if (!M5.Display.displayBusy()) {
        media.notices->clock.poll();
        paint_media(*player, false);
        if (!M5.Display.displayBusy()) media.notices->refresh_notices(true);
    }
    return false;
}

void request() {
    if (bluetooth_firmware::busy()) return;
    if (shutdown_requested) return;
    if (pending) { pending = false; ESP_LOGI(TAG, "pending standby cancelled"); return; }
    pending = true;
    generation = ActivityManager::instance().generation();
    requested_at = lgfx::millis();
    ESP_LOGI(TAG, "standby requested; waiting for display/background I/O");
}
void request_shutdown() {
    if (bluetooth_firmware::busy()) return;
    pending = shutdown_requested = true;
    generation = ActivityManager::instance().generation();
    requested_at = lgfx::millis();
    ESP_LOGW(TAG, "shutdown requested; waiting for safe I/O boundary");
}
bool service() {
    if (bluetooth_firmware::busy()) {
        note_user_activity();
        return false;
    }
    const bool already_ringing = clock_alarm::ringing();
    if (clock_alarm::service()) {
        note_user_activity();
        if (pending && (already_ringing || shutdown_requested)) {
            clock_alarm::stop();
            if (!shutdown_requested) pending = false;
            return false;
        }
        // A standby request queued before the first alarm pulse is not dismissal.
        pending = false;
        auto *current = ActivityManager::instance().current();
        if (media.active && current && current->media_player()) {
            leave_media(*current->media_player(), true);
            return true;
        }
#if CONFIG_MYPAPER_S31_CELLULAR
        if (phone::busy()) return false;
#endif
        clock_alarm::show_alert();
        return false;
    }
    if (service_media()) return true;
    if (media.active && !media.sleep_due) return false;
    bool missed_call_return = false;
#if CONFIG_MYPAPER_S31_CELLULAR
    if (return_after_incoming_call) {
        const auto call = phone::snapshot();
        if (call.phase == phone::Phase::Idle) {
            missed_call_return = call.missed;
            return_after_incoming_call = call.missed;
        }
    }
#endif
    const bool automatic = !pending && !missed_call_return && !media.sleep_due;
    if (countdown::alert_active()) {
        if (automatic) note_user_activity();
        else countdown::silence();
        return false;
    }
    if (automatic) {
        if (idle_minutes == 0) return false;
        if (keys::input_active() || audio_radio_get_state() == AUDIO_PLAYBACK_PLAYING) {
            note_user_activity();
            return false;
        }
        if (esp_timer_get_time() - last_activity_us < idle_minutes * US_PER_MINUTE) return false;
    }
    auto& manager = ActivityManager::instance();
    if (!media.active && pending && (manager.generation() != generation || uint32_t(lgfx::millis()-requested_at) > 15000)) {
        pending = false;
        shutdown_requested = false;
        ESP_LOGW(TAG, "power action cancelled: activity changed or background remained busy");
        return false;
    }
#if CONFIG_MYPAPER_S31_CELLULAR
    if (phone::busy()) {
        if (media.active) return false;
        if (automatic) note_user_activity();
        else phone::hangup();
        return false;
    }
#endif
    if (manager.is_blocked() || M5.Display.displayBusy() || touch_input_needs_fast_poll()
        || M5.Power.configuring() || !manager.can_standby() || control_center_radio_busy()
        || wifi_setting_background_busy() || network_time_busy()) return false;
    auto* activity = manager.current();
    if (!activity) { pending = false; return false; }
    if (!media.active && try_media_entry(*activity, pending && !shutdown_requested)) return true;
    if (!network_time_try_pause()) return false;
    struct TimeResume { ~TimeResume() { network_time_resume(); } } time_resume;
    // Keep the light off throughout the transition, including any redraw.
    struct MediaTransition {
        bool active;
        ~MediaTransition() { if (active) frontlight_set_suspended(false); }
    } transition{media.active};
    if (transition.active) {
        leave_media(*activity->media_player(), false, false);
    }
    const bool shutting_down = shutdown_requested;
    pending = shutdown_requested = false;
#if CONFIG_MYPAPER_S31_CELLULAR
    return_after_incoming_call = false;
#endif
    if (automatic) ESP_LOGI(TAG, "automatic standby after %u idle minutes", unsigned(idle_minutes));
    const bool prepared = activity->prepare_standby();
    if (transition.active) {
        activity->media_player()->redraw_player();
        M5.Display.waitDisplay();
    }
    if (!prepared) {
        ESP_LOGW(TAG, "power action cancelled: application I/O could not be stopped safely");
        return true; // Keep Wi-Fi/netif alive for the unfinished application.
    }
    const Style active_style = style(!shutting_down && activity->uses_reading_standby()
                                     ? Profile::Reading : Profile::General);
    activity->on_standby_enter(); // Pause reading clocks; do not count sleep.
    if (!keys::pause_for_sleep()) {
        activity->on_standby_resume();
        ESP_LOGW(TAG, "standby cancelled: key worker did not become idle");
        return true;
    }
    if (!touch_input_pause_for_sleep()) {
        keys::resume_after_sleep();
        activity->on_standby_resume();
        ESP_LOGW(TAG, "standby cancelled: touch sampler did not become idle");
        return true;
    }
    struct TouchResume {
        ~TouchResume() { touch_input_resume_after_sleep(); }
    } touch_resume;
    if (shutting_down) draw_shutdown_status_hint();
    const bool wifi_enabled = wifi_setting_is_enabled();
    const bool wifi_connected = wifi_setting_is_connected();
    const auto bluetooth_mode = bluetooth_audio_mode();
    const bool bluetooth_enabled = bluetooth_mode != BLUETOOTH_AUDIO_LOCAL;
    const auto restore_bluetooth = [bluetooth_mode] {
        if (bluetooth_mode == BLUETOOTH_AUDIO_LOCAL || bluetooth_radio_is_enabled()) return;
        if (xTaskCreate([](void *context) {
                const auto mode = static_cast<bluetooth_audio_mode_t>(reinterpret_cast<uintptr_t>(context));
                const auto result = bluetooth_audio_set_mode(mode);
                if (result != ESP_OK) ESP_LOGW(TAG, "Bluetooth resume failed: %s", esp_err_to_name(result));
                vTaskDelete(nullptr);
            }, "bt_resume", 4096, reinterpret_cast<void *>(uintptr_t(bluetooth_mode)), 4, nullptr) != pdPASS) {
            ESP_LOGW(TAG, "Bluetooth resume task unavailable");
        }
    };
    bool keep_cellular = false;
    uint32_t sms_before = 0;
#if CONFIG_MYPAPER_S31_CELLULAR
    const auto call_revision = phone::snapshot().revision;
    sms_before = sms::received_revision();
    keep_cellular = !shutting_down && cellular_wake::requested_for_standby();
#endif
    // The normal standby/shutdown path releases NT26 tasks and UHCI.
    esp_err_t ret = keep_cellular ? ESP_OK : cellular_network_suspend();
    if (ret == ESP_OK && wifi_enabled) ret = wifi_setting_deinit(false);
    if (ret == ESP_OK && bluetooth_enabled) ret = bluetooth_radio_set_enabled(false);
    StandbyScreen screen;
    const auto old_mode = M5.Display.getEpdMode();
    const bool old_dither = M5.Display.getDither();
    bool wallpaper_shown = false;
    const bool clock_page = ret == ESP_OK && !shutting_down && (active_style.time || active_style.date) &&
                            M5.Display.width() == 684 && M5.Display.height() == 1216;
    const int cover_top = clock_page ? StandbyClock::content_top(active_style.time, active_style.date) : 0;
    const bool shutdown_logo = ret == ESP_OK && shutting_down && display_preferences::enabled(display_preferences::logo);
    const bool use_wallpaper = shutting_down ? display_preferences::enabled(display_preferences::wallpaper)
                                             : active_style.wallpaper;
    const auto image = ret == ESP_OK && use_wallpaper
        ? prepare_standby_image(*activity, shutting_down, M5.Display.width(), M5.Display.height(), cover_top)
        : StandbyImage::None;
    const bool is_cover = image == StandbyImage::BookCover || image == StandbyImage::EmbeddedCover;
    if (image != StandbyImage::None || clock_page || shutdown_logo) {
        if (shutting_down || screen.capture()) {
            if (!shutting_down) clear_for_standby();
            M5.Display.startWrite();
            M5.Display.setEpdMode(lgfx::epd_mode_t::epd_quality);
            M5.Display.setDither(false);
            if (is_cover)
                wallpaper_shown = reader_book_cover_draw(M5.Display, M5.Display.width(), M5.Display.height());
            else if (image == StandbyImage::ShutdownWallpaper)
                wallpaper_shown = shutdown_wallpaper_draw(M5.Display, M5.Display.width(), M5.Display.height());
            else if (image == StandbyImage::SystemWallpaper)
                wallpaper_shown = standby_wallpaper_draw(M5.Display, M5.Display.width(), M5.Display.height());
#if CONFIG_MYPAPER_S31_CELLULAR
            screen.notices_above_clock = wallpaper_shown && image == StandbyImage::EmbeddedCover && clock_page;
#endif
            if (clock_page) {
                if (!wallpaper_shown) M5.Display.fillScreen(TFT_WHITE);
                screen.clock.begin(active_style.time, active_style.date);
            }
            if (shutdown_logo) {
                if (!wallpaper_shown) M5.Display.fillScreen(TFT_WHITE);
                draw_shutdown_logo();
            }
            if (wallpaper_shown || clock_page || shutdown_logo) M5.Display.display();
            M5.Display.endWrite();
            M5.Display.waitDisplay();
        } else {
            ESP_LOGW(TAG, "wallpaper skipped: page snapshot unavailable");
        }
    }
    reader_book_cover_release();
    standby_wallpaper_release();
    shutdown_wallpaper_release();
    if (ret == ESP_OK && shutting_down) {
        countdown::reset();
        frontlight_set_suspended(true);
        screen.snapshot.reset(); // No return to the old activity after closing apps.
        const bool resume_reading = bookshelf_preferences::load().resume_on_boot;
        if (resume_reading && resume_book_store(nullptr) == ESP_OK)
            activity->save_shutdown_resume();
        manager.close_apps_for_shutdown(); // Save local progress and reading time.
        M5.Display.waitDisplay();
        ret = cut_power();
        // Reaching here means the supply stayed on or an I2C/save error occurred.
        // Keep the device usable; no misleading reboot or fake shutdown.
        if (resume_reading) resume_book_store(nullptr);
        M5.Display.setEpdMode(old_mode);
        M5.Display.setDither(old_dither);
        frontlight_set_suspended(false);
        touch_input_cancel_until_release();
        keys::resume_after_sleep();
        cellular_network_resume();
        restore_bluetooth();
        if (manager.current()) manager.current()->on_show();
        if (wifi_connected || wifi_setting_get_power_mode() == WIFI_SETTING_POWER_ALWAYS_ON)
            wifi_setting_resume_saved_async();
        else if (wifi_enabled) wifi_setting_init();
        ESP_LOGE(TAG, "shutdown returned: %s", esp_err_to_name(ret));
        return true;
    }
    trace = {};
    trace.start=esp_timer_get_time();
    bool data_paused = false;
    if (ret == ESP_OK) {
        clock_alarm::begin_sleep();
        frontlight_set_suspended(true); // No NVS write and no user-level change.
#if CONFIG_MYPAPER_S31_CELLULAR_STANDBY_ACTIVE_TEST
        if (keep_cellular) {
            ESP_LOGI(TAG, "enter active cellular standby test: normal modem polling, frontlight=off");
            wait_for_active_cellular(screen);
        } else
#endif
        {
            // Pause IP only, retaining AT across internal clock and SMS wakes.
            if (keep_cellular && wifi_setting_get_network_mode() == WIFI_SETTING_NETWORK_CELLULAR) {
                const auto result = cellular_network_pause_data(1000);
                data_paused = result == ESP_OK;
                if (!data_paused)
                    ESP_LOGW(TAG, "standby data pause failed: %s; keeping modem online", esp_err_to_name(result));
            }
            ESP_LOGI(TAG, "enter light sleep wallpaper=%d source=%s frontlight=off nt26_wake=%d",
                wallpaper_shown, wallpaper_shown ? (is_cover ? "book-cover" : "system") : "none",
                keep_cellular);
            const auto started = esp_timer_get_time();
            trace.stage="entry";
            ret = sleep_until_power(keep_cellular, sms_before, screen);
            if (ret == ESP_OK) correct_clock_after_sleep(esp_timer_get_time() - started);
        }
        clock_alarm::end_sleep();
    }
#if CONFIG_MYPAPER_S31_CELLULAR
    if (keep_cellular) {
        const auto call = phone::snapshot();
        return_after_incoming_call = ret == ESP_OK && call.revision != call_revision &&
            call.incoming && (call.phase != phone::Phase::Idle || call.missed);
        cellular_wake::unpark();
    }
#endif
    // Restore on both normal wake and sleep setup failure.
    if (data_paused) cellular_network_resume_data();
    trace.elapsed=esp_timer_get_time()-trace.start;
    screen.restore();
    M5.Display.setEpdMode(old_mode);
    M5.Display.setDither(old_dither);
    frontlight_set_suspended(false);
    touch_input_cancel_until_release();
    keys::resume_after_sleep(); // Swallow the wake key until its release.
    cellular_network_resume();
    restore_bluetooth();
    M5.Power.resume();
    activity->on_standby_resume();
    if (wifi_connected || wifi_setting_get_power_mode() == WIFI_SETTING_POWER_ALWAYS_ON)
        wifi_setting_resume_saved_async();
    else if (wifi_enabled) wifi_setting_init();
    trace.save(ret);
    ESP_LOGI(TAG, "standby returned: %s; previous page/brightness restored", esp_err_to_name(ret));
    return true;
}
}
