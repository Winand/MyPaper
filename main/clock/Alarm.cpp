#include "clock/Alarm.h"
#include "time/time_basis.h"
#include "boards/MyPaperS31/VibrationS31.h"
#include "audio/phone_ringtone.h"
#include "activities/ActivityManager.h"
#include "ui/SystemFont.h"
#include "ui/UiLocale.h"
#include "lgfx/v1/platforms/esp32/Panel_EPD_2D.hpp"
#include <M5Unified.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <esp_log.h>
#include <nvs.h>
#include <ctime>
#include <sys/time.h>
#if CONFIG_MYPAPER_S31_CELLULAR
#include "boards/MyPaperS31/cellular/PhoneCallS31.h"
#endif
#include <cstdio>
#include <algorithm>
#include <new>

namespace clock_alarm {
namespace {
constexpr const char *tag="S31_ALARM";
Setting config;
bool loaded=false, armed=false, triggered=false;
int64_t target=0, alert_until=0, last_poll=0, fallback=0;
int offset=0;
time_t last_deadline_rtc=0;
constexpr int64_t second=1000000;

bool store(Setting s, int64_t local) {
    // Single atomic NVS value, with the absolute local occurrence for one-shot alarms.
    uint64_t value = uint64_t(local/60)<<16 | unsigned(s.minute) | (unsigned(s.repeat)<<11)
                   | (unsigned(s.enabled)<<13) | (unsigned(s.sound)<<14);
    nvs_handle_t h;
    if (nvs_open("clock_alarm",NVS_READWRITE,&h)!=ESP_OK) return false;
    bool ok=nvs_set_u64(h,"alarm",value)==ESP_OK && nvs_commit(h)==ESP_OK;
    nvs_close(h);
    return ok;
}

void load() {
    if (loaded) return;
    loaded=true;
    offset=time_basis_get_offset_minutes()*60;
    nvs_handle_t h;
    if (nvs_open("clock_alarm",NVS_READONLY,&h)!=ESP_OK) return;
    uint64_t v=0;
    auto ret=nvs_get_u64(h,"alarm",&v);
    nvs_close(h);
    if (ret!=ESP_OK || (v&2047)>=1440 || (v>>16)>70000000) return;
    config={int(v&2047),Repeat((v>>11)&3),bool(v&8192),bool(v&16384)};
    if (config.enabled) target=int64_t(v>>16)*60-offset;
}

void advance(int64_t now) {
    if (config.repeat==Once) config.enabled=false;
    const int64_t next=next_local(config,std::max(now,target)+offset);
    target=next?next-offset:0;
    if (!store(config,next)) ESP_LOGW(tag,"alarm state persistence failed");
}

class Alert final : public Activity {
    uint8_t *pixels=nullptr;
    int w=0,h=0,rotation=0;
    epd_mode_t mode{};
public:
    ~Alert() override { heap_caps_free(pixels); }
    bool capture() {
        auto *panel=static_cast<lgfx::Panel_EPD_2D*>(M5.Display.getPanel());
        auto cfg=panel->config();
        w=cfg.panel_width;
        h=cfg.panel_height;
        rotation=M5.Display.getRotation();
        size_t bytes=size_t(cfg.memory_width)*cfg.memory_height/2;
        pixels=static_cast<uint8_t*>(heap_caps_malloc(bytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
        return pixels && panel->copyPhysicalGrayscale4(pixels,bytes);
    }
    void on_create() override {
        auto &g=M5.Display;
        mode=g.getEpdMode();
        const int x=g.width()/2,y=g.height()/2;
        g.startWrite();
        g.setEpdMode(epd_mode_t::epd_text);
        g.fillRoundRect(x-246,y-165,492,330,18,TFT_WHITE);
        for(int i=0;i<3;++i) g.drawRoundRect(x-246+i,y-165+i,492-2*i,330-2*i,18,TFT_BLACK);
        char digits[20];
        std::snprintf(digits,sizeof(digits),"%02d:%02d",config.minute/60,config.minute%60);
        auto line=[&](const std::string &s,int cy,int px,bool inverse=false) {
            system_font::draw_on_background(g,s,x-system_font::measure(s,px)/2,
                system_font::centered_y(s,cy,px),px,inverse?TFT_WHITE:TFT_BLACK,inverse?TFT_BLACK:TFT_WHITE);
        };
        line(ui_locale::text(ui_locale::TextId::ClockAlarmTab),y-112,32);
        line(digits,y-23,76);
        g.fillRoundRect(x-185,y+51,370,80,12,TFT_BLACK);
        line(ui_locale::text(ui_locale::TextId::AlarmStop),y+91,32,true);
        g.display(x-246,y-165,492,330);
        g.endWrite();
    }
    void on_overlay_dismiss(bool restore) override {
        stop();
        auto &g=M5.Display;
        if (restore) {
            g.waitDisplay();
            g.startWrite();
            if (g.getPanel()->writePhysicalGrayscale4(pixels,w,h,rotation)) {
                g.setEpdMode(epd_mode_t::epd_hd);
                g.display(g.width()/2-246,g.height()/2-165,492,330);
            }
            g.endWrite();
        }
        g.setEpdMode(mode);
        touch_input_cancel_until_release();
    }
    void loop() override { if (!ringing()) ActivityManager::instance().dismiss_overlay(true); }
    bool on_touch(const TouchEvent &e) override {
        if (e.type==TouchEventType::Tap || e.type==TouchEventType::Back) stop();
        return true;
    }
    bool on_key(int) override { stop(); return true; }
};
} // namespace

Setting setting() { load(); return config; }
int64_t scheduled_utc() { load(); return config.enabled ? target : 0; }
bool save(Setting value) {
    load();
    if (value.minute<0 || value.minute>=1440 || (value.enabled && !time_basis_system_clock_valid())) return false;
    offset=time_basis_get_offset_minutes()*60;
    const auto now=std::time(nullptr);
    const auto next=next_local(value,now+offset);
    if (!store(value,next)) return false;
    config=value;
    target=next?next-offset:0;
    triggered=false;
    last_poll=esp_timer_get_time();
    char current[24]{}, due[24]="off";
    time_basis_format_utc(now,current,sizeof(current),nullptr);
    if (target) time_basis_format_utc(target,due,sizeof(due),nullptr);
    ESP_LOGI(tag,"saved now=%s due=%s remaining=%lld s repeat=%d sound=%d",current,due,
             static_cast<long long>(target?target-now:0),int(config.repeat),config.sound);
    return true;
}

bool ringing() { return alert_until!=0; }
void stop() {
    if (!ringing()) return;
    ESP_LOGI(tag,"stop after %lld ms",static_cast<long long>((esp_timer_get_time()+30*second-alert_until)/1000));
    alert_until=0;
    mypaper::board::s31::vibration::set_alarm(false);
    if (config.sound) clock_alarm_sound_stop();
}

bool service() {
    load();
    const auto us=esp_timer_get_time();
    if (ringing() && us>=alert_until) stop();
    if (config.enabled && (triggered || us-last_poll>=250000) && time_basis_system_clock_valid()) {
        const auto poll_gap=last_poll ? us-last_poll : 0;
        last_poll=us;
        const auto now=std::time(nullptr);
        const int zone=time_basis_get_offset_minutes()*60;
        if (zone!=offset) {
            target+=offset-zone;
            offset=zone;
            if (config.repeat!=Once) target=next_local(config,now+zone)-zone;
        }
        if (triggered || now>=target) {
            // Include time spent blocked in UI or wake restoration, not time powered off.
            const bool fire=triggered || should_ring(now-target,poll_gap);
            ESP_LOGI(tag,"dispatch late=%lld s wake=%d fire=%d",static_cast<long long>(now-target),triggered,fire);
            triggered=false;
            advance(now);
            if (fire) {
                ESP_LOGI(tag,"alarm due");
                alert_until=us+30*second;
                mypaper::board::s31::vibration::set_alarm(true);
                bool sound=config.sound;
#if CONFIG_MYPAPER_S31_CELLULAR
                sound=sound && !mypaper::board::s31::phone::busy();
#endif
                if (sound) clock_alarm_sound_start();
            }
        } else if (target-now>7*day && config.repeat!=Once) target=next_local(config,now+zone)-zone;
    }
    return ringing();
}

void show_alert() {
    auto &manager=ActivityManager::instance();
    static int64_t retry=0;
    if (esp_timer_get_time()<retry || !ringing() || manager.has_overlay() || manager.is_blocked() || M5.Display.displayBusy()) return;
    retry=esp_timer_get_time()+second;
    auto *popup=new(std::nothrow) Alert;
    if (popup && (!popup->capture() || !manager.show_overlay(popup))) delete popup;
}

void begin_sleep() {
    load();
    last_deadline_rtc=0;
    fallback=0;
    armed=false;
    if (!config.enabled || !time_basis_system_clock_valid()) return;
    timeval wall{};
    gettimeofday(&wall,nullptr);
    const auto now=wall.tv_sec;
    fallback=esp_timer_get_time()+std::max<int64_t>(0,(target-now)*second-wall.tv_usec);
    time_t rtc;
    if (target>now && target-now<=7*day && M5.Rtc.readUtc(&rtc) && rtc<target && rtc>=now-5 && rtc<=now+5)
        armed=M5.Rtc.armWakeAlarm(target);
    ESP_LOGI(tag,"standby alarm in %lld s, external RTC=%d",static_cast<long long>(target-now),armed);
}
void end_sleep() {
    if (armed) M5.Rtc.clearWakeAlarm();
    armed=false;
    fallback=0;
}
int64_t wake_deadline_us() { return fallback; }

bool wake_pending() {
    if (!fallback) return false;
    const auto us=esp_timer_get_time();
    if (armed) {
        time_t rtc;
        if (M5.Rtc.readUtc(&rtc) && rtc>=1704067200 && rtc>=target-7*day) {
            if (rtc>=target) { triggered=true; return true; }
            // Bound rearming if a stalled RTC keeps reporting the same second.
            if (us>=fallback) {
                // The internal slow clock can run fast over a long sleep.
                // Trust an advancing RTC, but fall back if it stopped.
                if (last_deadline_rtc && rtc<=last_deadline_rtc) { triggered=true; return true; }
                last_deadline_rtc=rtc;
                fallback=us+std::min<int64_t>(60,target-rtc)*second;
            }
            return false;
        }
    }
    if (us>=fallback) triggered=true;
    return triggered;
}
} // namespace clock_alarm
