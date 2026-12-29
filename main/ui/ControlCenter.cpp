#include "ui/ControlCenter.h"
#include "activities/ActivityManager.h"
#include "audio/audio_radio.h"
#include "frontlight/frontlight.h"
#include "ui/FrontlightControls.h"
#include "ui/BatteryStatus.h"
#include "ui/HeaderLayout.h"
#include "ui/SystemFont.h"
#include "ui/UiLocale.h"
#include "ui/icon_bitmap_1bpp.h"
#include "ui/UiIconData.h"
#include <string>
#include <cstring>
#include "boards/MyPaperS31/BluetoothRadio.h"
#if CONFIG_IDF_TARGET_ESP32S31
#include "boards/MyPaperS31/BluetoothFirmware.h"
#endif
#include "modem/cellular_network.h"
#include "wifi/wifi_setting.h"
#include <M5Unified.h>
#include <lgfx/v1/platforms/esp32/Panel_EPD_2D.hpp>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <nvs.h>
#include <algorithm>
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <sdkconfig.h>
#if CONFIG_IDF_TARGET_ESP32S31
#include "boards/MyPaperS31/StandbyS31.h"
#include <esp_wifi.h>
#if CONFIG_MYPAPER_S31_CELLULAR
#include "boards/MyPaperS31/cellular/PhoneCallS31.h"
#endif
#endif

