#include "activities/CalendarActivity.h"
#include "activities/ActivityManager.h"
#include "activities/StatusBarActivity.h"
#include "activities/WeatherActivity.h"
#include "calendar/CalendarData.h"
#include "calendar/CalendarLocale.h"
#include "time/time_basis.h"
#include "ui/UiLocale.h"
#include "weather/Weather.h"
#include <ctime>

namespace {
using namespace almanac;
using std::string;
using std::to_string;
constexpr int grid_y=226, grid_h=540, detail_y=grid_y+grid_h;
using ui_locale::TextId;
using ui_locale::text;
namespace cal = calendar_locale;

int today_index()
{
    if (!time_basis_system_clock_valid()) return -1;
    const time_t local = std::time(nullptr) + 60*time_basis_get_offset_minutes();
    tm t{};
    if (!gmtime_r(&local,&t)) return -1;
    int n=index_of({t.tm_year+1900,t.tm_mon+1,t.tm_mday});
    return n>=0 && n<limit ? n : -1;
}

string md(int n)
{
    auto d=date_of(n);
    return cal::month_day(d.month,d.day);
}

void label(const string &value,int x,int y,int width,int px,bool inverse=false,bool faint=false)
{
    if (value.empty()) return;
    auto s=app_status_bar::fit(value,width,px);
    system_font::draw_on_background(M5.Display,s,x-system_font::measure(s,px)/2,
        system_font::centered_y(s,y,px),px,inverse?TFT_WHITE:faint?0x8410:TFT_BLACK,
        inverse?TFT_BLACK:TFT_WHITE);
}

class CalendarActivity final : public StatusBarActivity {
    Window window;
    int today=-1, selected=-1, first=0, rows=5, year=0, month=0;
    bool picker=false;
    uint32_t checked=0;
    const weather::Forecast *forecast=nullptr;
    string city;

    const weather::Day *weather_day(Date d) const
    {
        if (!forecast) return nullptr;
        char iso[24];
        std::snprintf(iso,sizeof(iso),"%04d-%02d-%02d",d.year,d.month,d.day);
        for (size_t i=0;i<forecast->days_used;++i) {
            const auto &v=forecast->days[i];
            if (v.date==iso && std::isfinite(v.low) && std::isfinite(v.high)) return &v;
        }
        return nullptr;
    }

    void cell(int n)
    {
        const int pos=n-first, x=60+94*(pos%7), h=grid_h/rows;
        const int top=grid_y+(pos/7)*h, y=top+h/2;
        auto &g=M5.Display;
        g.fillRect(x-47,top,94,h-1,TFT_WHITE);
        if (n<0 || n>=limit) return;
        auto d=date_of(n);
        bool active=n==selected, faint=d.month!=month;
        if (active) g.fillRoundRect(x-45,top+4,90,h-8,12,TFT_BLACK);
        auto *r=window.get(n);
        label(to_string(d.day),x,y-(r?14:0),58,36,active,faint);
        if (n==today && !active) g.fillRect(x-14,y+(r?4:18),28,3,TFT_BLACK);
        if (r) {
            const char *sub=r->festival?festivals[r->festival]:r->term?terms[r->term]:
                            r->day==1?months[r->month]:days[r->day];
            label(sub,x,y+20,84,22,active,faint);
            if (r->holiday) label(text(r->work()?TextId::CalendarWorkMark:TextId::CalendarOffMark),x+33,top+19,21,18,active);
        }
        if (auto *v=weather_day(d)) weather::calendar_icon(v->icon,x-33,top+19,18,active);
    }

    void holiday_line(const Record &r)
    {
        string title, info;
        if (r.holiday) {
            title=string(holidays[r.holiday&127])+text(r.work()?TextId::CalendarWork:TextId::CalendarHoliday);
            if (r.off()) {
                int a=selected,b=selected;
                while (window.get(a-1) && window.get(a-1)->holiday==r.holiday) --a;
                while (window.get(b+1) && window.get(b+1)->holiday==r.holiday) ++b;
                info=md(a);
                if (b!=a) info+=(cal::chinese()?" 至 ":" – ")+md(b);
                info+=cal::chinese() ? "  共 "+to_string(b-a+1)+" 天" :
                    "  "+to_string(b-a+1)+(b==a?" day":" days");
            }
        } else {
            title=r.term?terms[r.term]:r.festival?festivals[r.festival]:text(selected%7>=5?TextId::CalendarWeekend:TextId::CalendarWeekday);
            for (int n=selected+1;n<=selected+120;++n) {
                auto *v=window.get(n);
                if (!v) break;
                if (!v->off()) continue;
                const auto left=to_string(n-selected);
                if (cal::chinese()) info=string(cal::traditional()?"距離":"距")+holidays[v->holiday]+
                    (cal::traditional()?"假期還有 ":"假期还有 ")+left+" 天";
                else info=left+(n-selected==1?" day until ":" days until ")+holidays[v->holiday];
                break;
            }
        }
        auto &g=M5.Display;
        g.drawFastHLine(30,921,624,0x8410);
        g.drawFastHLine(30,988,624,0x8410);
        g.fillRect(32,941,3,30,TFT_BLACK);
        g.drawRect(34,942,22,15,TFT_BLACK);
        g.drawRect(35,943,20,13,TFT_BLACK);
        int w=std::min(220,system_font::measure(title,24));
        label(title,70+w/2,955,220,24);
        int right=std::min(570-w,system_font::measure(info,22));
        if (right>0) label(info,654-right/2,955,right,22);
    }

