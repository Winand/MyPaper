#include "weather/WeatherSnapshot.h"
#include <cassert>
#include <fstream>
#include <iostream>
using namespace weather;

int main()
{
    const std::string path="tmp/weather-test.bin";
    std::remove(path.c_str());
    std::remove((path+".bak").c_str());
    Forecast f, restored;
    Config cfg;
    cfg.host="example.test";
    cfg.private_key="SECRET-KEY-DO-NOT-STORE";
    Place p{"杭州","30.25","120.15",""};
    f.now.temperature=21.5f;
    f.now.text="多云";
    f.air_quality="优";
    f.hours_used=hour_count;
    f.hours.back().wind_level="3";
    f.days_used=day_count;
    for (auto &d:f.days) {
        d.date="2026-12-13";
        d.low=-4;
        d.high=12;
        d.icon=101;
        d.description="晴";
    }
    int64_t saved=0;
    assert(!disk::load(restored,p,cfg,1,saved,path));
    assert(disk::save(f,p,cfg,1,123,path));
    assert(disk::save(f,p,cfg,1,456,path));
    {
        std::ifstream in(path,std::ios::binary);
        std::string contents((std::istreambuf_iterator<char>(in)),{});
        assert(contents.find(cfg.private_key)==std::string::npos);
    }
    assert(!disk::load(restored,p,cfg,2,saved,path));
    p.longitude="121";
    assert(!disk::load(restored,p,cfg,1,saved,path));
    p.longitude="120.15";
    cfg.source=Source::Amap;
    assert(!disk::load(restored,p,cfg,1,saved,path));
    cfg.source=Source::QWeather;
    assert(disk::load(restored,p,cfg,1,saved,path));
    assert(saved==456 && restored.now.text==f.now.text && restored.now.temperature==21.5f);
    assert(restored.hours_used==24 && restored.hours.back().wind_level=="3");
    assert(restored.days_used==7 && restored.days.back().description=="晴");
    assert(restored.air_quality=="优" && std::isnan(restored.now.rain));
    assert(std::rename(path.c_str(),(path+".bak").c_str())==0);
    assert(disk::load(restored,p,cfg,1,saved,path));
    assert(std::rename((path+".bak").c_str(),path.c_str())==0);
    std::fstream(path,std::ios::in|std::ios::out|std::ios::binary).put('X');
    assert(!disk::load(restored,p,cfg,1,saved,path));
    std::ofstream(path,std::ios::binary).put('X');
    assert(!disk::load(restored,p,cfg,1,saved,path));
    cfg.source=Source::Amap;
    p={"杭州","","","330100"};
    f.days_used=3;
    f.hours_used=0;
    assert(disk::save(f,p,cfg,1,0,path));
    assert(disk::load(restored,p,cfg,1,saved,path));
    assert(saved==0 && restored.days_used==3 && restored.hours_used==0);
    std::remove(path.c_str());
    std::cout<<"Weather snapshots OK, bytes="<<sizeof(disk::Snapshot)+4<<"\n";
}