namespace {
bool pending = false;
uint32_t pending_generation = 0;

enum class Radio { Wifi, Bluetooth, Data, Airplane, Count };
constexpr unsigned radio_count = unsigned(Radio::Count);
constexpr unsigned job_shift = 2 * radio_count;
std::atomic<Radio> radio_job{Radio::Count};

bool radio_available(Radio radio) {
#if CONFIG_IDF_TARGET_ESP32S31
    if (radio == Radio::Airplane) return !wifi_setting_uplink_busy();
    if (wifi_setting_airplane_mode()) return false;
    if (radio == Radio::Bluetooth) return bluetooth_radio_available();
    if (wifi_setting_uplink_busy()) return false;
    if (radio == Radio::Wifi) return true;
    if (radio == Radio::Data) return cellular_network_available();
#else
    (void)radio;
#endif
    return false;
}

bool radio_enabled(Radio radio) {
    const auto mode = wifi_setting_get_network_mode();
    switch (radio) {
        case Radio::Wifi: return mode == WIFI_SETTING_NETWORK_WIFI;
        case Radio::Bluetooth: return bluetooth_radio_is_enabled();
        case Radio::Data: return mode == WIFI_SETTING_NETWORK_CELLULAR;
        case Radio::Airplane: return wifi_setting_airplane_mode();
        default: return false;
    }
}

unsigned radio_state() {
    unsigned state = unsigned(radio_job.load()) << job_shift;
    for (int i = 0; i < int(Radio::Count); ++i) {
        const auto radio = Radio(i);
        if (radio_enabled(radio)) state |= 1u << i;
        if (radio_available(radio)) state |= 1u << (i + radio_count);
    }
    return state;
}

void toggle_radio(Radio radio) {
    if (!radio_available(radio)) return;
    Radio idle = Radio::Count;
    if (!radio_job.compare_exchange_strong(idle, radio)) return;
    const auto result = xTaskCreate([](void *) {
        const auto radio = radio_job.load();
        const bool enabled = !radio_enabled(radio);
        esp_err_t result;
        if (radio == Radio::Airplane)
            result = wifi_setting_set_airplane_mode(enabled);
        else if (radio == Radio::Bluetooth)
            result = bluetooth_radio_set_enabled(enabled);
        else
            result = wifi_setting_set_uplink_enabled(radio == Radio::Wifi ? WIFI_SETTING_NETWORK_WIFI
                                                                          : WIFI_SETTING_NETWORK_CELLULAR, enabled);
        if (result != ESP_OK) ESP_LOGW("CONTROL_CENTER", "wireless toggle failed: %s", esp_err_to_name(result));
        radio_job.store(Radio::Count);
        vTaskDelete(nullptr);
    }, "cc_wireless", 6144, nullptr, 4, nullptr);
    if (result != pdPASS) {
        radio_job.store(Radio::Count);
        ESP_LOGW("CONTROL_CENTER", "could not start wireless control task");
    }
}

constexpr uint8_t swipe_flag = 1, memory_flag = 2;
uint8_t preferences = swipe_flag | memory_flag;

esp_err_t save_preference(uint8_t flag, bool enabled) {
    const uint8_t next = enabled ? preferences | flag : preferences & ~flag;
    if (next == preferences) return ESP_OK;
    nvs_handle_t handle;
    auto result = nvs_open("system_ui", NVS_READWRITE, &handle);
    if (result != ESP_OK) return result;
    result = nvs_set_u8(handle, "control_center", next);
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    if (result == ESP_OK) preferences = next;
    return result;
}

class ControlCenter final : public Activity {
    using Kind = frontlight_controls::Kind;
public:
    ~ControlCenter() override { save(); heap_caps_free(_snapshot); }
    bool capture() {
        auto* panel = static_cast<lgfx::Panel_EPD_2D*>(M5.Display.getPanel());
        const auto cfg = panel->config();
        _width = cfg.panel_width; _height = cfg.panel_height;
        _rotation = M5.Display.getRotation();
        const size_t bytes = size_t(cfg.memory_width) * cfg.memory_height / 2;
        _snapshot = static_cast<uint8_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        return _snapshot && panel->copyPhysicalGrayscale4(_snapshot, bytes);
    }
    void on_create() override {
        _sequence = touch_input_contact().sequence;
        _previous_mode = M5.Display.getEpdMode();
        _battery_level = read_battery();
        _battery_charging = battery_status::charging();
        _free_psram_kb = read_free_psram();
        _free_sram_kb = read_free_sram();
        _volume = audio_radio_get_volume();
        _font_px = std::clamp(system_font::pixel_size(), 16, 32);
        _line_height = system_font::line_height(_font_px);
        _radio_state = radio_state();
        update_links();
        while (_font_px > 16 && panel_height() > M5.Display.height())
            _line_height = system_font::line_height(--_font_px);
        _last_battery_check = lgfx::millis();
        draw();
        _dirty = 0;
    }
    void on_overlay_dismiss(bool restore) override {
        save();
        if (restore && _snapshot) {
            M5.Display.waitDisplay();
            M5.Display.startWrite();
            if (M5.Display.getPanel()->writePhysicalGrayscale4(_snapshot, _width, _height, _rotation)) {
                // The covered page can contain gray covers/photos or text.
                M5.Display.setEpdMode(epd_mode_t::epd_hd);
                M5.Display.display(0, 0, M5.Display.width(), panel_height());
            }
            M5.Display.endWrite();
        }
        M5.Display.setEpdMode(_previous_mode);
        touch_input_cancel_until_release();
    }
    bool on_key(int key) override {
        if (key == APP_KEY_BACK || key == APP_KEY_OK) { _closing = true; return true; }
        if (key == APP_KEY_UP || key == APP_KEY_DOWN) {
            adjust_step(_focus, key == APP_KEY_UP ? 1 : -1);
            save(); return true;
        }
        return true;
    }
    bool on_cover_home_key() override { _closing = true; return true; }
    bool on_navigation_key(int) override { return true; }
    bool allow_system_home() const override { return false; }
    bool on_touch(const TouchEvent& event) override {
        if (_shutdown || _lock) return true;
        int row = _drag >= 0 ? _drag : slider_hit(event.start_x, event.start_y);
        if (row < 0 && event.type == TouchEventType::Tap) row = slider_hit(event.x, event.y);
        if (row >= 0) {
            preview(row, event.y);
            if (!touch_input_contact().down) { _drag = -1; save(); }
            return true;
        }
        if (event.type == TouchEventType::Back || event.type == TouchEventType::SwipeUp ||
            event.type == TouchEventType::SwipeUpLeft || event.type == TouchEventType::SwipeUpRight) {
            _closing = true; return true;
        }
        if (event.type == TouchEventType::Tap) {
            if (header_layout::right_hit(event.x, event.y, M5.Display.width(), 90)) {
#if CONFIG_IDF_TARGET_ESP32S31
                _shutdown = true;
#else
                _closing = true;
#endif
            } else if (event.y >= panel_height()) {
                _closing = true;
            } else {
#if CONFIG_IDF_TARGET_ESP32S31
                if (quick_hit(event.x, event.y) == 3) {
                    _lock = true;
                    return true;
                }
#endif
                if (quick_hit(event.x, event.y) == 1) {
                    frontlight_set_enabled(!frontlight_get_enabled());
                    _dirty |= RADIO_DIRTY;
                    return true;
                }
                const auto radio = radio_hit(event.x, event.y);
                if (radio != Radio::Count) toggle_radio(radio);
            }
        }
        return true; // No overlay contact falls through to the covered app.
    }
    void loop() override {
        const auto contact = touch_input_contact();
        if (!_closing && contact.down && contact.sequence != _sequence) {
            _sequence = contact.sequence;
            _drag = slider_hit(contact.start_x, contact.start_y);
            if (_drag >= 0) touch_input_claim_contact();
        }
        if (_drag >= 0) {
            preview(_drag, contact.y);
            if (!contact.down) { _drag = -1; save(); }
        }
        if (M5.Display.displayBusy()) return;
#if CONFIG_IDF_TARGET_ESP32S31
        if (_shutdown || _lock) {
            if (control_center_radio_busy()) return;
            const bool shutdown = _shutdown;
            // Dismiss first: an overlay prevents standby, and dismiss changes
            // the activity generation. Request against the resulting page.
            ActivityManager::instance().dismiss_overlay(true);
            if (shutdown) mypaper::board::s31::standby::request_shutdown();
            else mypaper::board::s31::standby::request();
            return; // The overlay (this) has been deleted.
        }
#endif
        if (_closing) { ActivityManager::instance().pop(); return; }
        if (_drag < 0) sync_volume();
        const unsigned wireless = radio_state();
        if (wireless != _radio_state) {
            _radio_state = wireless;
            update_links();
            _dirty |= RADIO_DIRTY;
        }
        if (!contact.down && uint32_t(lgfx::millis()-_last_battery_check) >= 1000) {
            _last_battery_check = lgfx::millis();
            update_links();
            const int level = read_battery();
            if (level != _battery_level) { _battery_level = level; _dirty |= BATTERY_DIRTY; }
            const bool charging = battery_status::charging();
            if (charging != _battery_charging) { _battery_charging = charging; _dirty |= BATTERY_DIRTY; }
            if (control_center_memory_visible()) {
                const size_t free_psram = read_free_psram();
                const size_t free_sram = read_free_sram();
                if (free_psram != _free_psram_kb || free_sram != _free_sram_kb) {
                    _free_psram_kb = free_psram;
                    _free_sram_kb = free_sram;
                    _dirty |= PSRAM_DIRTY;
                }
            }
        }
        if (_dirty && (_drag < 0 || uint32_t(lgfx::millis()-_last_draw) >= 160)) {
            M5.Display.startWrite();
            M5.Display.setEpdMode(epd_mode_t::epd_text);
            int top=panel_height(), bottom=0;
            for (int row=0; row<rows(); ++row) if (_dirty & (1u<<row)) {
                draw_slider(row); top=std::min(top,sliders_top()); bottom=std::max(bottom,battery_y());
            }
            if (_dirty & RADIO_DIRTY) {
                draw_radios(); top=std::min(top,radio_top()); bottom=std::max(bottom,quick_top()+quick_height());
            }
            if (_dirty & BATTERY_DIRTY) {
                draw_battery(); top=std::min(top,battery_y()); bottom=std::max(bottom,battery_y()+battery_height());
            }
            if (_dirty & PSRAM_DIRTY) {
                draw_psram(); top=std::min(top,psram_y()); bottom=std::max(bottom,psram_y()+battery_height());
            }
            if (bottom > top) M5.Display.display(0, top, M5.Display.width(), bottom-top);
            M5.Display.endWrite();
            _dirty = false; _last_draw = lgfx::millis();
        }
    }
private:
    uint8_t* _snapshot = nullptr;
    uint16_t _width = 0, _height = 0;
    uint8_t _rotation = 0;
    epd_mode_t _previous_mode = epd_mode_t::epd_text;
    uint32_t _sequence = 0, _last_draw = 0;
    uint32_t _last_battery_check = 0;
    int _battery_level = -1;
    bool _battery_charging = false;
    size_t _free_psram_kb = 0;
    size_t _free_sram_kb = 0;
    static constexpr unsigned BATTERY_DIRTY = 1u << 3;
    static constexpr unsigned PSRAM_DIRTY = 1u << 4;
    static constexpr unsigned RADIO_DIRTY = 1u << 5;
    int _volume = 0;
    int _font_px = 0, _line_height = 0;
    bool _volume_pending = false;
#if CONFIG_IDF_TARGET_ESP32S31 && CONFIG_MYPAPER_S31_CELLULAR
    bool _volume_targets_call = false;
#endif
    bool _frontlight_unsaved = false, _closing = false;
    bool _shutdown = false, _lock = false;
    std::string _wifi_name, _bt_name;
    int _drag = -1, _focus = 0;
    unsigned _dirty = 0, _radio_state = 0;

