#include "activities/BatteryTestActivity.h"

#include "activities/ActivityManager.h"
#include "activities/StatusBarActivity.h"
#include "storage/app_paths.h"
#include "storage/BatteryTestLog.h"
#include "time/time_basis.h"
#include "ui/SystemFont.h"
#include "ui/UiLocale.h"

#include <M5Unified.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <cerrno>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <string>

namespace {

constexpr const char *TAG = "BATTERY_TEST";
constexpr int64_t SAMPLE_INTERVAL_US = 60LL * 1000 * 1000;
constexpr int PAD = 24;
constexpr int STEP_Y = 246;
constexpr int STEP_H = 84;
constexpr int ACTION_H = 96;
constexpr int STEPS[] = {-10, -1, 1, 10};
constexpr const char *LOG_DIR = "/sdcard/.reader/battery_test";

class BatteryTestActivity final : public StatusBarActivity {
    using TextId = ui_locale::TextId;

public:
    void on_create() override
    {
        read_gauge();
    }

    void on_show() override { draw(); }

    void loop() override
    {
        StatusBarActivity::loop();
        if (_state != State::Recording) return;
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
        if (key == APP_KEY_OK) {
            toggle_test();
            return true;
        }
        if (key == APP_KEY_UP || key == APP_KEY_DOWN) {
            adjust(key == APP_KEY_UP ? 1 : -1);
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
        if (event.type != TouchEventType::Tap) return false;
        if (event.x < PAD || event.x >= M5.Display.width() - PAD) return false;
        if (event.y >= action_y() && event.y < action_y() + ACTION_H) {
            toggle_test();
            return true;
        }
        if (event.y >= STEP_Y && event.y < STEP_Y + STEP_H) {
            for (int i = 0; i < 4; ++i) {
                if (event.x >= step_x(i) && event.x < step_x(i) + step_width()) {
                    adjust(STEPS[i]);
                    return true;
                }
            }
        }
        return false;
    }

private:
    enum class State { Ready, Recording, Completed, Stopped, Error };
    static int action_y() { return M5.Display.height() - 180; }
    static int step_width() { return (M5.Display.width() - PAD * 2 - 3 * 12) / 4; }
    static int step_x(int i) { return PAD + i * (step_width() + 12); }
    int _stop_level = 20; // Zero selects manual stop.
    bool _invalid_target = false;

    off_t _saved_bytes = 0;
    std::string _path;
    State _state = State::Ready;
    m5::s31_battery::Sample _gauge;
    int64_t _started_us = 0;
    int64_t _next_sample_us = 0;
    int64_t _elapsed_s = 0;
    unsigned _sample_count = 0;
    std::string _error;

    void read_gauge()
    {
        _gauge = M5.Power.sample();
    }

    void adjust(int delta)
    {
        if (_state == State::Recording) return;
        _stop_level = std::clamp(_stop_level + delta, 0, 99);
        _invalid_target = false;
        if (_state == State::Ready) read_gauge();
        draw();
    }

    void toggle_test()
    {
        if (_state == State::Recording) {
            // Include the final reading even if the next minute has not arrived.
            if ((esp_timer_get_time() - _started_us) / 1000000 > _elapsed_s) {
                take_sample(true);
            } else {
                _state = State::Stopped;
                draw();
            }
            return;
        }

        const int level = M5.Power.getBatteryLevel();
        _invalid_target = _stop_level && level >= 0 && level <= _stop_level;
        if (_invalid_target) {
            if (_state == State::Ready) read_gauge();
            draw();
            return;
        }
        _started_us = esp_timer_get_time();
        _saved_bytes = 0;
        _sample_count = 0;
        _elapsed_s = 0;
        _path.clear();
        _error.clear();
        if (!prepare_path()) {
            _state = State::Error;
            draw();
            return;
        }
        _state = State::Recording;
        take_sample();
    }

    bool prepare_path()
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
        return true;
    }