    void items(const unsigned char *codes,bool good,int y)
    {
        auto &g=M5.Display;
        if (good) g.fillCircle(52,y,22,TFT_BLACK);
        else for (int radius=20;radius<=22;++radius) g.drawCircle(52,y,radius,TFT_BLACK);
        label(good?"宜":"忌",52,y,36,26,good);
        string s;
        for (int i=0;i<5 && codes[i];++i) {
            string next=s+(i?"   ":"")+activity[codes[i]];
            if (system_font::measure(next,26)>555) break;
            s=next;
        }
        label(s,98+system_font::measure(s,26)/2,y,555,26);
    }

    void details()
    {
        auto d=date_of(selected);
        auto &g=M5.Display;
        g.fillRect(0,detail_y,684,1216-detail_y,TFT_WHITE);
        label((d.day<10?"0":"")+to_string(d.day),84,841,130,80);
        auto *r=window.get(selected);
        if (!r) {
            label(cal::date(d.month,d.day,selected%7),343,840,380,32);
            label(text(TextId::CalendarMissing),342,980,640,28);
            label(string(text(TextId::CalendarCheck))+" /.reader/calendar/calendar.bin",342,1040,660,24);
            return;
        }
        label(string(months[r->month])+days[r->day]+(cal::chinese()?(cal::traditional()?"  週":"  周"):"  ")+cal::weekday(selected%7),286,820,282,30);
        label(string(years[r->year])+"年 "+gz[r->month_gz]+"月 "+gz[r->day_gz]+"日",286,869,282,22);
        if (auto *v=weather_day(d)) {
            weather::calendar_icon(v->icon,465,843,54);
            label(city+(v->description.empty()?"":" · "+v->description),580,823,166,22);
            label(to_string(std::lround(v->low))+"° / "+to_string(std::lround(v->high))+"°",580,866,166,26);
        }
        holiday_line(*r);
        items(r->yi,true,1036);
        items(r->ji,false,1101);
        g.drawFastHLine(30,1148,624,0x8410);
        label(string(text(TextId::CalendarAlmanac))+" · "+clashes[r->clash],134,1181,230,22);
        if (today<0) label(text(TextId::CalendarSetDate),530,1181,260,22);
        else for (int n=selected+1;n<=selected+18;++n) {
            auto *v=window.get(n);
            if (!v) break;
            if (!v->term) continue;
            label(string(terms[v->term])+" · "+md(n),537,1181,250,22);
            break;
        }
    }

    void draw_picker()
    {
        auto &g=M5.Display;
        label(text(TextId::CalendarPick),342,147,600,36);
        const char *buttons[]={"-10","-1","+1","+10"};
        for (int i=0;i<4;++i) {
            int x=85+171*i;
            g.drawRoundRect(x-68,211,136,80,15,TFT_BLACK);
            label(buttons[i],x,251,120,30);
        }
        label(to_string(year)+(cal::chinese()?" 年":""),342,390,600,52);
        for (int i=0;i<12;++i) {
            int x=126+216*(i%3), y=525+128*(i/3);
            bool chosen=year==date_of(selected).year && i+1==month;
            if (chosen) g.fillRoundRect(x-92,y-51,184,102,14,TFT_BLACK);
            else g.drawRoundRect(x-92,y-51,184,102,14,TFT_BLACK);
            label(cal::month(i+1),x,y,168,32,chosen);
        }
        label(text(TextId::CalendarRange),342,1012,644,24);
        label(text(TextId::Cancel),171,1125,300,32);
        label(text(TextId::RecorderToday),513,1125,300,32);
    }