    static int volume_row() { return frontlight_controls::has_temperature() ? 2 : 1; }
    static int rows() { return volume_row() + 1; }
    static constexpr int margin = 24;
    static bool compact() { return M5.Display.height() < 860; }
    static int radio_top() { return header_layout::height + (compact() ? 10 : 22); }
    static int radio_height() { return compact() ? 82 : 110; }
    static int quick_top() { return radio_top() + radio_height() + (compact() ? 12 : 20); }
    static int quick_height() { return compact() ? 64 : 84; }
    static constexpr int gap = 16;
    static int column_width(int count) { return (M5.Display.width() - 2*margin + gap) / count; }
    static int column_x(int index, int count) { return margin - gap/2 + index * column_width(count); }
    static int column_center(int index, int count) { return column_x(index, count) + column_width(count)/2; }
    static int sliders_top() { return quick_top() + quick_height() + (compact() ? 8 : 24); }
    static int rail_top() { return sliders_top() + (compact() ? 68 : 82); }
    int rail_height() const {
        const int footer = battery_height() * (control_center_memory_visible() ? 2 : 1);
        return std::clamp(int(M5.Display.height()) - rail_top() - _line_height - footer - 100, 60, 220);
    }
    int rail_bottom() const { return rail_top() + rail_height(); }
    int battery_y() const { return rail_bottom() + _line_height + 54; }
    int battery_height() const { return _line_height + 18; }
    int psram_y() const { return battery_y() + battery_height(); }
    int panel_height() const {
        return psram_y() + (control_center_memory_visible() ? battery_height() : 0) + 36;
    }
    static size_t read_free_psram() {
        return heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024;
    }
    static size_t read_free_sram() {
        return heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024;
    }
    static int read_battery() {
        return battery_status::available() ? std::clamp<int>(M5.Power.getBatteryLevel(), 0, 100) : -1;
    }
    void draw_battery() {
        M5.Display.fillRect(0, battery_y(), M5.Display.width(), battery_height(), TFT_WHITE);
        const int y = battery_y() + (battery_height() - _line_height) / 2;
        system_font::draw_left_sized(M5.Display, ui_locale::text(ui_locale::TextId::BatteryLevel), 24, y, _font_px);
        const std::string label = _battery_level >= 0 ? std::to_string(_battery_level)+"%" : "--%";
        system_font::draw_right_sized(M5.Display, label, M5.Display.width()-24, y, _font_px);
        if (_battery_charging) battery_status::draw_charging_mark(
            M5.Display.width()-24-system_font::measure(label, _font_px)-24,
            y+(_line_height-20)/2);
    }
    void draw_psram() {
        M5.Display.fillRect(0, psram_y(), M5.Display.width(), battery_height(), TFT_WHITE);
        const std::string label = ui_locale::text(ui_locale::TextId::FreeMemory);
        const std::string value = std::to_string(_free_psram_kb)+"KB/"+std::to_string(_free_sram_kb)+"KB";
        int px=_font_px;
        while(px>16) {
            const int measured=system_font::measure(label,px)+system_font::measure(value,px);
            const int available=M5.Display.width()-72;
            if(measured<=available) break;
            px=std::max(16,std::min(px-1,int(int64_t(px)*available/measured)-1));
        }
        const int y=psram_y()+(battery_height()-system_font::line_height(px))/2;
        system_font::draw_left_sized(M5.Display, label, 24, y, px);
        system_font::draw_right_sized(M5.Display, value, M5.Display.width()-24, y, px);
    }
    static int column_hit(int x, int count) {
        for (int i=0; i<count; ++i) {
            const int left = column_x(i,count) + gap/2;
            if (x >= left && x < left + column_width(count) - gap) return i;
        }
        return -1;
    }
    static int quick_hit(int x, int y) {
        return y >= quick_top() && y < quick_top()+quick_height() ? column_hit(x,4) : -1;
    }
    static Radio radio_hit(int x, int y) {
        if (y >= radio_top() && y < radio_top() + radio_height()) {
            const int i = column_hit(x,2);
            if (i >= 0) return i == 0 ? Radio::Wifi : Radio::Bluetooth;
        }
        switch (quick_hit(x,y)) {
            case 0: return Radio::Airplane;
            case 2: return Radio::Data;
            default: return Radio::Count;
        }
    }

