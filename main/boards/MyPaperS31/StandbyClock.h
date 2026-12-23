#pragma once

#include "calendar/CalendarData.h"
#include "calendar/CalendarLocale.h"
#include "time/time_basis.h"
#include "ui/SystemFont.h"
#include <M5Unified.h>
#include <esp_timer.h>
#include <sys/time.h>
#include <ctime>
#include <string>

namespace mypaper::board::s31::standby {

// Fixed-width curved strokes keep the four large digits out of the glyph cache.
// Each segment is a quadratic Bezier, expressed in a 68 x 116 px cell.
class StandbyClock {
    int64_t minute = -1;
    int64_t check_at = 0;
    int day = -1;
    bool show_time = false, show_date = false;

    static void digit(int x, int value) {
        auto &g = M5.Display;
        int u=0, v=0;
        auto move = [&](int a,int b) { u=x+a; v=92+b; };
        auto line = [&](int a,int b) {
            int ox=u, oy=v;
            move(a,b);
            g.drawWideLine(ox,oy,u,v,3.7f,TFT_BLACK);
        };
        auto curve = [&](int cx,int cy,int a,int b) {
            int x0=u-x, y0=v-92;
            for (int k=1;k<=10;++k) {
                int j=10-k;
                line((j*j*x0+2*j*k*cx+k*k*a+50)/100,
                     (j*j*y0+2*j*k*cy+k*k*b+50)/100);
            }
        };
        auto loop = [&](int left,int right,int t,int bottom) {
            int mid=(t+bottom)/2;
            move(34,t);
            curve(right,t,right,mid);
            curve(right,bottom,34,bottom);
            curve(left,bottom,left,mid);
            curve(left,t,34,t);
        };
        switch (value) {
        case 0: loop(4,64,4,112); break;
        case 1: move(13,22); line(43,4); line(43,111); break;
        case 2: move(7,15); curve(18,4,35,4); curve(61,4,61,29);
            curve(61,46,39,64); curve(5,88,5,110); line(64,110); break;
        case 3: move(9,12); curve(20,4,35,4); curve(59,4,59,27);
            curve(59,55,23,55); curve(63,55,63,82);
            curve(63,112,29,112); curve(14,112,5,105); break;
        case 4: move(50,111); line(50,5); line(3,79); line(65,79); break;
        case 5: move(60,6); line(13,6); line(10,52); curve(62,42,62,80);
            curve(62,112,28,112); curve(16,112,6,106); break;
        case 6: loop(6,64,48,112); move(6,80); curve(2,4,46,4); curve(55,4,59,7); break;
        case 7: move(4,6); line(64,6); line(19,111); break;
        case 8: loop(8,60,4,55); loop(4,64,55,112); break;
        case 9: loop(4,62,4,68); move(62,36); curve(66,112,22,112); curve(13,112,9,109); break;
        default: move(12,58); line(56,58); break;
        }
    }

    static int label(const std::string &s,int y,int px,bool bold=false) {
        const int w=system_font::measure(s,px), x=(684-w)/2;
        const int top=system_font::centered_y(s,y,px);
        system_font::draw_left_sized(M5.Display,s,x,top,px);
        if (bold) system_font::draw_left_sized(M5.Display,s,x+1,top,px);
        return w;
    }

    static void date(int index,const tm &t,int y) {
        label(calendar_locale::date(t.tm_mon+1,t.tm_mday,(t.tm_wday+6)%7),y,35,true);
        if (!calendar_locale::chinese() || index<0 || index>=almanac::limit) return;
        almanac::Window window;
        window.load(index);
        auto *r=window.get(index);
        if (!r) return;
        // Calendar year labels end with the zodiac animal. Keep only the stems and branches.
        std::string year=almanac::years[r->year];
        if (year.size()>=9) year.resize(6);
        int w=label(year+"年    "+calendar_locale::lunar_month(almanac::months[r->month])+almanac::days[r->day],y+57,26);
        for (int x:{342-w/2-64,342+w/2+20}) M5.Display.fillRect(x,y+56,44,2,0xAD55);
    }

