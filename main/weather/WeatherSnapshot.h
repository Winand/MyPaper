#pragma once
#include "Weather.h"
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cerrno>
#include <sys/stat.h>
#ifdef ESP_PLATFORM
#include <esp_heap_caps.h>
#endif

namespace weather::disk {
// Versioned, fixed-size snapshot. Never write a Config, pointers or std::string objects.
struct ConditionsRow {
    char time[24], text[96], level[32];
    int32_t icon;
    float temperature, feels_like, humidity, wind, rain, visibility, pressure, uv;
};
struct DayRow {
    char date[11], sunrise[24], sunset[24], text[96];
    int32_t icon;
    float low, high, rain;
};
struct Snapshot {
    int64_t timestamp;
    uint32_t version;
    uint8_t source, language, hours, days;
    char host[host_limit+1], latitude[32], longitude[32], adcode[32], air[96];
    ConditionsRow now, hourly[hour_count];
    DayRow daily[day_count];
};
static_assert(sizeof(Snapshot)<8192);

inline uint32_t crc(const Snapshot &s)
{
    uint32_t value=0xffffffffu;
    auto p=reinterpret_cast<const unsigned char *>(&s);
    for (size_t i=0;i<sizeof(s);++i) {
        value^=p[i];
        for (int j=0;j<8;++j) value=(value>>1) ^ ((value&1)?0xedb88320u:0u);
    }
    return ~value;
}

inline auto allocate()
{
#ifdef ESP_PLATFORM
    void *p=heap_caps_calloc(1,sizeof(Snapshot),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
#else
    void *p=std::calloc(1,sizeof(Snapshot));
#endif
    return std::unique_ptr<Snapshot,decltype(&std::free)>(static_cast<Snapshot *>(p),std::free);
}

template<size_t N>
bool put(char (&out)[N],const std::string &s)
{
    if (s.size()>=N) return false;
    std::memcpy(out,s.c_str(),s.size()+1);
    return true;
}
template<size_t N>
std::string_view field(const char (&s)[N])
{
    auto z=static_cast<const char *>(std::memchr(s,0,N));
    return {s,z?size_t(z-s):N};
}

inline bool encode(ConditionsRow &r,const Conditions &c)
{
    r.icon=c.icon;
    r.temperature=c.temperature;
    r.feels_like=c.feels_like;
    r.humidity=c.humidity;
    r.wind=c.wind;
    r.rain=c.rain;
    r.visibility=c.visibility;
    r.pressure=c.pressure;
    r.uv=c.uv;
    return put(r.time,c.time) && put(r.text,c.text) && put(r.level,c.wind_level);
}
inline void decode(Conditions &c,const ConditionsRow &r)
{
    c.time=field(r.time);
    c.text=field(r.text);
    c.wind_level=field(r.level);
    c.icon=r.icon;
    c.temperature=r.temperature;
    c.feels_like=r.feels_like;
    c.humidity=r.humidity;
    c.wind=r.wind;
    c.rain=r.rain;
    c.visibility=r.visibility;
    c.pressure=r.pressure;
    c.uv=r.uv;
}

inline bool save(const Forecast &f,const Place &p,const Config &cfg,uint8_t lang,int64_t timestamp,
                 const std::string &path)
{
    auto s=allocate();
    if (!s || !f.available() || f.days_used>day_count || f.hours_used>hour_count) return false;
    s->version=1;
    s->timestamp=timestamp;
    s->source=uint8_t(cfg.source);
    s->language=lang;
    s->hours=f.hours_used;
    s->days=f.days_used;
    if (!put(s->host,cfg.host) || !put(s->latitude,p.latitude) || !put(s->longitude,p.longitude) ||
        !put(s->adcode,p.adcode) || !put(s->air,f.air_quality) || !encode(s->now,f.now)) return false;
    for (size_t i=0;i<s->hours;++i) if (!encode(s->hourly[i],f.hours[i])) return false;
    for (size_t i=0;i<s->days;++i) {
        const auto &d=f.days[i];
        auto &r=s->daily[i];
        if (!put(r.date,d.date) || !put(r.sunrise,d.sunrise) || !put(r.sunset,d.sunset) ||
            !put(r.text,d.description)) return false;
        r.icon=d.icon;
        r.low=d.low;
        r.high=d.high;
        r.rain=d.rain;
    }
    const auto sum=crc(*s);
    const auto tmp=path+".tmp", bak=path+".bak";
    FILE *file=std::fopen(tmp.c_str(),"wb");
    if (!file) return false;
    const bool written=std::fwrite(s.get(),sizeof(*s),1,file)==1 &&
                       std::fwrite(&sum,sizeof(sum),1,file)==1;
    if (std::fclose(file)!=0 || !written) { std::remove(tmp.c_str()); return false; }
    // FAT cannot rename over an existing file. Keep a recoverable copy during replacement.
    struct stat st{};
    bool old=stat(path.c_str(),&st)==0;
    if (!old && errno!=ENOENT) return false;
    if (old) {
        std::remove(bak.c_str());
        if (std::rename(path.c_str(),bak.c_str())!=0) return false;
    }
    if (std::rename(tmp.c_str(),path.c_str())!=0) {
        if (old) std::rename(bak.c_str(),path.c_str());
        return false;
    }
    std::remove(bak.c_str());
    return true;
}

inline bool read_file(const std::string &path,Snapshot &s)
{
    FILE *file=std::fopen(path.c_str(),"rb");
    if (!file) return false;
    uint32_t sum=0;
    bool ok=std::fread(&s,sizeof(s),1,file)==1 && std::fread(&sum,sizeof(sum),1,file)==1 &&
            std::fgetc(file)==EOF && !std::ferror(file);
    std::fclose(file);
    return ok && s.version==1 && s.hours<=hour_count && s.days<=day_count && sum==crc(s);
}

inline bool load(Forecast &f,const Place &p,const Config &cfg,uint8_t lang,int64_t &timestamp,
                 const std::string &path)
{
    auto s=allocate();
    if (!s || (!read_file(path,*s) && !read_file(path+".bak",*s))) return false;
    if (s->source!=uint8_t(cfg.source) || s->language!=lang || field(s->host)!=cfg.host ||
        field(s->latitude)!=p.latitude || field(s->longitude)!=p.longitude || field(s->adcode)!=p.adcode)
        return false;
    for (size_t i=0;i<s->days;++i) {
        const auto &r=s->daily[i];
        if (field(r.date).size()!=10 || !std::isfinite(r.low) || !std::isfinite(r.high) ||
            r.low>r.high || r.low < -110 || r.high>70) return false;
    }
    decode(f.now,s->now);
    f.air_quality=field(s->air);
    f.hours_used=s->hours;
    f.days_used=s->days;
    for (size_t i=0;i<s->hours;++i) decode(f.hours[i],s->hourly[i]);
    for (size_t i=0;i<s->days;++i) {
        const auto &r=s->daily[i];
        auto &d=f.days[i];
        d.date=field(r.date);
        d.description=field(r.text);
        d.sunrise=field(r.sunrise);
        d.sunset=field(r.sunset);
        d.icon=r.icon;
        d.low=r.low;
        d.high=r.high;
        d.rain=r.rain;
    }
    timestamp=s->timestamp;
    return f.available();
}
} // namespace weather::disk