    int slider_hit(int x, int y) const {
        if (y < rail_top() - 18 || y > rail_bottom() + 18) return -1;
        for (int i = 0; i < rows(); ++i) {
            if (std::abs(x - column_center(i, rows())) <= std::min(54, column_width(rows()) / 2)) return i;
        }
        return -1;
    }
    void sync_volume() {
        const int volume = audio_radio_get_volume();
        if (volume == _volume) return;
        _volume = volume;
        _dirty |= 1u << volume_row();
    }
    void save() {
        if (_frontlight_unsaved) {
            frontlight_save_settings();
            _frontlight_unsaved = false;
        }
        if (_volume_pending) {
            _volume_pending = false;
            // Commit once per gesture. A completed call must not make a
            // pending slider change fall through to the media volume.
#if CONFIG_IDF_TARGET_ESP32S31 && CONFIG_MYPAPER_S31_CELLULAR
            namespace phone = mypaper::board::s31::phone;
            const int call_volume = phone::call_volume();
            if (_volume_targets_call != (call_volume >= 0)) {
                sync_volume();
                return;
            }
            const int previous = _volume_targets_call ? call_volume : audio_radio_get_volume();
#else
            const int previous = audio_radio_get_volume();
#endif
            if (_volume != previous) {
#if CONFIG_IDF_TARGET_ESP32S31 && CONFIG_MYPAPER_S31_CELLULAR
                const esp_err_t result = _volume_targets_call ? phone::set_call_volume(_volume)
                                                              : audio_radio_set_volume(_volume);
#else
                const esp_err_t result = audio_radio_set_volume(_volume);
#endif
                if (result != ESP_OK)
                    ESP_LOGW("CONTROL_CENTER", "volume adjustment failed: %s", esp_err_to_name(result));
            }
            sync_volume();
        }
    }
    void adjust_step(int row, int direction) {
        const int step = row == volume_row() ? 10 : frontlight_controls::step(Kind(row));
        adjust(row, value(row) + direction * step);
    }
    int value(int row) const {
        return row == volume_row() ? _volume * 10 : frontlight_controls::value(Kind(row));
    }
    void adjust(int row, int next) {
        next = std::clamp(next, 0, 1000);
        _focus = row;
        if (row == volume_row()) {
            const int volume = (next + 5) / 10;
            if (_volume == volume) return;
            _volume = volume;
#if CONFIG_IDF_TARGET_ESP32S31 && CONFIG_MYPAPER_S31_CELLULAR
            if (!_volume_pending) _volume_targets_call = mypaper::board::s31::phone::call_volume() >= 0;
#endif
            _volume_pending = true;
        } else {
            if (next == value(row)) return;
            frontlight_controls::preview(Kind(row), next);
            _frontlight_unsaved = true;
        }
        _dirty |= 1u << row;
    }
    void preview(int row, int y) { adjust(row, (rail_bottom() - y) * 1000 / rail_height()); }

