#pragma once
#include "CalendarStrings.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <iterator>

namespace almanac {
struct Date { int year, month, day; };
constexpr int length(int year, int month)
{
    constexpr int sizes[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    return sizes[month-1] + (month == 2 && year%4 == 0 && (year%100 != 0 || year%400 == 0));
}
constexpr int before_year(int y)
{
    --y;
    return 365*y + y/4 - y/100 + y/400;
}
// Day zero is Monday, 1900-01-01. No Unix timestamps for historical dates.
constexpr int index_of(Date d)
{
    int n = before_year(d.year) - before_year(1900) + d.day - 1;
    for (int m = 1; m < d.month; ++m) n += length(d.year, m);
    return n;
}
constexpr int limit = index_of({2101,1,1});
constexpr int start = index_of({2020,1,1});
constexpr int end_flash = index_of({2041,1,1});
inline Date date_of(int n)
{
    int y = 1900 + n / 365;
    while (index_of({y,1,1}) > n) --y;
    n -= index_of({y,1,1});
    int m = 1;
    while (n >= length(y,m)) { n -= length(y,m); ++m; }
    return {y,m,n+1};
}
struct Record {
    unsigned char month, day, year, month_gz, day_gz, clash, term, festival, holiday;
    unsigned char yi[5], ji[5], checksum[2];
    bool work() const { return holiday & 128; }
    bool off() const { return holiday && !work(); }
    bool valid() const
    {
        unsigned crc = 65535;
        auto p = reinterpret_cast<const unsigned char *>(this);
        for (int i=0; i<19; ++i) {
            crc ^= unsigned(p[i]) << 8;
            for (int k=0;k<8;++k) crc = ((crc<<1) ^ (crc&32768 ? 4129 : 0)) & 65535;
        }
        if (crc != (checksum[0] | unsigned(checksum[1])<<8)) return false;
        for (int i=0;i<5;++i)
            if (yi[i]>=std::size(activity) || ji[i]>=std::size(activity)) return false;
        return month && month<std::size(months) && day && day<std::size(days) &&
               year<std::size(years) && month_gz<std::size(gz) && day_gz<std::size(gz) &&
               clash<std::size(clashes) && term<std::size(terms) &&
               festival<std::size(festivals) && (holiday&127)<std::size(holidays);
    }
};
static_assert(sizeof(Record)==21 && limit==73414);
inline constexpr Record built_in[] = {
#include "CalendarDays.inc"
};
static_assert(std::size(built_in)==end_flash-start);

class Window {
    // Include adjacent cells, holiday runs and the next solar term in a single read.
    std::array<Record,64> entries{};
    int first = -100;
public:
    void load(int month_start, const char *path="/sdcard/.reader/calendar/calendar.bin")
    {
        if (month_start>=start && month_start<end_flash) { first = -100; return; }
        first = std::max(0,month_start-10);
        entries.fill({});
        FILE *f = std::fopen(path,"rb");
        if (!f) return;
        char tag[sizeof(signature)-1];
        const int count = std::min(int(entries.size()),limit-first);
        if (std::fread(tag,1,sizeof(tag),f)==sizeof(tag) && !std::memcmp(tag,signature,sizeof(tag)) &&
            std::fseek(f,sizeof(tag)+first*sizeof(Record),SEEK_SET)==0) {
            const auto got = std::fread(entries.data(),sizeof(Record),count,f);
            for (size_t i=0;i<entries.size();++i)
                if (i>=got || !entries[i].valid()) entries[i]={};
        }
        std::fclose(f);
    }
    const Record *get(int n) const
    {
        if (n>=start && n<end_flash) return &built_in[n-start];
        if (n<first || n-first>=int(entries.size())) return nullptr;
        const auto &value = entries[n-first];
        return value.month ? &value : nullptr;
    }
};
} // namespace almanac
