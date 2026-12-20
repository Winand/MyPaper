#include "activities/BatteryTestActivity.h"

#include "activities/ActivityManager.h"
#include "activities/StatusBarActivity.h"
#include "storage/app_paths.h"
#include "time/time_basis.h"
#include "ui/SystemFont.h"
#include "ui/UiLocale.h"

#include <M5Unified.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <string>

namespace {

constexpr const char *TAG = "BATTERY_TEST";
constexpr int64_t SAMPLE_INTERVAL_US = 60LL * 1000 * 1000;
constexpr int STOP_LEVEL = 20;
constexpr const char *LOG_DIR = "/sdcard/.reader/battery_test";

class BatteryTestActivity final : public StatusBarActivity {
    using TextId = ui_locale::TextId;

public:
    ~BatteryTestActivity() override { close_log(); }

    void on_create() override
    {
        _started_us = esp_timer_get_time();
        if (!open_log()) {
            _state = State::Error;
            draw();
            return;
        }
        _state = State::Recording;
        take_sample();
    }

    void loop() override
    {
        StatusBarActivity::loop();
        if (_state != State::Recording || !_file) return;
        if (M5.Display.displayBusy()) return;
        if (esp_timer_get_time() < _next_sample_us) return;
        take_sample();
    }

    bool can_standby() const override { return _state != State::Recording; }

    bool on_key(int key) override
    {
        if (key == APP_KEY_BACK) {
            ActivityManager::instance().pop();
            return true;
        }
        return false;
    }

    bool on_touch(const TouchEvent &event) override
    {
        if (event.type == TouchEventType::Back) {
            ActivityManager::instance().pop();
            return true;
        }
        return false;
    }

private:
    enum class State { Recording, Completed, Error };

    FILE *_file = nullptr;
    std::string _path;
    State _state = State::Recording;
    int _voltage = 0;
    int _current = 0;
    int _level = -1;
    int64_t _started_us = 0;
    int64_t _next_sample_us = 0;
    int64_t _elapsed_s = 0;
    unsigned _sample_count = 0;
    std::string _error;

    void close_log()
    {
        if (_file) {
            std::fflush(_file);
            std::fclose(_file);
            _file = nullptr;
        }
    }

    bool open_log()
    {
        app_paths::ensure_dir(LOG_DIR);
        const time_t utc_now = std::time(nullptr);
        const time_t local_now = utc_now + time_basis_get_offset_minutes() * 60;
        tm local{};
        if (!gmtime_r(&local_now, &local)) {
            _error = ui_locale::text(TextId::BatteryTestFileError);
            return false;
        }
        char name[64] = {};
        if (!std::strftime(name, sizeof(name), "battery-test-%Y%m%d-%H%M%S.csv", &local)) {
            _error = ui_locale::text(TextId::BatteryTestFileError);
            return false;
        }
        _path = std::string(LOG_DIR) + "/" + name;
        _file = std::fopen(_path.c_str(), "w");
        if (!_file) {
            _error = ui_locale::text(TextId::BatteryTestFileError);
            return false;
        }
        std::fprintf(_file, "unix_time,utc_time,elapsed_s,voltage_mv,current_ma,level_pct\n");
        std::fflush(_file);
        ESP_LOGI(TAG, "battery test log: %s", _path.c_str());
        return true;
    }

    void take_sample()
    {
        // getBatteryLevel()/getBatteryVoltage() share the cached gauge sample.
        const int level = M5.Power.getBatteryLevel();
        const int voltage = M5.Power.getBatteryVoltage();
        const int current = M5.Power.getBatteryCurrent();
        const time_t timestamp = std::time(nullptr);
        _elapsed_s = (esp_timer_get_time() - _started_us) / 1000000;
        char iso[24] = {};
        tm utc{};
        if (gmtime_r(&timestamp, &utc))
            std::strftime(iso, sizeof(iso), "%Y-%m-%dT%H:%M:%SZ", &utc);
        if (_file) {
            std::fprintf(_file, "%lld,%s,%lld,%d,%d,%d\n",
                         static_cast<long long>(timestamp), iso,
                         static_cast<long long>(_elapsed_s), voltage, current, level);
            if (std::fflush(_file) != 0) {
                ESP_LOGW(TAG, "battery test flush failed: %s", _path.c_str());
            }
        }
        _level = level;
        _voltage = voltage;
        _current = current;
        ++_sample_count;
        ESP_LOGI(TAG,
                 "sample=%u elapsed_s=%lld voltage=%d mV current=%d mA level=%d%%",
                 _sample_count, static_cast<long long>(_elapsed_s), voltage, current, level);
        if (level >= 0 && level <= STOP_LEVEL) {
            _state = State::Completed;
            close_log();
            ESP_LOGI(TAG, "battery test complete at %d%% (%s)", level, _path.c_str());
        } else {
            _next_sample_us = esp_timer_get_time() + SAMPLE_INTERVAL_US;
        }
        draw();
    }

    static std::string duration_text(int64_t seconds)
    {
        if (seconds < 0) seconds = 0;
        const unsigned long long total = static_cast<unsigned long long>(seconds);
        char value[32] = {};
        std::snprintf(value, sizeof(value), "%02llu:%02llu:%02llu",
                      total / 3600, (total / 60) % 60, total % 60);
        return value;
    }

    void draw()
    {
        auto &display = M5.Display;
        display.startWrite();
        display.setEpdMode(lgfx::epd_mode_t::epd_text);
        display.setDither(false);
        display.fillScreen(TFT_WHITE);
        draw_header(ui_locale::text(TextId::BatteryTest));

        const int width = display.width();
        const int left = 24;
        int y = app_status_bar::height + 24;
        const int step = system_font::line_height() + 14;
        auto line = [&](const std::string &text) {
            system_font::draw_left(display,
                system_font::ellipsize(text, width - left * 2), left, y, TFT_BLACK);
            y += step;
        };
        auto label_value = [&](TextId label, const std::string &value) {
            line(std::string(ui_locale::text(label)) + ": " + value);
        };

        if (_state == State::Error) {
            line(ui_locale::text(TextId::BatteryTestError));
            line(_error.empty() ? ui_locale::text(TextId::BatteryTestFileError) : _error);
        } else {
            label_value(TextId::BatteryTestState,
                ui_locale::text(_state == State::Completed
                    ? TextId::BatteryTestCompleted : TextId::BatteryTestRecording));
            label_value(TextId::BatteryLevel,
                _level >= 0 ? std::to_string(_level) + "%" : "--");
            label_value(TextId::BatteryVoltage,
                _level >= 0 ? std::to_string(_voltage) + " mV" : "--");
            label_value(TextId::BatteryCurrent,
                _level >= 0 ? std::to_string(_current) + " mA" : "--");
            label_value(TextId::BatteryTestSamples, std::to_string(_sample_count));
            line(ui_locale::text(TextId::BatteryTestInterval));
            label_value(TextId::BatteryTestElapsed, duration_text(_elapsed_s));
            line(std::string(ui_locale::text(TextId::BatteryTestFile)) + _path);
        }
        system_font::draw_left(display, ui_locale::text(TextId::BatteryTestHint),
            left, display.height() - system_font::line_height() - 8, TFT_BLACK);
        display.display();
        display.endWrite();
    }
};

} // namespace

void launch_battery_test()
{
    ActivityManager::instance().push(new BatteryTestActivity());
}