    void draw_column_text(std::string label, int x, int y, int max_width) const {
        int px = _font_px;
        int width = system_font::measure(label, px);
        while (width > max_width && px > 16) width = system_font::measure(label, --px);
        system_font::draw_left_sized(M5.Display, label, x - width / 2,
                                     system_font::centered_y(label, y, px), px);
    }

    void draw_slider(int row) const {
        auto &display = M5.Display;
        const int center = column_center(row, rows());
        const int width = column_width(rows());
        const int top = rail_top(), bottom = rail_bottom();
        const int thumb = bottom - std::clamp(value(row), 0, 1000) * rail_height() / 1000;
        // Brightness spans 0..50% PWM. Round the label only, keeping fine drag values.
        const int scale = row == Kind::Brightness ? 20 : 10;
        const std::string label = std::to_string((value(row) + scale/2) / scale) + "%";
        const auto &icon = row == volume_row() ? ui_icons::volume :
                           row == Kind::Brightness ? ui_icons::sun : ui_icons::temperature;
        display.fillRect(column_x(row, rows()), sliders_top(), width, battery_y() - sliders_top(), TFT_WHITE);
        draw_icon_1bpp(display, icon, center, sliders_top() + (compact() ? 23 : 30));
        display.drawRoundRect(center - 9, top - 8, 18, bottom - top + 16, 8, TFT_BLACK);
        display.fillRoundRect(center - 6, thumb, 12, bottom - thumb + 5, 4, TFT_BLACK);
        display.fillCircle(center, thumb, 17, TFT_WHITE);
        display.drawCircle(center, thumb, 17, TFT_BLACK);
        display.drawCircle(center, thumb, 16, TFT_BLACK);
        draw_column_text(label, center, bottom + 26 + _line_height / 2, width - 12);
    }

