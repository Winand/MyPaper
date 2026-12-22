#pragma once
#include <cstdint>

namespace nt26 {
// Times in monotonic seconds. Owned by the cellular worker, not an ISR.
// Keep the outage across automatic driver restarts, but not user requests.
struct Recovery {
    enum class Action { None, Check, Data, Restart, Radio };
    int64_t lost = -1, next_check = -1, next_restart = -1;
    int backoff = 120;
    bool rebuilt = false, restarted = false;

    Action step(int64_t now, bool registered, bool need_data, bool link, bool busy) {
        if (registered && (!need_data || link)) {
            if (lost >= 0 || next_check < 0) {
                *this = {};
                next_check = now + 60;
            }
            if (busy || now < next_check) return Action::None;
            next_check = now + 60;
            return Action::Check;
        }
        if (lost < 0) {
            lost = now;
            next_check = now + 10;
            next_restart = now + 60;
        }
        if (busy) return Action::None;
        if (registered && need_data && !rebuilt && now - lost >= 30) {
            rebuilt = true;
            // Let DHCP finish if registration returned late.
            if (next_restart < now + 15) next_restart = now + 15;
            return Action::Data;
        }
        if (now >= next_restart) {
            const bool radio = restarted && !registered;
            next_restart = now + (restarted ? backoff : 60);
            if (restarted && backoff < 600) backoff = backoff > 300 ? 600 : backoff * 2;
            restarted = true;
            next_check = now + 10;
            return radio ? Action::Radio : Action::Restart;
        }
        if (now < next_check) return Action::None;
        next_check = now + (now - lost < 120 ? 5 : 30);
        return Action::Check;
    }
};
}
