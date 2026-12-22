#pragma once
#include <algorithm>
#include <cstdint>

namespace m5::s31_battery {
constexpr int design_mah = 2000, factory_mah = 3000;
// 470-specific migration guard. The factory 3000 mAh profile may already
// have learned a lower FCC. Never replace plausible learned values.
constexpr bool usable_fcc(int fcc) { return fcc > 0 && fcc <= design_mah*5/4; }
constexpr bool seed_factory_fcc(int design, int fcc, bool initialized) {
    return fcc > design_mah*5/4 && fcc <= factory_mah &&
           (design == factory_mah || (design == design_mah && !initialized));
}

// Metalio 470, 424860-2000 step 6, 1870.7 mAh at ~1 A (official v2.0.94).
inline int estimate(int mv, bool charging) {
    constexpr int curve[] = {3300,3481,3565,3624,3663,3702,3757,3828,3919,4021,4211};
    if (mv <= 3300) return 0;
    if (charging) return std::min(100,(mv-3300)/10);
    for (int i=1;i<=10;++i) {
        if (mv <= curve[i]) {
            int span=curve[i]-curve[i-1];
            return (i-1)*10 + ((mv-curve[i-1])*10 + span/2)/span;
        }
    }
    return 100;
}

struct Sample {
    int mv=0, ma=0, soc=-1, design=-1, fcc=-1, remaining=-1;
    int level=-1, estimated=-1;
    bool chip=false, sealed=false;
    const char *model="--";
    bool charging() const { return ma>5 && level>=0 && level<100; }
    bool validVoltage() const { return mv>=2500 && mv<=5000; }
    bool validSoc() const {
        return validVoltage() && design==design_mah && usable_fcc(fcc) &&
               remaining>=0 && remaining<=fcc && soc>=0 && soc<=100;
    }
    void decode(const uint8_t *data) {
        auto word=[&](unsigned reg) { return data[reg-8] | int(data[reg-7])<<8; };
        model="BQ27220";
        mv=word(8); ma=int16_t(word(0x0c));
        design=word(0x3c); fcc=word(0x12); remaining=word(0x10);
        const int status=word(0x3a);
        sealed=(status&6)==6;
        // BATTPRES, INITCOMP, neither CFGUPDATE nor calibration.
        if ((word(0x0a)&8) && (status&0x421)==0x20 && word(0x2c)<=100) soc=word(0x2c);
    }
};

struct CapacityCheck {
    bool seeded=false;
    unsigned consecutive=0;
    bool observe(const Sample &s) {
        if (!s.sealed || !s.validSoc() || (seeded && s.fcc!=design_mah)) {
            consecutive=0;
            return false;
        }
        return ++consecutive>=2;
    }
};

class Filter {
    uint8_t values[60]{};
    int sum=0, pos=0, level=-1, direction=0;
    bool hardware=false, pending=false, full=false;
    uint32_t since=0, last=0, step=0;
public:
    void interrupted() { pending=false; }
    void reset() { *this=Filter{}; }
    void apply(Sample &s, uint32_t now, bool configured) {
        const int dir=s.ma>5 ? 1 : s.ma< -5 ? -1 : 0;
        s.estimated=estimate(s.mv,dir>0);
        const bool first=level<0 || now-last>120000;
        if (now-last>2000 || first) pending=false;
        if (first || s.mv<4280) full=false;
        if (s.mv<4300) pending=false;
        else if (!pending) { pending=true; since=now; }
        else if (now-since>=30000) full=true;
        // A smaller FCC can clamp the previous remaining capacity to 100%.
        // Retain raw SOC for diagnostics, but don't hide charging prematurely.
        s.chip=configured && s.validSoc() && (s.soc<100 || full);
        if (first || (direction>0)!=(dir>0) || hardware!=s.chip) {
            std::fill_n(values,60,s.estimated);
            sum=s.estimated*60;
            step=now;
        }
        sum+=s.estimated-values[pos];
        values[pos]=s.estimated;
        pos=(pos+1)%60;
        if (s.chip) {
            if (first || !hardware || s.soc>level) { level=s.soc; step=now; }
            else if (s.soc<level && now-step>=30000) { --level; step=now; }
        } else {
            const int target=full ? 100 : std::min(99,(sum+30)/60);
            if (first) { level=target; step=now; }
            else if (now-step>=30000) {
                if ((dir>0 || full) && target>level) { ++level; step=now; }
                else if (dir<=0 && !full && target<level) { --level; step=now; }
            }
        }
        s.level=level;
        last=now; direction=dir; hardware=s.chip;
    }
};
} // namespace m5::s31_battery