    void take_sample(bool stopping = false)
    {
        const auto sample = M5.Power.sample();
        const int level = sample.level, voltage = sample.mv, current = sample.ma;
        const time_t timestamp = std::time(nullptr);
        _elapsed_s = (esp_timer_get_time() - _started_us) / 1000000;
        char iso[24] = {};
        tm utc{};
        if (gmtime_r(&timestamp, &utc))
            std::strftime(iso, sizeof(iso), "%Y-%m-%dT%H:%M:%SZ", &utc);
        char row[192];
        const int size = std::snprintf(row, sizeof(row), "%lld,%s,%lld,%d,%d,%d,%s,%s,%d,%d,%d,%d,%d\n",
            static_cast<long long>(timestamp), iso, static_cast<long long>(_elapsed_s),
            voltage, current, level, sample.model, level < 0 ? "unknown" : sample.chip ? "chip" : "voltage",
            sample.soc, sample.estimated, sample.design, sample.fcc, sample.remaining);
        const char *stage = "format";
        int failure = EOVERFLOW;
        if (size > 0 && size < int(sizeof(row))) {
            failure = battery_test_log::append(_path.c_str(), row, size, _saved_bytes, stage);
            if (!_saved_bytes && failure == EEXIST) {
                const auto base = _path.substr(0, _path.size() - 4);
                for (int n = 1; n <= 99 && failure == EEXIST; ++n) {
                    _path = base + "-" + std::to_string(n) + ".csv";
                    failure = battery_test_log::append(_path.c_str(), row, size, _saved_bytes, stage);
                }
            }
        }
        if (failure) {
            _state = State::Error;
            _error = ui_locale::text(TextId::BatteryTestFileError);
            _error += " (" + std::string(stage) + " " + std::to_string(failure) + ")";
            ESP_LOGE(TAG, "log failed stage=%s errno=%d saved=%u bytes=%lld path=%s",
                     stage, failure, _sample_count, static_cast<long long>(_saved_bytes), _path.c_str());
            draw();
            return;
        }
        if (!_sample_count) ESP_LOGI(TAG, "battery test log: %s", _path.c_str());
        _gauge = sample;
        ++_sample_count;
        ESP_LOGI(TAG,
                 "sample=%u elapsed_s=%lld voltage=%d mV current=%d mA level=%d%%",
                 _sample_count, static_cast<long long>(_elapsed_s), voltage, current, level);
        if (stopping) {
            _state = State::Stopped;
        } else if (_stop_level && level >= 0 && level <= _stop_level) {
            _state = State::Completed;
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
        const bool running = _state == State::Recording;
        const auto tr = ui_locale::text;
        const int px = std::clamp(system_font::line_height() - 6, 26, 36);
        auto center = [&](const std::string &value, int cx, int cy, int size, int limit, bool inverse = false) {
            const auto label = system_font::ellipsize(value, limit, size);
            system_font::draw_on_background(display, label, cx - system_font::measure(label, size) / 2,
                system_font::centered_y(label, cy, size), size, inverse ? TFT_WHITE : TFT_BLACK,
                inverse ? TFT_BLACK : TFT_WHITE);
        };
        auto item = [&](TextId id, const std::string &value, int cy) {
            const int right = width - PAD - system_font::measure(value, px);
            const auto title = system_font::ellipsize(tr(id), right - PAD - 12, px);
            system_font::draw_left_sized(display, title, PAD, system_font::centered_y(title, cy, px), px);
            system_font::draw_left_sized(display, value, right, system_font::centered_y(value, cy, px), px);
        };
        item(TextId::BatteryTestTarget, _stop_level ? std::to_string(_stop_level) + "%" :
             std::string(tr(TextId::BatteryTestManual)), 162);
        if (!running) {
            for (int i = 0; i < 4; ++i) {
                display.drawRoundRect(step_x(i), STEP_Y, step_width(), STEP_H, 12, TFT_BLACK);
                const auto label = (STEPS[i] > 0 ? "+" : "") + std::to_string(STEPS[i]) + "%";
                center(label, step_x(i) + step_width()/2, STEP_Y + STEP_H/2, px, step_width()-8);
            }
        } else {
            center(duration_text(_elapsed_s), width/2, STEP_Y + STEP_H/2, 48, width-2*PAD);
        }
        display.drawFastHLine(PAD, 370, width - 2*PAD, TFT_BLACK);
        const auto state = running ? TextId::BatteryTestRecording :
            _state == State::Completed ? TextId::BatteryTestCompleted :
            _state == State::Stopped ? TextId::Stopped :
            _state == State::Error ? TextId::BatteryTestError : TextId::BatteryTestReady;
        const auto &g = _gauge;
        auto pct = [](int n) { return n < 0 ? std::string("--") : std::to_string(n) + "%"; };
        item(TextId::BatteryTestState, tr(state), 402);
        item(TextId::BatteryGauge, g.level < 0 ? "--" : std::string(g.model) + " / " +
            (g.chip ? "SOC" : tr(TextId::BatteryEstimateMode)), 455);
        item(TextId::BatteryLevel, pct(g.level), 508);
        item(TextId::BatterySoc, pct(g.soc) + " / " + pct(g.estimated), 561);
        item(TextId::BatteryCapacityPair, g.fcc > 0 && g.remaining >= 0 ?
            std::to_string(g.remaining) + " / " + std::to_string(g.fcc) + " mAh" : "--", 614);
        item(TextId::BatteryVoltage, g.level >= 0 ? std::to_string(g.mv) + " mV" : "--", 667);
        item(TextId::BatteryCurrent, g.level >= 0 ? std::to_string(g.ma) + " mA" : "--", 720);
        item(TextId::BatteryTestSamples, std::to_string(_sample_count), 773);
        if (!running) item(TextId::BatteryTestElapsed, duration_text(_elapsed_s), 826);
        else center(tr(TextId::BatteryTestInterval), width/2, 826, px, width-2*PAD);
        if (!_path.empty()) {
            center(LOG_DIR, width/2, 875, 24, width-2*PAD);
            center(_path.substr(_path.find_last_of('/') + 1), width/2, 918, 24, width-2*PAD);
        }
        if (_invalid_target || !_error.empty())
            center(_invalid_target ? tr(TextId::BatteryTestLower) : _error, width/2, 978, 26, width-2*PAD);
        display.fillRoundRect(PAD, action_y(), width - PAD*2, ACTION_H, 14, TFT_BLACK);
        center(tr(running ? TextId::BatteryTestEnd : TextId::BatteryTestStart),
               width/2, action_y()+ACTION_H/2, px, width-2*PAD-12, true);
        center(tr(running ? TextId::BatteryTestHint : TextId::BatteryTestInterval),
               width/2, display.height()-40, 24, width-2*PAD);
        display.display();
        display.endWrite();
    }
};

} // namespace

void launch_battery_test()
{
    ActivityManager::instance().push(new BatteryTestActivity());
}
