#include "../components/M5Unified/src/utility/power/S31Battery.hpp"
#include <cassert>
#include <cstdio>
using namespace m5::s31_battery;
int main() {
    static_assert(seed_factory_fcc(3000,2872,false));
    static_assert(seed_factory_fcc(2000,2872,false)); // previous partial setup
    static_assert(!seed_factory_fcc(2000,2872,true));
    static_assert(!seed_factory_fcc(2000,2500,false));
    static_assert(!seed_factory_fcc(2000,3100,false));
    static_assert(seed_factory_fcc(3000,3000,true));
    static_assert(seed_factory_fcc(2000,3000,false));
    static_assert(!seed_factory_fcc(2000,3000,true));
    static_assert(!seed_factory_fcc(2000,1840,false));
    static_assert(!seed_factory_fcc(3000,1870,true));
    assert(estimate(3300,false)==0 && estimate(4211,false)==100);
    assert(estimate(3702,false)==50 && estimate(3800,true)==50);
    for(int i=2500;i<5000;++i) assert(estimate(i,false)<=estimate(i+1,false));
    uint8_t raw[54]{};
    auto set=[&](int r,int v){raw[r-8]=uint8_t(v);raw[r-7]=uint8_t(v>>8);};
    set(8,3702); set(10,8); set(12,65536-120); set(16,920); set(18,1840);
    set(0x2c,50); set(0x3a,0x26); set(0x3c,2000);
    Sample s; s.decode(raw);
    assert(s.validSoc() && s.ma==-120 && s.remaining==920);
    Filter f; f.apply(s,0,true); assert(s.chip && s.level==50);
    s.soc=44; f.apply(s,29000,true); assert(s.level==50);
    f.apply(s,30000,true); assert(s.level==49);
    f.reset(); f.apply(s,31000,true); assert(s.level==44);
    s.soc=60; f.apply(s,32000,true); assert(s.level==60);
    s.design=3000; f.apply(s,33000,true); assert(!s.chip);
    for (int status : {0,0x420,0x21}) {
        set(0x3a,status); Sample invalid; invalid.decode(raw); assert(!invalid.validSoc());
    }
    f.reset(); s.mv=4340; s.ma=100;
    f.apply(s,0,false); assert(s.level==99 && s.charging());
    f.apply(s,30000,false); assert(s.level==99);
    for(int t=31;t<=60;++t) f.apply(s,t*1000,false);
    assert(s.level==100 && !s.charging());
    s.mv=4280; s.ma=0; f.apply(s,61000,false); f.apply(s,92000,false); assert(s.level==100);
    s.mv=4200; f.apply(s,93000,false); assert(s.level==99);
    f.reset(); s.mv=3702; f.apply(s,94000,false); assert(s.level==50);
    s.ma=50; s.mv=4100; f.apply(s,95000,false); f.apply(s,125000,false); assert(s.level==51);
    Sample migrated;
    migrated.mv=4192; migrated.ma=332; migrated.sealed=true; migrated.design=2000;
    migrated.fcc=2872; migrated.remaining=2402;
    CapacityCheck verify{true,0};
    assert(!verify.observe(migrated));
    migrated.soc=100; migrated.fcc=migrated.remaining=2000;
    assert(!verify.observe(migrated));
    assert(!verify.observe(Sample{}));
    assert(!verify.observe(migrated) && verify.observe(migrated));
    f.reset(); f.apply(migrated,0,true);
    assert(!migrated.chip && migrated.level==89 && migrated.charging());
    migrated.mv=4310;
    for(int t=1;t<=30;++t) f.apply(migrated,t*1000,true);
    assert(migrated.level<100 && migrated.charging());
    f.apply(migrated,31000,true);
    assert(migrated.chip && migrated.level==100 && !migrated.charging());
    puts("S31 battery tests passed");
}
