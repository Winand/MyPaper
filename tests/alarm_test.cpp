#include "clock/Alarm.h"
#include <cassert>
#include <initializer_list>
#include <cstdio>

using namespace clock_alarm;
int main() {
    assert(!should_ring(-1,250000));
    assert(should_ring(0,250000) && should_ring(59,250000));
    assert(!should_ring(60,0) && !should_ring(3600,250000));
    assert(should_ring(65,70000000));
    Setting s{420,Once,true,true};
    const int64_t seven=7*3600;
    assert(next_local(s,seven-1)==seven);
    assert(next_local(s,seven)==day+seven);
    s.minute=0;
    assert(next_local(s,day-1)==day);
    s.enabled=false;
    assert(!next_local(s,day-1));
    assert(earlier(0,10)==10 && earlier(20,0)==20 && earlier(20,10)==10);
    assert(earlier(10,20)==10 && earlier(0,0)==0 && earlier(20,20)==20);
    for (auto repeat:{Once,Daily,Weekdays,Weekend}) {
        for (int d=0;d<14;++d) for (int m=0;m<1440;++m) {
            s={m,repeat,true,true};
            const auto now=d*day+seven;
            const auto next=next_local(s,now);
            assert(next>now && next<=now+7*day && next%day==m*60);
            // 1970-01-01 Thursday, Saturday and Sunday are remainders 2 and 3.
            for (auto t=d*day+m*60;t<=next;t+=day) {
                const auto dow=(t/day)%7;
                bool weekend=dow==2 || dow==3;
                bool match=t>now && (repeat==Once || repeat==Daily ||
                                      (repeat==Weekend?weekend:!weekend));
                assert(match==(t==next));
            }
        }
    }
    std::puts("Alarm schedule and wake priority OK");
}