    static int date_center(bool time_enabled) { return time_enabled ? 272 : 150; }
    static int date_height() { return calendar_locale::chinese() ? 136 : 84; }
    static constexpr int time_bottom = 230;

    void draw(time_t now,bool first) {
        const bool valid=now>=1704067200;
        const time_t local=now+time_basis_get_offset_minutes()*60;
        const int64_t next=valid ? local/60 : -2;
        if (!first && (minute==next || (!show_time && valid && minute>=0 && minute/1440==next/1440))) return;
        tm t{};
        if (valid) gmtime_r(&local,&t);
        int index=show_date && valid ? almanac::index_of({t.tm_year+1900,t.tm_mon+1,t.tm_mday}) : -1;
        auto &g=M5.Display;
        const bool calendar=show_date && (first || day!=index);
        const int date_y=date_center(show_time);
        const int date_h=date_height();
        if (!first) {
            g.startWrite();
            g.setEpdMode(lgfx::epd_mode_t::epd_text);
        }
        if (first && show_time) g.fillRect(0,70,684,time_bottom-70,TFT_WHITE);
        if (calendar) {
            g.fillRect(0,date_y-42,684,date_h,TFT_WHITE);
            if (valid) date(index,t,date_y);
        }
        constexpr int cells[]={160,242,374,456};
        constexpr int units[]={600,60,10,1};
        int left=684,right=0;
        for (int i=0;show_time && i<4;++i) {
            int n=valid ? (next%1440)/units[i] % (i==2?6:10) : -1;
            if (!first && minute>=0 && valid && (minute%1440)/units[i]%(i==2?6:10)==n) continue;
            left=std::min(left,cells[i]-4);
            right=cells[i]+72;
            if (!first) g.fillRect(cells[i]-4,86,76,128,TFT_WHITE);
            digit(cells[i],n);
        }
        if (first && show_time) for (int y:{126,176}) g.fillCircle(342,y,7,TFT_BLACK);
        if (!first) {
            if (calendar && show_time) g.display(0,86,684,date_y-42+date_h-86);
            else if (calendar) g.display(0,date_y-42,684,date_h);
            else if (right>left) g.display(left,86,right-left,128);
            g.endWrite();
            g.waitDisplay();
        }
        day=index;
        minute=next;
    }
public:
    static int content_top(bool time_enabled, bool date_enabled) {
        if (date_enabled) return date_center(time_enabled) - 42 + date_height();
        return time_enabled ? time_bottom : 0;
    }

    void begin(bool time_enabled, bool date_enabled) {
        show_time=time_enabled;
        show_date=date_enabled;
        if (!show_time && !show_date) return;
        if (M5.Display.width()==684 && M5.Display.height()==1216) draw(std::time(nullptr),true);
    }
    // Sleeping callers must observe a minute rollover even after a recent
    // background wake. Only throttle the continuously polled media/test UI.
    bool refresh() {
        const auto previous = minute;
        if (minute!=-1) draw(std::time(nullptr),false);
        return show_time && minute >= 0 && minute != previous;
    }
    void poll() {
        const auto now=esp_timer_get_time();
        if (now<check_at) return;
        check_at=now+250000;
        refresh();
    }
    bool displays_time() const { return show_time; }
    int64_t deadline() const {
        if (minute<0) return 0;
        timeval tv{};
        gettimeofday(&tv,nullptr);
        const auto us=esp_timer_get_time();
        const auto local=tv.tv_sec+time_basis_get_offset_minutes()*60;
        const int period=show_time ? 60 : 86400;
        if (local/period!=minute/(period/60)) return us;
        return us+(period-local%period)*1000000LL-tv.tv_usec;
    }
};
} // namespace mypaper::board::s31::standby