    bool enabled(Radio r) const { return _radio_state & (1u << unsigned(r)); }
    bool available(Radio r) const { return _radio_state & (1u << (radio_count + unsigned(r))); }
    bool waiting(Radio r) const { return Radio(_radio_state >> job_shift) == r; }

    std::string link_label(Radio radio) const {
        using ui_locale::TextId;
        using ui_locale::text;
        if (waiting(radio)) return text(TextId::PleaseWait);
        if (!enabled(radio)) return text(TextId::Off);
#if CONFIG_IDF_TARGET_ESP32S31
        if (radio == Radio::Wifi) {
            wifi_ap_record_t ap{};
            if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
                const auto *ssid = reinterpret_cast<const char *>(ap.ssid);
                if (*ssid) return std::string(ssid, strnlen(ssid, sizeof(ap.ssid)));
                return text(TextId::LinkConnected);
            }
            if (wifi_setting_background_busy()) return text(TextId::MediaConnecting);
        } else if (bluetooth_audio_connected()) {
            char name[64]{};
            if (bluetooth_audio_get_peer_name(name, sizeof(name))) return name;
            return text(TextId::LinkConnected);
        }
#endif
        return text(TextId::LinkDisconnected);
    }

    void update_links() {
        const auto wifi = link_label(Radio::Wifi);
        const auto bt = link_label(Radio::Bluetooth);
        if (wifi != _wifi_name || bt != _bt_name) {
            _wifi_name = wifi;
            _bt_name = bt;
            _dirty |= RADIO_DIRTY;
        }
    }