    void draw()
    {
        auto &g=M5.Display;
        g.startWrite();
        g.setDither(false);
        g.setEpdMode(epd_mode_t::epd_text);
        g.fillScreen(TFT_WHITE);
        draw_header(ui_locale::text(ui_locale::TextId::Calendar));
        if (picker) draw_picker();
        else {
            const auto d=date_of(selected);
            year=d.year;
            month=d.month;
            int start_day=selected-d.day+1;
            first=start_day-start_day%7;
            rows=start_day-first+length(year,month)>35?6:5;
            window.load(start_day);
            string title=cal::chinese()?to_string(year)+"年"+cal::month(month):cal::month(month)+" "+to_string(year);
            label(title,26+system_font::measure(title,42)/2,124,350,42);
            for (int i:{-1,1}) {
                int x=534+104*i;
                for (int j=-2;j<=2;++j) {
                    g.drawLine(x+j-7*i,111,x+j+7*i,125,TFT_BLACK);
                    g.drawLine(x+j+7*i,125,x+j-7*i,139,TFT_BLACK);
                }
            }
            g.drawRoundRect(484,96,100,59,29,TFT_BLACK);
            label(text(TextId::RecorderToday),534,125,90,26);
            for (int i=0;i<7;++i) label(cal::weekday(i),60+94*i,200,80,24);
            g.drawFastHLine(13,grid_y-2,658,0x8410);
            for (int i=0;i<rows*7;++i) cell(first+i);
            for (int i=1;i<rows;++i) g.drawFastHLine(13,grid_y+grid_h*i/rows-1,658,0xBDF7);
            g.fillRect(13,detail_y-3,658,3,TFT_BLACK);
            details();
        }
        g.display();
        g.endWrite();
    }

    void choose(int n)
    {
        if (n<0 || n>=limit) return;
        int old=selected;
        selected=n;
        if (picker || date_of(n).month!=month || date_of(n).year!=year) {
            picker=false;
            draw();
        } else if (old!=n) {
            auto &g=M5.Display;
            g.startWrite();
            g.setEpdMode(epd_mode_t::epd_text);
            cell(old);
            cell(n);
            g.fillRect(13,detail_y-3,658,3,TFT_BLACK);
            details();
            int top=grid_y+(std::min(old,n)-first)/7*(grid_h/rows);
            g.display(0,top,684,1216-top);
            g.endWrite();
        }
    }

    void jump(int y,int m)
    {
        if (m<1) { --y; m=12; }
        if (m>12) { ++y; m=1; }
        choose(index_of({y,m,std::min(date_of(selected).day,length(y,m))}));
    }

public:
    void on_create() override {}
    void on_show() override
    {
        int now=today_index();
        if (selected<0 || (now>=0 && (selected==today || (today<0 && selected==start))))
            selected=now<0?start:now;
        today=now;
        forecast=weather::calendar_forecast(city);
        draw();
    }
    void on_overlay_dismiss(bool restored) override { if (!restored) draw(); }
    void on_standby_resume() override { on_show(); }
    void loop() override
    {
        StatusBarActivity::loop();
        if (uint32_t(lgfx::millis()-checked)<1000) return;
        checked=lgfx::millis();
        if (today_index()!=today) on_show();
    }
    bool on_key(int key) override
    {
        if (key==APP_KEY_BACK) {
            if (picker) { picker=false; draw(); }
            else ActivityManager::instance().pop();
        } else if (key==APP_KEY_UP || key==APP_KEY_DOWN) {
            int dir=key==APP_KEY_UP?-1:1;
            if (picker) { year=std::clamp(year+dir,1900,2100); draw(); }
            else choose(selected+dir);
        } else if (key==APP_KEY_OK) choose(today);
        else return false;
        return true;
    }
    bool on_touch(const TouchEvent &e) override
    {
        if (e.type==TouchEventType::Back) return on_key(APP_KEY_BACK);
        if (!picker && (e.type==TouchEventType::SwipeLeft || e.type==TouchEventType::SwipeRight)) {
            jump(year,month+(e.type==TouchEventType::SwipeLeft?1:-1));
            return true;
        }
        if (e.type!=TouchEventType::Tap) return false;
        int x=e.x,y=e.y;
        if (x<0 || x>=684 || y<72) return true;
        if (picker) {
            if (y>=190 && y<322) {
                constexpr int delta[]={-10,-1,1,10};
                year=std::clamp(year+delta[x/171],1900,2100);
                draw();
            } else if (y>=461 && y<973 && x>=18 && x<666) {
                jump(year,1+(x-18)/216+3*((y-461)/128));
            } else if (y>=1060) {
                if (x<342) on_key(APP_KEY_BACK);
                else choose(today);
            }
        } else if (y<178) {
            if (x<378) { picker=true; draw(); }
            else if (x<480) jump(year,month-1);
            else if (x<590) choose(today);
            else jump(year,month+1);
        } else if (y>=grid_y && y<detail_y && x>=13 && x<671) {
            choose(first+7*((y-grid_y)/(grid_h/rows))+(x-13)/94);
        }
        return true;
    }
};
} // namespace

void launch_calendar() { ActivityManager::instance().push(new CalendarActivity()); }
