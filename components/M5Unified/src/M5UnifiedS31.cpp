#include "M5UnifiedS31.hpp"
#include <esp_log.h>
#include "utility/power/S31GaugeConfig.hpp"
#include <algorithm>
#include <iterator>
#include "utility/rtc/RtcCalendar.hpp"
#include <sys/time.h>

namespace m5 {
bool S31SystemClock::begin() {
    if (!In_I2C.begin(static_cast<i2c_port_t>(1), 0, 1) || !rtc_.begin()) {
        ESP_LOGW("S31_RTC", "PCF8563 @0x51 unavailable");
        return false;
    }
    time_t utc;
    clearWakeAlarm(); // Drop a stale INT after reset during standby.
    if (!readUtc(&utc) || utc < 1704067200) {
        ESP_LOGW("S31_RTC", "PCF8563 ready, time invalid/VL; set manually or synchronize from network");
        return true;
    }
    timeval tv{utc, 0};
    const bool ok = settimeofday(&tv, nullptr) == 0;
    ESP_LOGI("S31_RTC", "boot RTC -> system: unix=%lld applied=%d storage=UTC+08:00",
             static_cast<long long>(utc), ok);
    return ok;
}
bool S31SystemClock::readUtc(time_t* utc) const {
    uint8_t raw[7];
    if (!utc || !isEnabled() || !rtc_.readRegister(0x02, raw, sizeof(raw))
        || (raw[0] & 0x80) || (raw[5] & 0x80)) return false;
    using namespace rtc_calendar;
    const int second = decode_bcd(raw[0] & 0x7f), minute = decode_bcd(raw[1] & 0x7f);
    const int hour = decode_bcd(raw[2] & 0x3f), day = decode_bcd(raw[3] & 0x3f);
    const int month = decode_bcd(raw[5] & 0x1f), yy = decode_bcd(raw[6]);
    if (yy < 0 || !valid(2000+yy, month, day, hour, minute, second)) return false;
    *utc = static_cast<time_t>(unix_seconds(2000+yy, month, day, hour, minute, second) - 8*3600);
    return true;
}
bool S31SystemClock::writeUtc(time_t utc) {
    if (!isEnabled()) return false;
    const time_t beijing = utc + 8*3600;
    tm local{};
    if (!gmtime_r(&beijing, &local) || !rtc_calendar::valid(local.tm_year+1900,
        local.tm_mon+1, local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec)) return false;
    const rtc_date_t date(local);
    const rtc_time_t time(local);
    if (!rtc_.setDateTime(&date, &time)) return false;
    time_t readback;
    const bool ok = readUtc(&readback) && readback >= utc && readback <= utc+2;
    ESP_LOGI("S31_RTC", "system -> RTC: unix=%lld verified=%d", static_cast<long long>(utc), ok);
    return ok;
}
void S31SystemClock::clearWakeAlarm() {
    if (isEnabled() && !rtc_.writeRegister8(0x01, 0))
        ESP_LOGW("S31_RTC", "failed to release alarm interrupt");
}

bool S31SystemClock::armWakeAlarm(time_t utc) {
    // PCF8563 is stored in UTC+8 regardless of the user-selected time zone.
    const time_t beijing = utc + 8 * 3600;
    tm t{};
    if (!isEnabled() || !gmtime_r(&beijing, &t)) return false;
    auto bcd = [](int v) -> uint8_t { return (v / 10) * 16 + v % 10; };
    const uint8_t alarm[] = {bcd(t.tm_min), bcd(t.tm_hour), bcd(t.tm_mday), 0x80};
    uint8_t check[4]{};
    clearWakeAlarm();
    if (!rtc_.writeRegister(0x09, alarm, 4) || !rtc_.readRegister(0x09, check, 4) ||
        !std::equal(std::begin(alarm), std::end(alarm), check) ||
        !rtc_.writeRegister8(0x01, 0x02)) {
        clearWakeAlarm();
        return false;
    }
    return true;
}

bool S31Power::begin() {
    if (initialized_) return true;
    if (!In_I2C.begin(static_cast<i2c_port_t>(1), 0, 1)) return false;
    initialized_=true;
    resume();
    return sample_.level>=0;
}

void S31Power::resume() {
    filter_.reset();
    sample_interval_=1000;
    last_attempt_=lgfx::millis()-sample_interval_;
    update();
}

void S31Power::startConfig() {
    state_=State::Busy;
    if (xTaskCreate([](void *arg) {
        auto *self=static_cast<S31Power*>(arg);
        s31_config::GaugeConfig config(self->gauge_);
        const bool ok=config.configure();
        self->check_={config.seeded,0};
        ESP_LOGI("S31_BATTERY","BQ27220 config=%s",!ok?"voltage fallback":
                 config.verify_pending?"awaiting capacity":"verified");
        self->state_=!ok ? State::Fallback : config.verify_pending ? State::Verify : State::Ready;
        vTaskDelete(nullptr);
    }, "bq_init",4096,this,2,nullptr)!=pdPASS) {
        state_=State::Fallback;
        ESP_LOGW("S31_BATTERY","No memory for gauge setup, using voltage");
    }
}

bool S31Power::readCx(s31_battery::Sample &s) {
    uint8_t id,state,v[2],i[2];
    if (!cx_.readRegister(0,&id,1) || id!=1 || !cx_.readRegister(9,&state,1)) return false;
    if (state==2) {
        if (!cx_.writeRegister8(0x90,0) || !cx_.writeRegister8(0x91,0x55) ||
            !cx_.writeRegister8(8,0x26) || !cx_.writeRegister8(8,6)) return false;
        return false; // Recheck active state at next poll without blocking UI.
    }
    if ((state!=8 && state!=16) || !cx_.readRegister(2,v,2) || !cx_.readRegister(14,i,2)) return false;
    s.model="CX2271";
    s.mv=(((int(v[0]&63)<<8)|v[1])*73242+50000)/100000;
    s.ma=int16_t((int(i[0])<<8)|i[1])*3662/10000; // 10 mOhm
    return s.validVoltage();
}

void S31Power::update() {
    if (!initialized_ || configuring() || M5.Display.displayBusy()) return;
    const uint32_t now=lgfx::millis();
    if (now-last_attempt_<sample_interval_) return;
    last_attempt_=now;
    s31_battery::Sample s;
    uint8_t data[0x3e - 8];
    bool setup=false;
    if (!cx_mode_ && gauge_.readRegister(8,data,sizeof(data))) {
        have_bq_=true;
        s.decode(data);
        if (state_==State::Ready && s.design==s31_battery::factory_mah) state_=State::Probe;
        setup=state_==State::Probe && s.mv>3300 && s.validVoltage() &&
              (s.design==s31_battery::design_mah || s.design==s31_battery::factory_mah);
    } else if (!cx_mode_) {
        uint16_t mv; int16_t ma;
        if (gauge_.readMeasurement(mv,ma)) {
            have_bq_=true;
            s.mv=mv; s.ma=ma; s.model="BQ27220";
        }
    }
    if (!have_bq_ && readCx(s)) cx_mode_=true;
    if (state_==State::Verify) {
        if (check_.observe(s)) {
            s31_config::GaugeConfig::saveVerified();
            state_=State::Ready;
            last_log_=0;
            ESP_LOGI("S31_BATTERY","operation=gauge_config result=verified design_mah=%d fcc_mah=%d soc=%d",
                     s.design,s.fcc,s.soc);
        } else if (now-last_log_>=30000) {
            ESP_LOGW("S31_BATTERY","capacity pending sealed=%d design=%d fcc=%d remaining=%d soc=%d",
                     s.sealed,s.design,s.fcc,s.remaining,s.soc);
            last_log_=now;
        }
    }
    if (!s.validVoltage()) {
        filter_.interrupted();
        sample_interval_=have_bq_ || cx_mode_ ? 3000 : 10000;
        ESP_LOGW("S31_BATTERY","Invalid measurement, retry in %u ms",unsigned(sample_interval_));
        return;
    }
    sample_interval_=1000;
    last_valid_=now;
    filter_.apply(s,now,state_==State::Ready);
    if (!last_log_ || now-last_log_>=30000 || s.chip!=sample_.chip || setup) {
        ESP_LOGI("S31_BATTERY","voltage=%d mV current=%d mA level=%d%% source=%s gauge=%s soc=%d estimate=%d design=%d fcc=%d remaining=%d",
                 s.mv,s.ma,s.level,s.chip?"chip":"voltage",s.model,s.soc,s.estimated,s.design,s.fcc,s.remaining);
        last_log_=now;
    }
    sample_=s;
    if (setup) startConfig();
}

s31_battery::Sample S31Power::sample() {
    update();
    return lgfx::millis()-last_valid_<=120000 ? sample_ : s31_battery::Sample{};
}
int S31Power::getBatteryLevel() { return sample().level; }
int S31Power::getBatteryVoltage() { return sample().mv; }
int S31Power::getBatteryCurrent() { return sample().ma; }
bool S31Power::isCharging() { return sample().charging(); }
}
m5::M5Unified M5;