    void draw_connection(Radio radio, int column, const IconBitmap1bpp &icon,
                         ui_locale::TextId title, const std::string &name) const {
        auto &d = M5.Display;
        const int left = column_x(column,2) + gap/2, width = column_width(2)-gap;
        const int cy = radio_top()+radio_height()/2;
        const bool on = enabled(radio);
        const auto ink = available(radio) && !waiting(radio) ? TFT_BLACK : TFT_DARKGRAY;
        d.drawRoundRect(left,radio_top(),width,radio_height(),20,ink);
        d.drawRoundRect(left+1,radio_top()+1,width-2,radio_height()-2,19,ink);
        const int cx = left + (compact() ? 46 : 55);
        const int radius = compact() ? 31 : 35;
        if (on) d.fillCircle(cx,cy,radius,ink);
        else d.drawCircle(cx,cy,radius,ink);
        draw_icon_1bpp(d,icon,cx,cy,on ? TFT_WHITE : ink,on ? ink : TFT_WHITE);
        const int x = cx+radius+16, available_width = left+width-x-12;
        const int px = std::min(_font_px, compact() ? 22 : 26);
        const int offset = compact() ? 18 : 22;
        const auto line = [&](const std::string &label, int y, int size) {
            const auto clipped = system_font::ellipsize(label,available_width,size);
            system_font::draw_left_sized(d,clipped,x,system_font::centered_y(clipped,y,size),size);
        };
        line(ui_locale::text(title),cy-offset,px);
        line(name,cy+offset,std::min(px,25));
    }

    void draw_quick_tile(int column, const IconBitmap1bpp &icon, bool on, bool active) const {
        auto &d = M5.Display;
        const auto ink = active ? TFT_BLACK : TFT_DARKGRAY;
        const int x = column_x(column,4)+gap/2, width = column_width(4)-gap;
        if (on) d.fillRoundRect(x,quick_top(),width,quick_height(),20,ink);
        else {
            d.drawRoundRect(x,quick_top(),width,quick_height(),20,ink);
            d.drawRoundRect(x+1,quick_top()+1,width-2,quick_height()-2,19,ink);
        }
        draw_icon_1bpp(d,icon,column_center(column,4),quick_top()+quick_height()/2,
                       on ? TFT_WHITE : ink,on ? ink : TFT_WHITE);
    }

    void draw_quick(int column, Radio radio, const IconBitmap1bpp &icon) const {
        const bool lock = radio == Radio::Count;
        const bool on = !lock && enabled(radio);
#if CONFIG_IDF_TARGET_ESP32S31
        const bool active = lock || (available(radio) && !waiting(radio));
#else
        const bool active = false;
#endif
        draw_quick_tile(column, icon, on, active);
    }

    void draw_radios() const {
        M5.Display.fillRect(0,radio_top(),M5.Display.width(),quick_top()+quick_height()-radio_top(),TFT_WHITE);
        draw_connection(Radio::Wifi,0,ui_icons::wifi_large,ui_locale::TextId::Wlan,_wifi_name);
        draw_connection(Radio::Bluetooth,1,ui_icons::bluetooth,ui_locale::TextId::Bluetooth,_bt_name);
        draw_quick(0,Radio::Airplane,ui_icons::airplane);
        draw_quick_tile(1,ui_icons::sun,frontlight_get_enabled(),true);
        draw_quick(2,Radio::Data,ui_icons::mobile_data_large);
        draw_quick(3,Radio::Count,ui_icons::screen_lock);
    }

