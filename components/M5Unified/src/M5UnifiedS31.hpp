#pragma once
#include <M5GFX.h>
#include "utility/Button_Class.hpp"
#include "utility/power/BQ27220_Class.hpp"
#include "utility/rtc/PCF8563_Class.hpp"
#include <ctime>
#include <atomic>
#include "utility/power/S31Battery.hpp"

namespace m5 {
// Minimal application facade, not an emulation of the P4 hardware. Display
// is initialized by BoardS31. PCF8563 uses the existing shared I2C bus.
class S31SystemClock {
public:
    bool begin();
    bool isEnabled() const { return rtc_.isEnabled(); }
    // Hardware calendar is fixed Beijing time; APIs use UTC Unix seconds.
    bool readUtc(time_t* utc) const;
    bool writeUtc(time_t utc);
    bool armWakeAlarm(time_t utc);
    void clearWakeAlarm();
    rtc_datetime_t getDateTime() const {
        rtc_datetime_t result;
        const time_t now = std::time(nullptr);
        tm value = {};
        if (localtime_r(&now, &value)) {
            result = rtc_datetime_t(value);
        }
        return result;
    }
private:
    PCF8563_Class rtc_{0x51, 100000};
};
class S31Power {
public:
    bool begin();
    int getBatteryLevel(); // -1 when no recent valid sample, otherwise 0..100
    int getBatteryVoltage(); // mV; 0 when unavailable
    int getBatteryCurrent(); // mA, positive charge / negative discharge
    bool isCharging();
    void update();
    s31_battery::Sample sample();
    bool configuring() const { return state_.load()==State::Busy; }
    void resume();
private:
    enum class State { Probe, Busy, Verify, Ready, Fallback };
    s31_battery::CapacityCheck check_;
    std::atomic<State> state_{State::Probe};
    BQ27220_Class gauge_;
    I2C_Device cx_{0x18,100000};
    bool initialized_=false, cx_mode_=false, have_bq_=false;
    uint32_t last_attempt_=0, last_valid_=0, last_log_=0, sample_interval_=1000;
    s31_battery::Filter filter_;
    s31_battery::Sample sample_;
    bool readCx(s31_battery::Sample &s);
    void startConfig();
};
class M5Unified {
public:
    m5gfx::M5GFX Display;
    m5gfx::M5GFX& Lcd = Display;
    S31SystemClock Rtc;
    S31Power Power;
};
}
extern m5::M5Unified M5;
