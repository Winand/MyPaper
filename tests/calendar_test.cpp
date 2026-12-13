#include "calendar/CalendarData.h"
#include <cassert>
#include <cstdio>
using namespace almanac;

int main()
{
    constexpr auto file="sdcard/.reader/calendar/calendar.bin";
    FILE *f=std::fopen(file,"rb");
    assert(f);
    char tag[16];
    assert(std::fread(tag,1,16,f)==16 && !std::memcmp(tag,signature,16));
    Window page;
    int n=0;
    for (int y=1900;y<=2100;++y) for (int m=1;m<=12;++m) {
        page.load(n,file);
        for (int d=1;d<=length(y,m);++d,++n) {
            auto date=date_of(n);
            assert(date.year==y && date.month==m && date.day==d);
            assert(index_of(date)==n);
            Record value{};
            assert(std::fread(&value,sizeof(value),1,f)==1 && value.valid());
            assert(page.get(n) && !std::memcmp(page.get(n),&value,sizeof(value)));
            value.yi[0]^=1;
            assert(!value.valid());
        }
    }
    assert(n==limit && std::fgetc(f)==EOF);
    std::fclose(f);
    static_assert(length(1900,2)==28 && length(2000,2)==29 && length(2100,2)==28);
    assert(!page.get(limit) && !page.get(-1));
    page.load(index_of({1900,1,1}),"no-card");
    assert(!page.get(0));
    assert(page.get(start) && page.get(end_flash-1) && !page.get(end_flash));
    auto oct=index_of({2026,10,1});
    assert(oct%7==3 && page.get(oct)->off() && page.get(oct+9)->work());
    assert(!std::strcmp(days[page.get(oct)->day],"廿一"));
    assert(!std::strcmp(festivals[page.get(index_of({2026,2,17}))->festival],"春节"));
    std::printf("Calendar verified: %d days, %d built in.\n",n,end_flash-start);
}
