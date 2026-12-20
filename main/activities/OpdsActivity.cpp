#include "activities/OpdsActivity.h"
#include "ui/UiIconData.h"
#include "activities/ActivityManager.h"
#include "activities/FileBrowserActivity.h"
#include "activities/ReadingHomeActivity.h"
#include "activities/StatusBarActivity.h"
#include "activities/TextInputActivity.h"
#include "activities/recent_books.h"
#include "opds/Client.h"
#include "ui/BookshelfLayout.h"
#include "ui/ShelfSearchIcon.h"
#include "ui/BatteryStatus.h"
#include "ui/ReadingNavigation.h"
#include "ui/ShelfStatusBar.h"
#include "ui/SystemFont.h"
#include <algorithm>
#include <ctime>
#include <cstdio>
#include <esp_heap_caps.h>

extern void launch_reader(const char *);
extern void launch_epub_reader(const char *);
extern void launch_mobi_reader(const char *);
extern void launch_fb2_reader(const char *);
extern void launch_markdown_reader(const char *);
extern bool draw_bookshelf_cover(const RecentBook &,int,int,int,int,bool *);

namespace {
using Id=ui_locale::TextId;
using ui_locale::text;
using namespace opds;
constexpr int rows=8, top=200, rowH=101;
void label(const std::string &s,int x,int cy,int width,int px=29,bool right=false) {
    auto &d=M5.Display;
    auto cut=system_font::ellipsize(s,width,px);
    int y=system_font::centered_y(cut,cy,px);
    if(right) system_font::draw_right_sized(d,cut,x,y,px);
    else system_font::draw_left_sized(d,cut,x,y,px);
}
void center(const std::string &s,int x,int cy,int width,int px=27) {
    auto cut=system_font::ellipsize(s,width,px);
    label(cut,x-system_font::measure(cut,px)/2,cy,width,px);
}
std::string display_name(const Server &s) { return s.name.empty()?origin(s.url):s.name; }
enum class View { Servers, Edit, Catalog, Confirm };
struct Position { std::string url; int page=0, focus=0; std::string query{}; };
struct Parent { Position position; Catalog catalog; };
constexpr int choices=6;
constexpr int choiceTop=560, choiceHeight=64;
std::vector<std::string> wrap_text(const std::string &value,int width,int px) {
    std::vector<std::string> lines;
    size_t start=0;
    while(start<value.size()) {
        size_t end=start,space=start;
        int advance=0;
        while(end<value.size()) {
            auto next=end+1;
            while(next<value.size() && (value[next]&0xc0)==0x80) ++next;
            advance+=system_font::measure(value.substr(end,next-end),px);
            if(end>start && advance>width) {
                if(space>start+(end-start)/2) end=space;
                break;
            }
            if(value[end]==' ') space=end;
            end=next;
        }
        lines.push_back(value.substr(start,end-start));
        start=value.find_first_not_of(' ',end);
    }
    return lines;
}
void open_book(const std::string &path,const std::string &ext) {
    if(ext=="mobi" || ext=="azw3" || ext=="azw") launch_mobi_reader(path.c_str());
    else if(ext=="txt") launch_reader(path.c_str());
    else if(ext=="md") launch_markdown_reader(path.c_str());
    else if(ext=="fb2" || ext=="fbz") launch_fb2_reader(path.c_str());
    else launch_epub_reader(path.c_str());
}
std::string size_label(uint64_t bytes) {
    if(!bytes) return {};
    char buf[40];
    if(bytes<1024*1024) std::snprintf(buf,sizeof(buf),"%llu KB",(unsigned long long)((bytes+1023)/1024));
    else std::snprintf(buf,sizeof(buf),"%.1f MB",double(bytes)/(1024*1024));
    return buf;
}

class OpdsActivity final : public StatusBarActivity {
    const bool settings;
    std::vector<Server> list=servers();
    Server server;
    View view=View::Servers;
    bool existing=false, deleting=false;
    bool httpWarning=false, proceed=false;
    static constexpr bookshelf_layout::Rect httpContinue{354,666,244,82};
    int focus=0,page=0;
    Catalog catalog;
    std::vector<Parent> history;
    Entry detail;
    int choice=0;
    const Entry &selected() const {
        return detail.book ? detail : catalog.entries[page*rows+focus];
    }
    void remember() {
        // Keep the latest parents within a shared budget. Older positions still
        // work via a fresh fetch, including their original page and selection.
        history.push_back({{current.url,page,focus,current.query},std::move(catalog)});
        size_t left=512*1024;
        for(auto it=history.rbegin();it!=history.rend();++it) {
            size_t used=it->catalog.memory();
            if(used>left || it-history.rbegin()>=3 ||
               heap_caps_get_free_size(MALLOC_CAP_SPIRAM)<1024*1024) it->catalog={};
            else left-=used;
        }
    }
    void show_catalog(Catalog data,Position pos) {
        view=View::Catalog;
        detail={};
        catalog=std::move(data);
        current=std::move(pos);
        page=std::min(current.page,pages()-1);
        focus=std::clamp(current.focus,0,std::max(0,count()-1));
    }
    void parent() {
        previousPages.clear();
        auto &last=history.back();
        if(last.catalog.title.empty()) { browse(last.position,Move::Back); return; }
        show_catalog(std::move(last.catalog),std::move(last.position));
        history.pop_back();
        draw();
    }
    Position current, pending;
    enum class Move { Root, Forward, Back, Retry, Search, Page } move=Move::Root;
    Search search;
    std::string submittedQuery, imagePath;
    std::vector<std::string> previousPages;
    std::shared_ptr<Job> artwork;
    std::vector<std::string> summaryLines;
    int summaryPage=-1;
    unsigned lastBytes=0;
    bool can_search() const { return view==View::Catalog && search.available(); }
    void input_search() {
        TextInputOptions o;
        o.title=text(Id::OpdsSearch);
        o.initial_text=current.query;
        o.max_bytes=180;
        o.text_refresh=o.unified_status_bar=true;
        launch_text_input(o,[this](const std::string &s) {
            if(s.find_first_not_of(" ")!=s.npos) submittedQuery=s;
        });
    }
    void stop_cover() {
        if(artwork) artwork->cancel=true;
        artwork.reset();
    }
    void select_book() {
        choice=0;
        view=View::Confirm;
        summaryPage=-1;
        const auto &b=selected();
        summaryLines.clear();
        imagePath=local_image(b.cover);
        if(!imagePath.empty() || b.cover.empty()) return;
        artwork=std::make_shared<Job>();
        artwork->server=server;
        artwork->image=true;
        artwork->request.url=b.cover;
        if(!start(artwork)) artwork.reset();
    }
    void draw_cover() {
        auto &d=M5.Display;
        d.fillRect(36,218,148,201,TFT_WHITE);
        RecentBook cover;
        cover.cover_path=imagePath;
        if(imagePath.empty() || !draw_bookshelf_cover(cover,36,218,148,201,nullptr)) {
            d.drawRect(36,218,148,201,TFT_DARKGRAY);
            center("OPDS",110,318,136,24);
        }
    }
    void jump(bool last) {
        const auto &url=last?catalog.last:catalog.first;
        if(!url.empty()) browse({url,last?10000:0,0,current.query},Move::Page);
        else {
            page=last?pages()-1:0;
            focus=0;
            draw();
        }
    }
    std::shared_ptr<Job> job;
    std::string message;
    uint32_t lastProgress=0, indicators=0;
    std::string clock;
    uint32_t lastStatus=0;
    bool charging=false;
    static constexpr Id fields[]={Id::OpdsName,Id::OpdsAddress,Id::OpdsUser,Id::Password,Id::OpdsVerify,Id::Delete};
    int count() const {
        if(view==View::Servers) return int(list.size())+(settings && list.size()<max_servers);
        if(view==View::Edit) return existing?6:5;
        if(view==View::Confirm) return int(selected().editions.size());
        return std::min(rows,std::max(0,int(catalog.entries.size())-page*rows));
    }
    int pages() const { return std::max(1,(int(catalog.entries.size())+rows-1)/rows); }
    void draw() {
        auto &d=M5.Display;
        d.startWrite();
        d.setEpdMode(epd_mode_t::epd_text);
        d.fillScreen(TFT_WHITE);
        if(settings) draw_header(text(Id::OpdsLibraries));
        else {
            lastStatus=lgfx::millis();
            indicators=shelf_status_bar::indicator_state();
            charging=battery_status::charging();
            clock=shelf_status_bar::draw(indicators);
            draw_opds_switch(true);
            draw_icon_1bpp(d,ui_icons::shelf_menu,600,121);
            d.drawFastHLine(36,195,612,TFT_DARKGRAY);
            reading_navigation::draw(reading_navigation::Tab::Bookshelf);
        }
        std::string title=view==View::Servers?text(Id::OpdsLibraries):
            view==View::Edit?(existing?display_name(server):text(Id::OpdsAdd)):
            catalog.title.empty()?display_name(server):catalog.title;
        if(view==View::Confirm) title=text(summaryPage>=0?Id::OpdsSummary:Id::OpdsDetails);
        else if(view==View::Catalog && !current.query.empty()) title=current.query;
        label(title,36,121,settings?612:can_search()?230:312,34);
        if(can_search()) bookshelf_layout::draw_search(true);
        if(view==View::Confirm) {
            const auto &book=selected();
            if(summaryPage>=0) {
                for(int i=0;i<20 && summaryPage*20+i<int(summaryLines.size());++i)
                    label(summaryLines[summaryPage*20+i],38,226+i*39,606,27);
                center("<    "+std::to_string(summaryPage+1)+" / "+std::to_string((summaryLines.size()+19)/20)+"    >",342,1050,470);
            } else {
            draw_cover();
            auto lines=wrap_text(book.title,435,30);
            label(lines.empty()?book.title:lines.front(),206,250,438,30);
            if(lines.size()>1) label(lines[1],206,293,438,30);
            label(book.author,206,345,438,25);
            label(book.language+"   "+book.published,206,394,438,23);
            label(book.summary.empty()?text(Id::OpdsNoSummary):book.summary,36,460,570,24);
            if(!book.summary.empty()) label(">",642,460,34,27,true);
            center(text(Id::OpdsChoose),342,523,606,25);
            int first=choice/choices*choices;
            for(int i=first;i<std::min(count(),first+choices);++i) {
                const auto &v=book.editions[i];
                int y=choiceTop+(i-first)*choiceHeight;
                std::string name=v.format;
                if(v.images!=Images::Unknown) {
                    name+=" · ";
                    name+=text(v.images==Images::With?Id::OpdsWithImages:Id::OpdsNoImages);
                }
                d.drawRoundRect(36,y,612,56,12,TFT_BLACK);
                if(i==choice) d.fillRoundRect(20,y+10,5,36,2,TFT_BLACK);
                label(name,54,y+28,426,25);
                label(local_book(v.url).empty()?size_label(v.bytes):text(Id::OpdsOpen),628,y+28,142,23,true);
            }
            if(count()>choices) {
                center("<",118,985,54);
                center(">",566,985,54);
                center(std::to_string(first/choices+1)+" / "+std::to_string((count()+choices-1)/choices),223,985,130,22);
            }
            center(text(Id::Cancel),360,985,148,26);
            }
        } else for(int i=0;i<count();i++) {
            int y=top+i*rowH;
            std::string name,detail,action;
            if(view==View::Servers) {
                if(i==int(list.size())) name="+ "+std::string(text(Id::OpdsAdd));
                else { name=display_name(list[i]); detail=origin(list[i].url); }
                action=">";
            } else if(view==View::Edit) {
                name=text(i==5 && deleting?Id::OpdsRemove:fields[i]);
                if(i==0) detail=server.name;
                if(i==1) detail=server.url;
                if(i==2) detail=server.user;
                if(i==3 && !server.password.empty()) detail="********";
                if(i<4) action=">";
            } else {
                const auto &entry=catalog.entries[page*rows+i];
                name=entry.title;
                detail=entry.author;
                action=entry.book?(entry.ext.empty()?"—":entry.ext):">";
                if(entry.editions.size()>1) action=std::to_string(entry.editions.size())+" >";
                if(!local_book("entry:"+entry.url).empty()) action=text(Id::OpdsOpen);
            }
            if(i==focus) d.fillRoundRect(20,y+30,5,41,2,TFT_BLACK);
            label(name,36,y+(detail.empty()?50:32),485,30);
            if(!detail.empty()) label(detail,36,y+73,508,22);
            label(action,647,y+50,105,24,true);
            d.drawFastHLine(36,y+rowH-1,612,TFT_LIGHTGRAY);
        }
        if(view==View::Catalog && !job && message.empty()) {
            if(!count()) center(text(Id::OpdsEmpty),342,500,610);
            if(!catalog.first.empty() || (catalog.prev.empty() && page>0)) center("<<",85,1054,80);
            if(page || !catalog.prev.empty()) center("<",198,1054,56);
            center(std::to_string(page+1)+" / "+std::to_string(pages())+(catalog.next.empty()?"":" +"),342,1054,160,22);
            if(page+1<pages() || !catalog.next.empty()) center(">",486,1054,56);
            if(!catalog.last.empty() || (catalog.next.empty() && page+1<pages())) center(">>",599,1054,80);
        } else if(summaryPage<0 || job) center(message,342,1065,630,25);
        if(httpWarning) {
            d.fillRoundRect(52,416,580,366,20,TFT_WHITE);
            d.drawRoundRect(52,416,580,366,20,TFT_BLACK);
            center(origin(server.url),342,470,520,28);
            const auto lines=wrap_text(text(Id::OpdsSecurity),518,26);
            for(int i=0;i<int(lines.size());++i) center(lines[i],342,536+i*36,522,26);
            for(int i=0;i<2;++i) {
                const auto &r=httpContinue;
                int x=i?r.x:684-r.x-r.w;
                d.drawRoundRect(x,r.y,r.w,r.h,14,TFT_BLACK);
                if(proceed==bool(i)) d.drawRoundRect(x+3,r.y+3,r.w-6,r.h-6,12,TFT_BLACK);
                center(text(i?Id::OpdsProceed:Id::Cancel),x+r.w/2,r.y+r.h/2,r.w-16,28);
            }
        }
        d.display();
        d.endWrite();
    }
    void submit(const Entry &request) {
        stop_cover();
        job=std::make_shared<Job>();
        if(!request.ext.empty()) {
            job->parentUrl="entry:"+catalog.entries[page*rows+focus].url;
            job->coverPath=imagePath;
            auto size=selected().editions[choice].bytes;
            if(size<=512*1024*1024) job->total=unsigned(size);
        } else if(move==Move::Search) {
            job->query=pending.query;
            job->search=search;
        }
        lastBytes=0;
        job->server=server;
        job->request=request;
        message=text(settings?Id::XhsTesting:Id::Loading);
        lastProgress=lgfx::millis();
        if(!start(job)) { job.reset(); message=text(Id::NetworkTaskStartFailed); }
        draw();
    }
    void browse(Position target, Move m) {
        if((m==Move::Forward || m==Move::Search) && history.size()>=32) { message=text(Id::OpdsDepth); draw(); return; }
        move=m;
        pending=std::move(target);
        Entry request;
        request.url=pending.url;
        submit(request);
    }
    void finish() {
        auto result=std::move(job);
        message.clear();
        if(result->error!=Id::Count) {
            message=text(result->error);
            if(result->status) message+=" · HTTP "+std::to_string(result->status);
        } else if(settings) {
            if(server.name.empty() && result->catalog.title.size()<=96) server.name=result->catalog.title;
            if(store(server)) {
                list=servers();
                view=View::Servers;
                focus=0;
                message=text(Id::Saved);
            } else message=text(Id::XhsSaveFailed);
        } else if(!result->path.empty()) {
            auto &entry=result->request;
            auto type=entry.ext;
            if(type=="azw" || type=="azw3") type="mobi";
            if(type=="md") type="markdown";
            if(type=="cbz") type="comic";
            bool ok=recent_book_save(result->path.c_str(),type.c_str(),entry.title.c_str(),result->coverPath.c_str());
            detail={};
            view=View::Catalog;
            message=text(ok?Id::OpdsAdded:Id::OpdsFileOnly);
        } else if(move==Move::Forward && result->catalog.next.empty() &&
                  result->catalog.entries.size()==1 && !result->catalog.entries.front().editions.empty() &&
                  pending.url!=catalog.next) {
            // A book-specific feed is a modal choice, not another list.
            // Keep the parent intact so cancelling or downloading needs no HTTP.
            detail=std::move(result->catalog.entries.front());
            select_book();
        } else {
            if(move==Move::Search) {
                pending.url=result->request.url;
                search=result->search;
            }
            if(move==Move::Root || (result->catalog.search.available() && search.pattern.empty()))
                search=result->catalog.search;
            if(move==Move::Page) {
                // Some catalogs advertise only next. Keep a bounded chain
                // of actual URLs instead of guessing a server page number.
                if(pending.url==catalog.next) {
                    if(previousPages.size()==32) previousPages.erase(previousPages.begin());
                    previousPages.push_back(current.url);
                } else if(!previousPages.empty() && pending.url==previousPages.back()) previousPages.pop_back();
                else previousPages.clear();
                if(result->catalog.prev.empty() && !previousPages.empty())
                    result->catalog.prev=previousPages.back();
            } else if(move!=Move::Retry) previousPages.clear();
            if(move==Move::Forward || move==Move::Search) remember();
            if(move==Move::Back) history.pop_back();
            show_catalog(std::move(result->catalog),pending);
        }
        draw();
    }
    void verify_server() {
        Entry request;
        request.url=server.url;
        submit(request);
    }
    void answer_http(bool accept) {
        httpWarning=false;
        if(accept) verify_server();
        else draw();
    }
    void edit(int i) {
        deleting=false;
        std::string *values[]={&server.name,&server.url,&server.user,&server.password};
        if(i<4) {
            TextInputOptions o;
            o.title=text(fields[i]);
            o.initial_text=*values[i];
            o.max_bytes=i==1?512:i==3?160:96;
            o.secret=i==3;
            o.start_in_chinese=i==0;
            o.text_refresh=o.unified_status_bar=true;
            launch_text_input(o,[dest=values[i]](const std::string &v){ *dest=v; });
            return;
        }
        if(origin(server.url).empty() || server.user.find(':')!=std::string::npos ||
           (server.user.empty() && !server.password.empty())) message=text(Id::OpdsConfigError);
        else {
            if(!server.user.empty() && server.url.find("http://")==0) {
                // A saved HTTP login already has consent for this origin and credentials.
                bool approved=false;
                for(const auto &saved:list) {
                    if(saved.slot==server.slot && origin(saved.url)==origin(server.url) &&
                       saved.user==server.user && saved.password==server.password) approved=true;
                }
                if(!approved) {
                    httpWarning=true;
                    proceed=false;
                    draw();
                    return;
                }
            }
            verify_server();
            return;
        }
        draw();
    }
    void activate(int i) {
        if(job || i<0 || i>=count()) return;
        message.clear();
        if(view==View::Confirm) {
            choice=i;
            const auto &book=selected();
            const auto &v=book.editions[i];
            auto local=local_book(v.url);
            if(!local.empty()) { stop_cover(); open_book(local,v.ext); return; }
            Entry request;
            request.title=book.title;
            request.url=v.url;
            request.ext=v.ext;
            request.book=true;
            submit(request);
            return;
        } else if(view==View::Servers) {
            existing=i<int(list.size());
            server=existing?list[i]:Server{};
            if(!existing) {
                server.slot=0;
                for(const auto &s:list) if(s.slot==server.slot) ++server.slot;
            }
            if(!settings) { browse({server.url},Move::Root); return; }
            view=View::Edit;
            deleting=false;
            focus=0;
        } else if(view==View::Edit) {
            focus=i;
            if(i!=5) { edit(i); return; }
            if(!deleting) deleting=true;
            else if(store(server,true)) {
                list=servers();
                focus=0;
                view=View::Servers;
            } else message=text(Id::XhsSaveFailed);
        } else {
            focus=i;
            const auto &entry=catalog.entries[page*rows+i];
            if(!entry.book) { browse({entry.url},Move::Forward); return; }
            if(entry.ext.empty()) message=text(Id::OpdsFormat);
            else select_book();
        }
        draw();
    }
    void turn(int dir) {
        if(job) return;
        if(view==View::Confirm) {
            if(summaryPage>=0) {
                summaryPage=std::clamp(summaryPage+dir,0,int(summaryLines.size()-1)/20);
                draw();
                return;
            }
            int first=(choice/choices+dir)*choices;
            if(first>=0 && first<count()) { choice=first; draw(); }
            return;
        }
        if(view!=View::Catalog) return;
        message.clear();
        if(dir>0 && page+1==pages() && !catalog.next.empty()) { browse({catalog.next,0,0,current.query},Move::Page); return; }
        if(dir<0 && !page && !catalog.prev.empty()) { browse({catalog.prev,10000,0,current.query},Move::Page); return; }
        page=std::clamp(page+dir,0,pages()-1);
        focus=0;
        draw();
    }
    void back() {
        if(job) { job->cancel=true; message=text(Id::Cancelling); draw(); return; }
        message.clear();
        if(summaryPage>=0) { summaryPage=-1; draw(); return; }
        if(view==View::Confirm) { stop_cover(); detail={}; summaryLines.clear(); view=View::Catalog; }
        else if(view==View::Catalog && !history.empty()) { parent(); return; }
        else if(view==View::Edit || (view==View::Catalog && list.size()>1)) {
            view=View::Servers;
            catalog={};
            focus=page=0;
        } else { ActivityManager::instance().pop(); return; }
        draw();
    }
public:
    std::function<void()> shelfMenu;
    explicit OpdsActivity(bool config):settings(config) {}
    ~OpdsActivity() override { stop_cover(); if(job) job->cancel=true; }
    bool can_standby() const override { return !job && !artwork; }
    void on_create() override {}
    void on_show() override {
        if(!submittedQuery.empty()) {
            Position target;
            target.query=std::move(submittedQuery);
            submittedQuery.clear();
            browse(target,Move::Search);
            return;
        }
        if(!settings && list.size()==1 && view==View::Servers && !job && message.empty()) activate(0);
        else draw();
    }
    void loop() override {
        if(M5.Display.displayBusy()) return;
        if(artwork && artwork->waiting && !start(artwork)) artwork.reset();
        if(job && job->waiting && !start(job)) {
            job.reset();
            message=text(Id::NetworkTaskStartFailed);
            draw();
            return;
        }
        if(artwork && artwork->done.load(std::memory_order_acquire)) {
            imagePath=artwork->coverPath;
            artwork.reset();
            if(!imagePath.empty() && view==View::Confirm && summaryPage<0) {
                auto &d=M5.Display;
                d.startWrite();
                d.setEpdMode(epd_mode_t::epd_hd);
                draw_cover();
                d.display(36,218,148,201);
                d.endWrite();
                return;
            }
        }
        if(job && job->done.load(std::memory_order_acquire)) { finish(); return; }
        if(job && !job->waiting && !job->request.ext.empty() && !job->cancel && uint32_t(lgfx::millis()-lastProgress)>1500) {
            auto now=lgfx::millis();
            unsigned got=job->received.load(), total=job->total.load();
            auto speed=(got-lastBytes)*1000ULL/(now-lastProgress)/1024;
            lastProgress=now;
            lastBytes=got;
            unsigned percent=total?std::min<uint64_t>(100,100ULL*got/total):0;
            message=size_label(got)+"   "+(total?std::to_string(percent)+"%   ":"")+std::to_string(speed)+" KB/s";
            auto &d=M5.Display;
            d.startWrite();
            d.setEpdMode(epd_mode_t::epd_text);
            d.fillRect(12,1020,660,74,TFT_WHITE);
            center(message,342,1046,630,24);
            if(total) {
                d.drawRect(42,1072,600,12,TFT_BLACK);
                if(percent) d.fillRect(42,1072,6*percent,12,TFT_BLACK);
            }
            d.display(12,1020,660,74);
            d.endWrite();
        }
        if(settings) StatusBarActivity::loop();
        else if(uint32_t(lgfx::millis()-lastStatus)>=1000) {
            lastStatus=lgfx::millis();
            auto state=shelf_status_bar::indicator_state();
            if(clock==shelf_status_bar::clock_text() && indicators==state && charging==battery_status::charging()) return;
            charging=battery_status::charging();
            indicators=state;
            auto &d=M5.Display;
            d.startWrite();
            d.setEpdMode(epd_mode_t::epd_text);
            d.fillRect(0,0,d.width(),shelf_status_bar::height,TFT_WHITE);
            clock=shelf_status_bar::draw(state);
            d.display(0,0,d.width(),shelf_status_bar::height);
            d.endWrite();
        }
    }
    bool on_key(int key) override {
        if(httpWarning) {
            if(key==APP_KEY_BACK) answer_http(false);
            else if(key==APP_KEY_OK) answer_http(proceed);
            else if(key==APP_KEY_UP || key==APP_KEY_DOWN) { proceed=!proceed; draw(); }
            return true;
        }
        if(key==APP_KEY_BACK) back();
        else if(job) return true;
        else if(summaryPage>=0) {
            if(key==APP_KEY_OK) back();
            else if(key==APP_KEY_UP || key==APP_KEY_DOWN) turn(key==APP_KEY_UP?-1:1);
        }
        else if(key==APP_KEY_OK) activate(view==View::Confirm?choice:focus);
        else if(key==APP_KEY_UP || key==APP_KEY_DOWN) {
            int step=key==APP_KEY_UP?-1:1;
            if(view==View::Confirm) {
                choice=std::clamp(choice+step,0,count()-1);
                draw();
                return true;
            }
            if(focus+step>=count() || focus+step<0) turn(step);
            else { focus+=step; deleting=false; draw(); }
        } else return false;
        return true;
    }
    bool on_navigation_key(int dir) override { if(httpWarning) return on_key(dir<0?APP_KEY_UP:APP_KEY_DOWN); turn(dir); return true; }
    bool on_touch(const TouchEvent &e) override {
        if(httpWarning) {
            if(e.type==TouchEventType::Back) answer_http(false);
            else if(e.type==TouchEventType::Tap && !M5.Display.displayBusy())
                answer_http(httpContinue.contains(e.start_x,e.start_y) && httpContinue.contains(e.x,e.y));
            return true;
        }
        if(e.type==TouchEventType::Back) { back(); return true; }
        if(job) {
            if(e.type==TouchEventType::Tap && view==View::Confirm && e.y>=945 && e.y<1025 &&
               e.x>=282 && e.x<448) back();
            return true;
        }
        if(e.type==TouchEventType::SwipeUp || e.type==TouchEventType::SwipeLeft) { turn(1); return true; }
        if(e.type==TouchEventType::SwipeDown || e.type==TouchEventType::SwipeRight) { turn(-1); return true; }
        if(e.type!=TouchEventType::Tap) return false;
        if(!settings) {
            int tab=reading_navigation_layout::tab_at(e.x,e.y);
            if(tab==0) { launch_reading_home(); return true; }
            if(tab==2) { switch_to_reading_files(); return true; }
            if(opds_switch_hit(e.x,e.y)) { ActivityManager::instance().pop(); return true; }
            if(bookshelf_layout::menu.contains(e.x,e.y)) {
                if(shelfMenu) shelfMenu();
                ActivityManager::instance().pop();
                return true;
            }
            if(can_search() && bookshelf_layout::search(true).contains(e.x,e.y)) { input_search(); return true; }
            if(e.y>=90 && e.y<190 && e.x<350) { back(); return true; }
        }
        if(view==View::Confirm) {
            if(summaryPage>=0) {
                if(e.y>=1008) turn(e.x<342?-1:1);
                else back();
            } else if(e.y>=428 && e.y<497 && !selected().summary.empty()) {
                if(summaryLines.empty()) summaryLines=wrap_text(selected().summary,600,27);
                if(!summaryLines.empty()) { summaryPage=0; draw(); }
            }
            else if(e.x>=36 && e.x<648 && e.y>=choiceTop && e.y<choiceTop+choices*choiceHeight && (e.y-choiceTop)%choiceHeight<56)
                activate(choice/choices*choices+(e.y-choiceTop)/choiceHeight);
            else if(e.y>=945 && e.y<1025) {
                if(e.x>=282 && e.x<448) back();
                else if(count()>choices) turn(e.x<282?-1:1);
            }
        } else if(e.y>=top && e.y<top+rows*rowH) {
            int row=(e.y-top)/rowH;
            if(view==View::Catalog && row<count() && e.x>=524) {
                auto path=local_book("entry:"+catalog.entries[page*rows+row].url);
                if(!path.empty()) {
                    focus=row;
                    open_book(path,path.substr(path.rfind('.')+1));
                    return true;
                }
            }
            activate(row);
        }
        else if(view==View::Catalog && e.y>=1020 && e.y<1100) {
            if(!message.empty()) { message.clear(); draw(); }
            else if(e.x<142 && (!catalog.first.empty() || catalog.prev.empty())) jump(false);
            else if(e.x>=542 && (!catalog.last.empty() || catalog.next.empty())) jump(true);
            else if(e.x>=142 && e.x<265) turn(-1);
            else if(e.x>=419 && e.x<542) turn(1);
            else if(e.x>=265 && e.x<419) browse({current.url,page,focus,current.query},Move::Retry);
        }
        return true;
    }
};
}

bool opds_configured() { return !opds::servers().empty(); }
bool opds_switch_hit(int x,int y) { return x>=354 && x<540 && y>=82 && y<165; }
void draw_opds_switch(bool online) {
    auto &d=M5.Display;
    label("OPDS",456,121,99,26,true);
    if(online) d.fillRoundRect(470,104,62,34,17,TFT_BLACK);
    else d.drawRoundRect(470,104,62,34,17,TFT_BLACK);
    d.fillCircle(online?515:487,121,12,online?TFT_WHITE:TFT_BLACK);
}
void launch_opds_settings() { ActivityManager::instance().push(new OpdsActivity(true)); }
void launch_opds_browser(std::function<void()> menu) {
    auto *browser=new OpdsActivity(false);
    browser->shelfMenu=std::move(menu);
    ActivityManager::instance().push(browser);
}