    void draw() {
        M5.Display.startWrite();
        M5.Display.setEpdMode(epd_mode_t::epd_text);
        M5.Display.fillRect(0, 0, M5.Display.width(), panel_height(), TFT_WHITE);
        system_font::draw_center(M5.Display, ui_locale::text(ui_locale::TextId::ControlCenter),
            M5.Display.width()/2, header_layout::text_y());
#if CONFIG_IDF_TARGET_ESP32S31
        draw_icon_1bpp(M5.Display, ui_icons::power, M5.Display.width()-45, header_layout::height/2);
#else
        // P4 has no implemented hardware power-cut path; do not substitute sleep.
        system_font::draw_right(M5.Display, "x", M5.Display.width()-28, header_layout::text_y());
#endif
        header_layout::draw_separator(M5.Display);
        draw_radios();
        for (int row=0; row<rows(); ++row) draw_slider(row);
        draw_battery();
        if (control_center_memory_visible()) draw_psram();
        M5.Display.drawFastHLine(0, panel_height()-1, M5.Display.width(), TFT_BLACK);
        M5.Display.fillRoundRect(M5.Display.width()/2-39, panel_height()-22, 78, 6, 2, TFT_BLACK);
        M5.Display.display(0, 0, M5.Display.width(), panel_height());
        M5.Display.endWrite();
        _dirty = false; _last_draw = lgfx::millis();
    }
};
}

void control_center_load_preferences() {
    nvs_handle_t handle;
    if (nvs_open("system_ui", NVS_READONLY, &handle) != ESP_OK) return;
    (void)nvs_get_u8(handle, "control_center", &preferences);
    nvs_close(handle);
}

bool control_center_radio_busy() { return radio_job.load() != Radio::Count; }
bool control_center_swipe_enabled() { return preferences & swipe_flag; }
bool control_center_memory_visible() { return preferences & memory_flag; }
esp_err_t control_center_set_swipe_enabled(bool enabled) { return save_preference(swipe_flag, enabled); }
esp_err_t control_center_set_memory_visible(bool visible) { return save_preference(memory_flag, visible); }

bool control_center_handle_touch(const TouchEvent& event) {
#if CONFIG_IDF_TARGET_ESP32S31
    if (bluetooth_firmware::busy()) return false;
#endif
    if (!control_center_swipe_enabled()) return false;
    auto& manager = ActivityManager::instance();
    if (manager.has_overlay()) return false;
    if (pending) return true;
    if (event.start_y < 0 || event.start_y > 48 || event.dy < 64 || event.dy < std::abs(event.dx)) return false;
    if (event.type != TouchEventType::SwipeDown && event.type != TouchEventType::SwipeDownLeft &&
        event.type != TouchEventType::SwipeDownRight) return false;
    pending = true;
    pending_generation = manager.generation();
    touch_input_cancel_until_release();
    return true;
}

void control_center_service() {
    if (!pending) return;
#if CONFIG_IDF_TARGET_ESP32S31
    if (bluetooth_firmware::busy()) { pending = false; return; }
#endif
    auto& manager = ActivityManager::instance();
    if (manager.generation() != pending_generation || manager.has_overlay()) { pending = false; return; }
    if (manager.is_blocked() || M5.Display.displayBusy()) return;
    pending = false;
    auto* center = new (std::nothrow) ControlCenter();
    if (!center || !center->capture() || !manager.show_overlay(center)) {
        delete center;
        ESP_LOGW("CONTROL_CENTER", "cannot open: snapshot unavailable");
    }
}
