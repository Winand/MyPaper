#pragma once
#include <cstdint>

namespace clock_alarm {
constexpr int64_t day = 86400;
enum Repeat : uint8_t { Once, Daily, Weekdays, Weekend };
struct Setting {
    int minute = 420;
    Repeat repeat = Once;
    bool enabled = false;
    bool sound = true;
};

// Local wall seconds with a fixed offset, matching time_basis. Day zero was Thursday.
constexpr int64_t next_local(Setting s, int64_t now) {
    if (!s.enabled) return 0;
    int64_t d = now / day;
    if (d * day + s.minute * 60 <= now) ++d;
    for (;; ++d) {
        const bool weekend = (d + 3) % 7 >= 5;
        if ((s.repeat == Weekdays && weekend) || (s.repeat == Weekend && !weekend)) continue;
        return d * day + s.minute * 60;
    }
}
constexpr bool should_ring(int64_t late_seconds, int64_t poll_gap_us) {
    return late_seconds >= 0 && (late_seconds < 60 || late_seconds <= poll_gap_us/1000000);
}
constexpr int64_t earlier(int64_t a, int64_t b) {
    return !a || (b && b < a) ? b : a;
}

Setting setting();
int64_t scheduled_utc();
bool save(Setting value);
bool service();
void show_alert();
void stop();
bool ringing();
void begin_sleep();
void end_sleep();
bool wake_pending();
int64_t wake_deadline_us();
} // namespace clock_alarm
