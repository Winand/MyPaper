// Bookshelf geometry / frosted rail adapted from read-pico-reader.
// Copyright 2026 mindreset. SPDX-License-Identifier: Apache-2.0
// Local activity integration and localization: MyPaper contributors.
#include "activities/BookshelfActivity.h"
#include "activities/OpdsActivity.h"
#include "activities/TextInputActivity.h"
#include "activities/ShelfLibrary.h"
#include "storage/app_paths.h"
#include "ui/UiIconData.h"
#include <unistd.h>
#include "ui/BatteryStatus.h"
#include "ui/ShelfStatusBar.h"
#include "ui/ReadingNavigation.h"
#include "activities/FileBrowserActivity.h"
#include "activities/ReadingHomeActivity.h"
#include "activities/Activity.h"
#include "activities/ActivityManager.h"
#include "activities/HomeActivity.h"
#include "activities/recent_books.h"
#include "ui/BookshelfLayout.h"
#include "ui/ShelfSearchIcon.h"
#include "ui/BookshelfPress.h"
#include "renderer/ReaderPageBuffer.h"
#include "ui/BookshelfFontFit.h"
#include "ui/pico_shelf_icons.h"
#include "ui/SystemFont.h"
#include "ui/UiLocale.h"
#include "wifi/wifi_setting.h"
#include "time/time_basis.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <ctime>
#include <cstring>
#include <memory>
#include "ui/BookshelfPreferences.h"
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>

extern void launch_reader(const char *path);
extern void launch_epub_reader(const char *path);
extern void launch_mobi_reader(const char *path);
extern void launch_fb2_reader(const char *path);
extern void launch_markdown_reader(const char *path);
// Reuse the existing cached JPEG / software-decoder cover path.
extern bool draw_bookshelf_cover(const RecentBook &, int, int, int, int, bool *);

namespace {
namespace layout = bookshelf_layout;
using Style = layout::Style;
uint16_t gray(int v) { return ((v >> 3) << 11) | ((v >> 2) << 5) | (v >> 3); }
void text(const std::string &s, int x, int y, int px, int ink = 0, int bg = 255) {
    system_font::draw_on_background(M5.Display, s, x, y, px, gray(ink), gray(bg));
}
void centered(const std::string &s, int cx, int cy, int px, int ink = 0, int bg = 255) {
    text(s, cx - system_font::measure(s, px) / 2,
         system_font::centered_y(s,cy,px), px, ink, bg);
}
int ui_px(int base) {
    return layout::ui_font_pixels(base,system_font::pixel_size());
}
int fit_px(const std::string &s, int px, int width) {
    static bookshelf_font_fit::Cache cache;
    return cache.fit(s,px,width,system_font::generation(),
        [](const std::string &value,int size) { return system_font::measure(value,size); });
}
void ui_centered(const std::string &s, int cx, int cy, int base,
                 int width, int ink = 0, int bg = 255) {
    centered(s,cx,cy,fit_px(s,ui_px(base),width),ink,bg);
}
// UTF-8 safe wrapping with the selected system face, not byte truncation.
std::vector<std::string> wrap(const std::string &s, int px, int width, int lines) {
    std::vector<std::string> out;
    std::string line;
    for (size_t at = 0; at < s.size();) {
        size_t end = at + 1;
        while (end < s.size() && (static_cast<unsigned char>(s[end]) & 0xc0) == 0x80) ++end;
        std::string cp = s.substr(at, end - at);
        if (!line.empty() && system_font::measure(line + cp, px) > width) {
            if ((int)out.size() + 1 == lines) {
                while (!line.empty() && system_font::measure(line + "...", px) > width) {
                    size_t last = line.size() - 1;
                    while (last && (static_cast<unsigned char>(line[last]) & 0xc0) == 0x80) --last;
                    line.resize(last);
                }
                out.push_back(line + "...");
                return out;
            }
            out.push_back(line); line.clear();
        }
        line += cp; at = end;
    }
    if (!line.empty()) out.push_back(line);
    return out;
}
void icon(const uint8_t *mask, int cx, int cy, int size, int ink = 0, int bg = 255) {
    // Original 72px 4bpp coverage masks, sampled at pixel centers.
    const int step=(72<<16)/size, half=step/2-(1<<15);
    for (int y = 0; y < size; ++y) {
        lgfx::rgb565_t row[72];
        for (int x = 0; x < size; ++x) {
            int sx=x*step+half, sy=y*step+half;
            int ix=sx>>16, iy=sy>>16;
            auto alpha = [&](int px, int py) {
                px = std::max(0, std::min(71, px)); py = std::max(0, std::min(71, py));
                int pos = py * 72 + px;
                return (pos & 1) ? mask[pos / 2] & 15 : mask[pos / 2] >> 4;
            };
            int fx=sx&65535, fy=sy&65535;
            int upper=(alpha(ix,iy)*(65536-fx)+alpha(ix+1,iy)*fx)>>16;
            int lower=(alpha(ix,iy+1)*(65536-fx)+alpha(ix+1,iy+1)*fx)>>16;
            int a=(upper*(65536-fy)+lower*fy)>>16;
            int blended=(((bg>>4)<<4)*(15-a)+ink*a+7)/15;
            row[x]=gray((blended>>4)*17);
        }
        M5.Display.pushImage(cx-size/2, cy-size/2+y, size, 1, row);
    }
}
void glass(lgfx::LGFXBase& gfx, layout::Rect r) {
    // Snapshot first: in-place blur would make results scan-order dependent.
    auto *source = static_cast<lgfx::rgb565_t *>(heap_caps_malloc(r.w * r.h * sizeof(lgfx::rgb565_t), MALLOC_CAP_SPIRAM));
    if (!source) { gfx.drawRoundRect(r.x,r.y,r.w,r.h,9,gray(112)); return; }
    gfx.readRect(r.x,r.y,r.w,r.h,source);
    auto sample = [&](int x, int y) {
        x=std::max(0,std::min(r.w-1,x)); y=std::max(0,std::min(r.h-1,y));
        return (int(source[y*r.w+x].r5) * 15 + 15) / 31;
    };
    lgfx::rgb565_t row[644];
    for (int y=0;y<r.h;++y) {
        int inset = std::max(0,y<9 ? 9-y : y>=r.h-9 ? y-(r.h-9+1) : 0);
        for (int x=inset;x<r.w-inset;++x) {
            int sum = sample(x,y)*4;
            for(int dy=-6;dy<=6;dy+=6) for(int dx=-6;dx<=6;dx+=6) sum+=sample(x+dx,y+dy);
            row[x-inset]=gray(((sum/13*62+10*38+50)/100)*17);
        }
        gfx.pushImage(r.x+inset,r.y+y,r.w-2*inset,1,row);
    }
    heap_caps_free(source);
    gfx.drawFastHLine(r.x+8,r.y+1,r.w-16,gray(224));
    gfx.drawFastHLine(r.x+8,r.y+r.h-2,r.w-16,gray(96));
    gfx.drawFastVLine(r.x,r.y+6,r.h-12,gray(160));
    gfx.drawFastVLine(r.x+r.w-1,r.y+6,r.h-12,gray(160));
    for (int cx : {r.x+16,r.x+r.w-17}) {
        gfx.drawCircle(cx,r.y+r.h-18,5,gray(112));
        gfx.drawFastHLine(cx-2,r.y+r.h-18,5,gray(96));
    }
}

class BookshelfActivity final : public Activity {
    // Accumulate during drawing; emit only after submitting the refresh.
    struct DrawTiming {
        int64_t cover_us = 0, fallback_us = 0, progress_us = 0;
        std::array<int64_t, 9> slot_us{};
        unsigned cover_ok = 0, cover_missing = 0, bin_hits = 0;
    } draw_timing;
    std::vector<RecentBook> books;
    std::vector<RecentBookProgress> progress;
    std::vector<bool> progress_loaded;
    Style style = Style::Acrylic;
    int focus = 0;
    using Id = ui_locale::TextId;
    enum class Panel { None, Menu, Manage, Create, Rename, Move, CreateMove, Delete, Skin, Sort, Notice };
    enum class Action { Cancel, Import, New, Batch, Skins, Rename, Move, Delete, Edit,
                        Save, Check, Remove, Destination, NewMove, Prev, Next, Skin, Sort, SetSort };
    struct Button { layout::Rect area; Action action; int index; };
    std::vector<Button> buttons;
    Panel panel=Panel::None;
    int highlight=-1, destination_page=0;
    static constexpr int destinations=layout::move_page_size;
    shelf::Library library;
    shelf::Paths selected;
    std::string group, draft, notice, single_title;
    bool by_name=false;
    std::vector<shelf::Folder> folders;
    const std::string &folder_name(int i) const { return library.groups[folders[i].index]; }
    int total=0, root_focus=0;
    bool managing_group=false;
    bool batch=false, erase_source=false, keyboard=false, metadata_ok=true;
    static constexpr layout::Rect back_area{20,80,74,88};
    static constexpr layout::Rect exit_area{440,80,212,88};
    static constexpr layout::Rect batch_button(int i) { return {36+209*i,1115,194,80}; }
    static std::string count_text(Id id,int n) {
        char buf[96];
        std::snprintf(buf,sizeof(buf),ui_locale::text(id),n);
        return buf;
    }
    std::string query;
    int before_search=0;
    bool root_view() const { return query.empty() && group.empty(); }
    void input_search() {
        TextInputOptions options;
        options.title=ui_locale::text(Id::ShelfSearch);
        options.initial_text=query;
        options.max_bytes=180;
        options.text_refresh=options.unified_status_bar=true;
        launch_text_input(options,[this](const std::string &s) {
            if(query.empty()) before_search=focus;
            const auto first=s.find_first_not_of(" \t\r\n");
            query=first==s.npos?"":s.substr(first,s.find_last_not_of(" \t\r\n")-first+1);
            focus=query.empty()?before_search:0;
            apply_search=true;
        });
    }
    bool apply_search=false;
    bool folder(int i) const { return root_view() && i>=0 && i<int(library.groups.size()); }
    bool animate() const { return opening_animation && !batch && panel==Panel::None; }
    bool shown = false;
    bool has_opds = false;
    bool opening_animation = true;
    bool keyboard_focus = false;
    std::string last_clock;
    uint32_t last_status_ms = 0;
    uint32_t last_network = 0;
    bool last_charging = false;
    using Pixels = std::unique_ptr<uint8_t,decltype(&heap_caps_free)>;
    std::array<Pixels,9> cover_pixels{{
        {nullptr,heap_caps_free},{nullptr,heap_caps_free},{nullptr,heap_caps_free},
        {nullptr,heap_caps_free},{nullptr,heap_caps_free},{nullptr,heap_caps_free},
        {nullptr,heap_caps_free},{nullptr,heap_caps_free},{nullptr,heap_caps_free}}};
    std::unique_ptr<ReaderPageBuffer> feedback_canvas;
    Pixels feedback_crop{nullptr,heap_caps_free};
    bookshelf_press::Tracker press_tracker;
    int feedback_slot = -1;
    bool deferred_touch = false;
    TouchEvent deferred_event;

    void release_feedback() {
        press_tracker.cancel(); feedback_slot=-1; deferred_touch=false;
        for(auto& pixels:cover_pixels) pixels.reset();
        feedback_canvas.reset(); feedback_crop.reset();
    }
    void capture_cover(int slot, layout::Rect r) {
        if(!animate() || style==Style::List) return;
        auto& pixels=cover_pixels[slot];
        if(!pixels) pixels.reset(static_cast<uint8_t*>(heap_caps_malloc(
            bookshelf_press::cover_bytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)));
        if(!pixels) return; // Normal taps continue without visual feedback.
        std::array<lgfx::rgb565_t,164> row;
        for(int y=0;y<r.h;++y) {
            M5.Display.readRect(r.x,r.y+y,r.w,1,row.data());
            for(int x=0;x<r.w;x+=2) {
                const auto a=(unsigned(row[x].r5)*15+15)/31;
                const auto b=(unsigned(row[x+1].r5)*15+15)/31;
                pixels.get()[size_t(y)*(r.w/2)+x/2]=uint8_t(a<<4|b);
            }
        }
    }
    bool paint_press(int slot, bool raised) {
        if(!opening_animation || style==Style::List || M5.Display.displayBusy()) return false;
        const int row=slot/3,first=page()*capacity();
        for(int other=row*3;other<row*3+3 && first+other<int(books.size());++other)
            if(!cover_pixels[other]) return false;
        const auto area=bookshelf_press::row_area(slot);
        const auto dirty=bookshelf_press::dirty_area(slot);
        if(!feedback_canvas) {
            feedback_canvas.reset(new ReaderPageBuffer());
            if(!feedback_canvas->createSprite(area.w,area.h)) { feedback_canvas.reset(); return false; }
        }
        if(!feedback_crop) feedback_crop.reset(static_cast<uint8_t*>(heap_caps_malloc(
            size_t(bookshelf_press::max_dirty_width/2)*area.h,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)));
        if(!feedback_crop) return false;
        auto& gfx=*feedback_canvas;
        gfx.setDither(false); gfx.fillScreen(TFT_WHITE);
        for(int other=row*3;other<row*3+3 && first+other<int(books.size());++other) {
            auto r=layout::cover(style,other);r.y-=area.y;
            if(raised && other==slot) r.y-=bookshelf_press::lift;
            if(!gfx.getPanel()->writeNativeGrayscale4Rect(cover_pixels[other].get(),r.w,r.h,r.x,r.y)) return false;
        }
        // Compose from clean, unblurred covers each time. Never blur a previously
        // frosted rail again, and never modify neighbouring display regions.
        if(style==Style::Acrylic) {
            auto rail=layout::rail(row);rail.y-=area.y;glass(gfx,rail);
        } else {
            const int y=438+282*row-area.y;
            gfx.fillRect(36,y,612,12,gray(48));
            gfx.drawFastHLine(36,y,612,gray(88));
            gfx.drawFastHLine(36,y+11,612,gray(16));
        }
        const auto* source=static_cast<const uint8_t*>(gfx.getBuffer());
        for(int y=0;y<dirty.h;++y)
            std::memcpy(feedback_crop.get()+size_t(y)*(dirty.w/2),
                source+size_t(y)*(area.w/2)+dirty.x/2,dirty.w/2);
        const auto previous_mode=M5.Display.getEpdMode();
        M5.Display.startWrite(); M5.Display.setEpdMode(epd_mode_t::epd_hd);
        const bool ok=M5.Display.getPanel()->writeNativeGrayscale4Rect(
            feedback_crop.get(),dirty.w,dirty.h,dirty.x,dirty.y);
        if(ok) {
            M5.Display.getPanel()->setNextRefreshChangedPixelsOnly(true);
            M5.Display.display(dirty.x,dirty.y,dirty.w,dirty.h);
        }
        M5.Display.endWrite(); M5.Display.setEpdMode(previous_mode);
        if(ok) feedback_slot=raised?slot:-1;
        return ok;
    }
    int capacity() const { return layout::capacity(style); }
    int page() const { return focus / capacity(); }
    int pages() const { return std::max(1,(int(books.size())+capacity()-1)/capacity()); }
    void reload(bool keep=true) {
        has_opds=opds_configured();
        const std::string prior=keep && focus<int(books.size()) ? books[focus].path : "";
        library={};
        metadata_ok=library.load(app_paths::shelf_library_file());
        if(!library.has(group)) group.clear();
        recent_books_load(&books);
        total=int(books.size());
        folders.clear();
        if(root_view()) for(size_t i=0;i<library.groups.size();++i) folders.push_back({i});
        const auto key=shelf::search_key(query);
        const shelf::Entry empty;
        size_t visible=0;
        for(size_t rank=0;rank<books.size();++rank) {
            auto &b=books[rank];
            const auto found=library.entries.find(b.path);
            const auto &entry=found==library.entries.end()?empty:found->second;
            if(!key.empty()) {
                if(!shelf::matches(key,b.title,entry.alias,b.path)) continue;
            } else if(entry.group!=group) {
                if(group.empty()) {
                    auto pos=std::find(library.groups.begin(),library.groups.end(),entry.group);
                    if(pos!=library.groups.end()) {
                        auto &folder=folders[pos-library.groups.begin()];
                        if(folder.count++==0) folder.first=rank;
                    }
                }
                continue;
            }
            if(!entry.alias.empty()) b.title=entry.alias;
            if(&books[visible]!=&b) books[visible]=std::move(b);
            ++visible;
        }
        books.resize(visible);
        shelf::order_books(books,by_name);
        shelf::order_folders(folders,library.groups,by_name);
        // Folder placeholders exist only in the UI, never in the recently read index.
        if(root_view()) books.insert(books.begin(),library.groups.size(),RecentBook{});
        progress.assign(books.size(), RecentBookProgress{});
        progress_loaded.assign(books.size(), false);
        focus=std::clamp(focus,0,std::max(0,int(books.size())-1));
        if(!prior.empty()) for(size_t i=0;i<books.size();++i)
            if(books[i].path==prior) { focus=int(i); break; }
    }
    void up() {
        if(!query.empty()) { query.clear(); focus=before_search; }
        else { group.clear(); focus=root_focus; }
        reload(false); draw();
    }
    void turn(int delta) {
        int p=std::max(0,std::min(pages()-1,page()+delta));
        if(p!=page()) { focus=p*capacity(); draw(false); }
    }
    void open(int i) {
        if(i<0 || i>=int(books.size())) return;
        if(folder(i)) {
            root_focus=i; group=folder_name(i); focus=0;
            reload(false); draw(); return;
        }
        focus=i; const auto &b=books[i];
        if(batch) {
            if(!selected.erase(b.path)) selected.insert(b.path);
            refresh_selection(i);
            return;
        }
        if(b.type=="epub" || b.type=="docx" || b.type=="comic") launch_epub_reader(b.path.c_str());
        else if(b.type=="mobi") launch_mobi_reader(b.path.c_str());
        else if(b.type=="fb2") launch_fb2_reader(b.path.c_str());
        else if(b.type=="markdown") launch_markdown_reader(b.path.c_str());
        else launch_reader(b.path.c_str());
    }
    void draw_group(int slot,int i) {
        auto &d=M5.Display;
        const auto r=layout::cover(style,slot);
        const bool list=style==Style::List;
        const int x=r.x,y=r.y+8,w=r.w,h=r.h-8;
        d.fillRoundRect(x,y,w/2,55,10,gray(192));
        d.drawRoundRect(x,y,w/2,55,10,TFT_BLACK);
        d.fillRoundRect(x,y+18,w,h-18,10,gray(192));
        d.drawRoundRect(x,y+18,w,h-18,10,TFT_BLACK);
        d.fillRect(x+2,y+15,w/2-4,9,gray(192));
        d.fillRect(x+10,y+26,w-20,30,TFT_WHITE);
        d.drawRect(x+10,y+26,w-20,30,TFT_BLACK);
        d.fillRoundRect(x,y+38,w,h-38,10,TFT_WHITE);
        d.drawRoundRect(x,y+38,w,h-38,10,TFT_BLACK);
        d.drawRoundRect(x+1,y+39,w-2,h-40,9,TFT_BLACK);
        const auto count=count_text(Id::ShelfGroupCount,folders[i].count);
        if(list) {
            const auto card=layout::card(style,slot);
            const auto name=system_font::ellipsize(folder_name(i),325,30);
            text(name,232,card.y+52,30);
            text(count,232,card.y+111,24,72);
            draw_icon_1bpp(d,ui_icons::chevron_right,598,card.y+98);
            if(slot<3) d.drawFastHLine(50,card.y+196,584,gray(96));
        } else {
            const int px=std::clamp(system_font::pixel_size(),24,26);
            const auto lines=wrap(folder_name(i),px,w-16,2);
            for(int j=0;j<int(lines.size());++j)
                centered(lines[j],x+w/2,y+70+28*j-(lines.size()==2?14:0),px);
            centered(count,x+w/2,y+112,fit_px(count,20,w-18));
            capture_cover(slot,r);
        }
    }
    void checkbox(int cx,int cy,bool checked) {
        auto &d=M5.Display;
        d.fillCircle(cx,cy,24,TFT_WHITE);
        d.fillCircle(cx,cy,21,TFT_BLACK);
        if(checked) draw_icon_1bpp(d,ui_icons::shelf_check,cx,cy,TFT_WHITE,TFT_BLACK);
        else d.fillCircle(cx,cy,18,TFT_WHITE);
    }
    void draw_selection(int index) {
        const auto r=layout::cover(style,index%capacity());
        const bool list=style==Style::List;
        checkbox(list?600:r.x+r.w-5,list?r.y+64:r.y+12,selected.count(books[index].path));
    }
    void refresh_selection(int index) {
        // The opaque badge has the same footprint in either state. No cover decode needed.
        auto &d=M5.Display;
        const auto mode=d.getEpdMode();
        d.startWrite();
        d.setEpdMode(epd_mode_t::epd_text);
        draw_selection(index);
        d.fillRect(0,1030,684,186,TFT_WHITE);
        footer();
        d.getPanel()->setNextRefreshChangedPixelsOnly(true);
        const int y=layout::cover(style,index%capacity()).y-12;
        d.display(0,y,684,1216-y);
        d.endWrite();
        d.setEpdMode(mode);
    }
    void cover(int slot,int i) {
        auto r=layout::cover(style,slot);
        M5.Display.fillRect(r.x,r.y,r.w,r.h,TFT_WHITE);
        const int64_t cover_begin = esp_timer_get_time();
        bool bin_hit = false;
        const bool cover_ok = draw_bookshelf_cover(books[i],r.x,r.y,r.w,r.h,&bin_hit);
        if(bin_hit) ++draw_timing.bin_hits;
        const int64_t cover_end = esp_timer_get_time();
        draw_timing.cover_us += cover_end - cover_begin;
        if (cover_ok) ++draw_timing.cover_ok; else ++draw_timing.cover_missing;
        if(!cover_ok) {
            const int px=ui_px(26), step=std::max(px+5,system_font::line_height(px));
            auto lines=wrap(books[i].title,px,r.w-22,std::max(1,std::min(5,(r.h-20)/step)));
            int cy=r.y+r.h/2-int(lines.size())*step/2;
            for(auto &s:lines) { centered(s,r.x+r.w/2,cy+step/2,px,0,255); cy+=step; }
        }
        draw_timing.fallback_us += esp_timer_get_time() - cover_end;
        M5.Display.drawRect(r.x,r.y,r.w,r.h,TFT_BLACK);
        capture_cover(slot,r); // Before any acrylic rail is composited.
    }
    void list_row(int slot,int i) {
        if (!progress_loaded[i]) {
            const int64_t begin = esp_timer_get_time();
            progress[i]=recent_book_progress(books[i]);
            progress_loaded[i]=true;
            draw_timing.progress_us += esp_timer_get_time() - begin;
        }
        auto r=layout::card(style,slot); cover(slot,i);
        auto lines=wrap(books[i].title,27,batch?322:378,2);
        for(size_t j=0;j<lines.size();++j)
            text(lines[j],244,system_font::centered_y(lines[j],r.y+42+int(j)*35,27),27,0,255);
        char duration[128];
        std::snprintf(duration,sizeof(duration),ui_locale::text(ui_locale::TextId::ReadingTimeFormat),
            (unsigned long long)(progress[i].reading_seconds/3600),
            (unsigned long long)(progress[i].reading_seconds/60%60));
        // Existing metadata has no author field; retain useful reading time.
        auto small=wrap(duration,21,378,1);
        if(!small.empty()) text(small[0],244,system_font::centered_y(small[0],r.y+(lines.size()>1?106:83),21),21,96,255);
        int pct=std::max(0,std::min(100,progress[i].percent));
        char label[96];
        std::snprintf(label,sizeof(label),ui_locale::text(ui_locale::TextId::ShelfProgress),pct);
        if(pct==0) std::snprintf(label,sizeof(label),"%s",ui_locale::text(ui_locale::TextId::ShelfUnread));
        if(pct==100) std::snprintf(label,sizeof(label),"%s",ui_locale::text(ui_locale::TextId::ShelfFinished));
        text(label,244,system_font::centered_y(label,r.y+143,19),19,0,255);
        M5.Display.fillRoundRect(244,r.y+163,378,11,5,TFT_WHITE);
        int filled=378*pct/100;
        if(filled) M5.Display.fillRoundRect(244,r.y+163,filled,11,std::min(5,filled/2),gray(64));
        M5.Display.drawRoundRect(244,r.y+163,378,11,5,gray(80));
        if(slot<3) M5.Display.drawFastHLine(50,r.y+196,584,gray(96));
    }
    void status() {
        last_network=shelf_status_bar::indicator_state();
        last_clock=shelf_status_bar::draw(last_network);
        last_charging=battery_status::charging();
        last_status_ms=lgfx::millis();
    }
    void header() {
        status();
        const bool root=root_view();
        const int x=root?36:102;
        if(!root) draw_icon_1bpp(M5.Display,ui_icons::chevron_left,57,121);
        const int limit=(batch?430:layout::search(root && has_opds).x-6)-x;
        const int px=root ? fit_px(ui_locale::text(Id::Bookshelf),54,limit) : 40;
        const auto title=root?std::string(ui_locale::text(Id::Bookshelf)):system_font::ellipsize(query.empty()?group:query,limit,px);
        text(title,x,system_font::centered_y(title,121,px),px);
        if(batch) ui_centered(ui_locale::text(Id::ShelfExit),546,121,24,196);
        else {
            layout::draw_search(root && has_opds);
            if(root && has_opds) draw_opds_switch(false);
            draw_icon_1bpp(M5.Display,ui_icons::shelf_menu,600,121);
        }
        M5.Display.drawFastHLine(36,195,612,gray(104));
        M5.Display.drawFastHLine(36,196,612,gray(104));
    }
    void footer() {
        char s[96]; std::snprintf(s,sizeof(s),ui_locale::text(ui_locale::TextId::ShelfCount),
            root_view()?total:int(books.size()),page()+1,pages());
        const int pager_px=fit_px(s,ui_px(17),180);
        if(batch) {
            const auto label=count_text(Id::ShelfChosen,int(selected.size()))+"   "+
                std::to_string(page()+1)+"/"+std::to_string(pages());
            centered(label,342,1065,fit_px(label,23,182));
        } else centered(s,342,1065,pager_px);
        icon(pico_shelf_icons::chevron_left,226,1065,22,page()?0:144);
        icon(pico_shelf_icons::chevron_right,458,1065,22,page()+1<pages()?0:144);
        if(!batch) reading_navigation::draw(reading_navigation::Tab::Bookshelf);
        else {
            M5.Display.drawFastHLine(0,1097,684,gray(144));
            for(int i=0;i<3;++i) {
                auto r=batch_button(i);
                const bool disabled=i && selected.empty(), active=i==1 && !disabled;
                const int ink=disabled?144:active?255:0;
                if(active) M5.Display.fillRoundRect(r.x,r.y,r.w,r.h,14,TFT_BLACK);
                else M5.Display.drawRoundRect(r.x,r.y,r.w,r.h,14,gray(ink));
                if(i) draw_icon_1bpp(M5.Display,i==1?ui_icons::shelf_corner_up_right:ui_icons::shelf_trash_2,
                                    r.x+30,r.y+40,gray(ink),active?TFT_BLACK:TFT_WHITE);
                ui_centered(ui_locale::text(i==0?Id::ShelfExit:i==1?Id::ShelfMove:Id::Delete),
                            r.x+(i?117:97),r.y+40,23,i?138:172,ink,active?0:255);
            }
        }
    }
    void show(Panel next) {
        panel=next; highlight=-1; erase_source=false; keyboard_focus=false;
        draw();
    }
    void fail(const std::string &reason) {
        notice=reason; show(Panel::Notice);
    }
    void manage(int index) {
        selected.clear();
        managing_group=folder(index);
        if(managing_group) {
            single_title=folder_name(index);
            // The visible shelf contains only ungrouped books. Use the complete live
            // index so that stale metadata can never authorize deleting a file.
            std::vector<RecentBook> live;
            recent_books_load(&live);
            for(const auto &b:live) {
                auto it=library.entries.find(b.path);
                if(it!=library.entries.end() && it->second.group==single_title)
                    selected.insert(b.path);
            }
            if(int(selected.size())!=folders[index].count) {
                finish(ui_locale::text(Id::ShelfRemoveFailed)); return;
            }
        } else {
            selected.insert(books[index].path);
            single_title=books[index].title;
        }
        show(Panel::Manage);
    }
    void cancel() {
        if(panel==Panel::CreateMove) { show(Panel::Move); return; }
        if(!batch && (panel==Panel::Rename || panel==Panel::Move || panel==Panel::Delete)) {
            show(Panel::Manage); return;
        }
        if(!batch) selected.clear();
        managing_group=false;
        show(Panel::None);
    }
    void finish(const std::string &error={}) {
        selected.clear(); batch=false; managing_group=false; panel=Panel::None; keyboard_focus=false;
        reload(false);
        if(!error.empty()) { fail(error); return; }
        draw();
    }
    void name_input() {
        TextInputOptions options;
        options.title=ui_locale::text(panel==Panel::Rename?(managing_group?Id::ShelfRenameGroup:Id::ShelfRename):Id::ShelfGroupName);
        options.initial_text=draft;
        options.max_bytes=panel==Panel::Rename && !managing_group?192:72;
        options.text_refresh=options.unified_status_bar=true;
        options.validate=[this](const std::string &v)->std::string {
            const auto start=v.find_first_not_of(" \t");
            if(start!=v.npos && v.find_first_of("\r\n")==v.npos) {
                auto name=v.substr(start,v.find_last_not_of(" \t")-start+1);
                if((panel==Panel::Rename && (!managing_group || name==single_title)) || (!library.has(name) && name!=ui_locale::text(Id::Bookshelf))) return {};
            }
            return ui_locale::text(Id::ShelfNameError);
        };
        keyboard=true;
        launch_text_input(options,[this](const std::string &v){
            const auto start=v.find_first_not_of(" \t");
            if(start!=v.npos) draft=v.substr(start,v.find_last_not_of(" \t")-start+1);
        });
    }
    void update_library(int destination=-1) {
        if(!metadata_ok || (panel!=Panel::Create && selected.empty() && !(panel==Panel::Rename && managing_group))) {
            fail(ui_locale::text(Id::ShelfRemoveFailed)); return;
        }
        app_paths::ensure_data_dir();
        bool ok=true;
        if(panel==Panel::Rename && managing_group) ok=library.rename_group(single_title,draft);
        else if(panel==Panel::Rename) library.entries[*selected.begin()].alias=draft;
        else if(panel==Panel::Move) {
            const std::string to=destination?library.groups[destination-1]:"";
            ok=library.move(selected,to);
        } else {
            ok=library.create(draft);
            if(ok && panel==Panel::CreateMove) ok=library.move(selected,draft);
        }
        if(!ok || !library.save(app_paths::shelf_library_file())) {
            reload(); fail(ui_locale::text(Id::ShelfRemoveFailed)); return;
        }
        if(panel==Panel::Create) {
            query.clear(); group.clear(); focus=0;
            reload(false);
            // A new empty folder may be on a later page in either sort mode.
            for(int i=0;i<int(folders.size());++i)
                if(folder_name(i)==draft) { focus=i; break; }
            show(Panel::None);
            return;
        }
        finish();
    }
    void remove_selected() {
        if(selected.empty() && !managing_group) { cancel(); return; }
        if(managing_group && (!metadata_ok || single_title.empty() || !library.has(single_title))) {
            finish(ui_locale::text(Id::ShelfRemoveFailed)); return;
        }
        if(erase_source) for(const auto &path:selected) {
            if(!can_delete_book_file(path)) { fail(ui_locale::text(Id::ShelfProtected)); return; }
        }
        if(!selected.empty() && !recent_books_remove(selected)) { fail(ui_locale::text(Id::ShelfRemoveFailed)); return; }
        int failed=0;
        bool changed=managing_group && library.remove_group(single_title);
        for(const auto &path:selected) {
            if(library.entries.erase(path)) changed=true;
            if(erase_source && (!can_delete_book_file(path) || unlink(path.c_str())!=0)) ++failed;
        }
        const bool saved=!changed || library.save(app_paths::shelf_library_file());
        if(failed) finish(count_text(Id::ShelfPartial,failed));
        else if(!saved) finish(ui_locale::text(Id::ShelfRemoveFailed));
        else finish();
    }
    void exit_batch() {
        selected.clear(); batch=false; show(Panel::None);
    }
    static constexpr Style skins[]={Style::Acrylic,Style::DarkRail,Style::List};
    void execute(Button b) {
        switch(b.action) {
        case Action::Cancel: cancel(); break;
        case Action::Import:
            panel=Panel::None; query.clear(); group.clear(); focus=0;
            launch_file_browser("/sdcard/books",true); break;
        case Action::Batch: batch=true; selected.clear(); show(Panel::None); break;
        case Action::Skins: show(Panel::Skin); break;
        case Action::Sort: show(Panel::Sort); break;
        case Action::SetSort:
            if(bookshelf_preferences::save("by_name",uint8_t(b.index))!=ESP_OK) {
                fail(ui_locale::text(Id::ShelfRemoveFailed)); return;
            }
            by_name=b.index!=0;
            focus=0;
            reload(false);
            show(Panel::None); break;
        case Action::New: draft.clear(); show(Panel::Create); break;
        case Action::NewMove: draft.clear(); show(Panel::CreateMove); break;
        case Action::Rename: draft=single_title; show(Panel::Rename); break;
        case Action::Edit: name_input(); break;
        case Action::Save: if(draft.empty()) name_input(); else update_library(); break;
        case Action::Move: destination_page=0; show(Panel::Move); break;
        case Action::Destination: update_library(b.index); break;
        case Action::Prev: --destination_page; show(Panel::Move); break;
        case Action::Next: ++destination_page; show(Panel::Move); break;
        case Action::Delete: show(Panel::Delete); break;
        case Action::Check: erase_source=!erase_source; refresh_delete_options(); break;
        case Action::Remove: remove_selected(); break;
        case Action::Skin:
            if(bookshelf_preferences::save("style",uint8_t(skins[b.index]))!=ESP_OK) {
                fail(ui_locale::text(Id::ShelfRemoveFailed)); break;
            }
            style=skins[b.index]; show(Panel::None); break;
        }
    }
    // Checkbox row, explanation and both buttons (their shared font size can change).
    static constexpr layout::Rect delete_options{80,526,524,276+80};
    void refresh_delete_options() {
        auto &d=M5.Display;
        const auto mode=d.getEpdMode();
        const auto &r=delete_options;
        int32_t x,y,w,h;
        d.startWrite();
        d.getClipRect(&x,&y,&w,&h);
        d.setEpdMode(epd_mode_t::epd_text);
        d.setClipRect(r.x,r.y,r.w,r.h);
        d.fillRect(r.x,r.y,r.w,r.h,TFT_WHITE);
        panel_draw(true);
        d.setClipRect(x,y,w,h);
        d.getPanel()->setNextRefreshChangedPixelsOnly(true);
        d.display(r.x,r.y,r.w,r.h);
        d.endWrite();
        d.setEpdMode(mode);
    }
    void panel_draw(bool options_only=false) {
        using namespace ui_icons;
        using ui_locale::text;
        auto &d=M5.Display;
        buttons.clear();
        const int px=system_font::pixel_size();
        auto box=[&](int y,int h,int x=54,int w=576) {
            d.fillRoundRect(x,y,w,h,20,TFT_WHITE);
            d.drawRoundRect(x,y,w,h,20,TFT_BLACK);
            d.drawRoundRect(x+1,y+1,w-2,h-2,19,TFT_BLACK);
        };
        auto hit=[&](layout::Rect r,Action action,int i=0) {
            if(highlight==int(buttons.size())) d.drawRoundRect(r.x+4,r.y+4,r.w-8,r.h-8,10,TFT_BLACK);
            buttons.push_back({r,action,i});
        };
        auto title=[&](Id id,int y) {
            const std::string s=text(id);
            centered(s,342,y,fit_px(s,px,514));
        };
        int rowX=delete_options.x, rowWidth=delete_options.w, menuPx=std::min(px,36);
        auto line=[&](int y,Action action,const IconBitmap1bpp &art,const std::string &s,int i=0,bool mark=false) {
            const int x=rowX, w=rowWidth;
            draw_icon_1bpp(d,art,x+layout::menu_icon_center,y+42);
            const bool menu=panel==Panel::Menu;
            const int available=w-(menu?layout::menu_row_padding:119);
            const int size=menu?menuPx:std::max(21,fit_px(s,std::min(px,34),available));
            const auto value=system_font::ellipsize(s,available,size);
            ::text(value,x+layout::menu_text_start,system_font::centered_y(value,y+42,size),size);
            if(mark) draw_icon_1bpp(d,shelf_check,x+w-28,y+42);
            d.drawFastHLine(x+5,y+83,w-10,gray(165));
            hit({x,y,w,84},action,i);
        };
        auto button=[&](int x,int y,int w,Id id,Action action,bool dark=false,int size=0) {
            if(dark) d.fillRoundRect(x,y,w,80,12,TFT_BLACK);
            else d.drawRoundRect(x,y,w,80,12,TFT_BLACK);
            centered(text(id),x+w/2,y+40,size?size:fit_px(text(id),px,w-20),dark?255:0,dark?0:255);
            hit({x,y,w,80},action);
            if(dark && highlight==int(buttons.size())-1) d.drawRoundRect(x+4,y+4,w-8,72,10,TFT_WHITE);
        };
        auto actions=[&](int y,Id id,Action a) {
            const int size=std::min(fit_px(text(Id::Cancel),px,224),fit_px(text(id),px,224));
            button(84,y,244,Id::Cancel,Action::Cancel,false,size);
            button(356,y,244,id,a,true,size);
        };
        auto paragraph=[&](const std::string &s,int cy,int n=2,int size=0) {
            if(!size) size=px;
            const int step=size+8;
            const auto lines=wrap(s,size,510,n);
            for(int i=0;i<int(lines.size());++i)
                centered(lines[i],342,cy+step*i-(int(lines.size())-1)*step/2,size);
        };
        auto group_summary=[&](int cy) {
            const auto count=count_text(Id::ShelfGroupCount,int(selected.size()));
            const int size=std::min(px,28);
            const auto name=system_font::ellipsize(single_title,474-system_font::measure(count,size),size);
            centered(name+"  /  "+count,342,cy,size);
        };
        if(panel==Panel::Menu) {
            struct Item { Action action; const IconBitmap1bpp &art; Id label; };
            const Item items[]={
                {Action::Import,shelf_download,Id::ShelfImport},
                {Action::New,shelf_folder_plus,Id::ShelfCreate},
                {Action::Batch,shelf_check_square,Id::ShelfBatch},
                {Action::Skins,shelf_layers,Id::ShelfSkin},
                {Action::Sort,reader_lines,Id::ShelfSort}
            };
            // Use the same face and size for measurement, drawing and all rows.
            const auto bounds=layout::dropdown(menuPx,[&](int size) {
                int widest=0;
                for(const auto &item:items)
                    widest=std::max(widest,system_font::measure(text(item.label),size));
                return widest;
            },int(std::size(items)));
            box(bounds.y,bounds.h,bounds.x,bounds.w);
            rowX=bounds.x+layout::menu_inset;
            rowWidth=bounds.w-2*layout::menu_inset;
            int y=bounds.y+13;
            for(const auto &item:items) {
                line(y,item.action,item.art,text(item.label));
                y+=84;
            }
        } else if(panel==Panel::Sort) {
            box(406,404);
            title(Id::ShelfSort,458);
            line(504,Action::SetSort,reader_clock,text(Id::ShelfRecentFirst),0,!by_name);
            line(588,Action::SetSort,reader_letters,text(Id::ShelfByName),1,by_name);
            button(84,700,516,Id::Cancel,Action::Cancel);
        } else if(panel==Panel::Skin) {
            box(366,492);
            title(Id::ShelfSkin,422);
            const Id ids[]={Id::ShelfAcrylic,Id::ShelfDarkRail,Id::ShelfList};
            for(int i=0;i<3;++i) line(470+i*84,Action::Skin,shelf_layers,text(ids[i]),i,style==skins[i]);
            button(84,746,516,Id::Cancel,Action::Cancel);
        } else if(panel==Panel::Manage || panel==Panel::Delete) {
            const bool deleting=panel==Panel::Delete;
            const bool empty=managing_group && selected.empty();
            const int y=empty?568:delete_options.y;
            const int footer=y+(empty?192:delete_options.h-80);
            if(!options_only) {
                box(y-220,footer-y+332);
                title(!deleting?Id::ShelfManage:empty?Id::ShelfEmptyGroup:
                      managing_group?Id::ShelfDeleteGroup:Id::ShelfDeleteAsk,y-166);
                if(managing_group) group_summary(y-67);
                else if(deleting && batch) {
                    const int size=std::min(px,34);
                    centered(count_text(Id::ShelfChosen,int(selected.size())),342,y-91,size);
                    std::string summary;
                    int shown_count=0;
                    for(const auto &path:selected) {
                        if(shown_count++==3) { summary+=" ..."; break; }
                        auto it=library.entries.find(path);
                        if(!summary.empty()) summary+=" / ";
                        summary+=it!=library.entries.end() && !it->second.alias.empty() ?
                            it->second.alias : recent_book_base_name(path.c_str());
                    }
                    centered(system_font::ellipsize(summary,502,size),342,y-43,size);
                } else paragraph(single_title,y-67);
            }

            if(!deleting) {
                line(y,Action::Rename,shelf_edit_2,text(managing_group?Id::ShelfRenameGroup:Id::ShelfRename));
                if(!empty) line(y+84,Action::Move,shelf_corner_up_right,text(Id::ShelfMove));
                line(y+(empty?84:168),Action::Delete,shelf_trash_2,text(Id::Delete));
                button(84,footer,516,Id::Cancel,Action::Cancel);
            } else if(empty) {
                actions(footer,Id::Delete,Action::Remove);
            } else {
                const std::string label=text(Id::ShelfDeleteSource);
                const int size=fit_px(label,std::min(px,34),rowWidth-layout::menu_text_start-10);
                checkbox(rowX+layout::menu_icon_center,y+42,erase_source);
                ::text(label,rowX+layout::menu_text_start,system_font::centered_y(label,y+42,size),size);
                d.drawFastHLine(rowX+5,y+83,rowWidth-10,gray(165));
                hit({rowX,y,rowWidth,84},Action::Check);
                paragraph(text(erase_source?Id::ShelfIrreversible:Id::ShelfRemoveHint),y+168,3,std::min(px,34));
                actions(footer,erase_source?Id::ShelfFileDelete:Id::ShelfRemove,Action::Remove);
            }
        } else if(panel==Panel::Move) {
            const int count=int(library.groups.size())+1;
            const int pages=layout::move_pages(int(library.groups.size()));
            const int start=destination_page*destinations;
            const int height=358+std::min(destinations,count)*84+(pages>1?72:0);
            int y=(1216-height)/2;
            box(y,height); title(Id::ShelfMoveTo,y+48);
            if(managing_group) group_summary(y+109);
            else centered(count_text(Id::ShelfChosen,int(selected.size())),342,y+109,std::min(28,px));
            line(y+150,Action::NewMove,shelf_folder_plus,text(Id::ShelfCreate));
            y+=234;
            for(int j=0;j<destinations && j+start<count;++j) {
                int i=start+j;
                const std::string dest=i?library.groups[i-1]:std::string();
                bool current=std::all_of(selected.begin(),selected.end(),[&](const auto &p) {
                    auto it=library.entries.find(p);
                    return it==library.entries.end()?dest.empty():it->second.group==dest;
                });
                line(y+84*j,Action::Destination,i?shelf_folder:grid,i?dest:text(Id::Bookshelf),i,current);
            }
            y+=std::min(destinations,count)*84;
            if(pages>1) {
                centered(std::to_string(destination_page+1)+" / "+std::to_string(pages),342,y+36,25);
                if(start) { draw_icon_1bpp(d,chevron_left,166,y+36); hit({80,y,170,72},Action::Prev); }
                if(destination_page+1<pages) { draw_icon_1bpp(d,chevron_right,518,y+36); hit({434,y,170,72},Action::Next); }
                y+=72;
            }
            button(84,y+16,516,Id::Cancel,Action::Cancel);
        } else if(panel==Panel::Notice) {
            box(392,432); paragraph(notice,545,4);
            button(84,710,516,Id::Done,Action::Cancel);
        } else {
            box(370,476); const bool rename=panel==Panel::Rename;
            title(rename?(managing_group?Id::ShelfRenameGroup:Id::ShelfRename):Id::ShelfCreate,432);
            d.drawRoundRect(84,498,516,90,12,TFT_BLACK);
            const auto value=system_font::ellipsize(draft.empty()?text(Id::ShelfGroupName):draft,434,px);
            ::text(value,104,system_font::centered_y(value,543,px),px,draft.empty()?112:0);
            draw_icon_1bpp(d,shelf_edit_2,565,543); hit({84,498,516,90},Action::Edit);
            if(managing_group) group_summary(662);
            else paragraph(panel==Panel::CreateMove?count_text(Id::ShelfChosen,int(selected.size())):
                      std::string(text(rename?Id::ShelfAliasHint:Id::ShelfRootHint)),662);
            actions(736,rename?Id::ShelfSave:panel==Panel::CreateMove?Id::ShelfNewMove:Id::ShelfCreateAction,Action::Save);
        }
    }
    void draw(bool full = true) {
        press_tracker.cancel(); feedback_slot=-1;
        for(auto& pixels:cover_pixels) pixels.reset();
        const int64_t begin = esp_timer_get_time();
        draw_timing = {};
        M5.Display.startWrite(); M5.Display.setDither(false);
        M5.Display.setEpdMode(epd_mode_t::epd_hd);
        int32_t clip_x, clip_y, clip_w, clip_h;
        M5.Display.getClipRect(&clip_x,&clip_y,&clip_w,&clip_h);
        const int top = full ? 0 : 197;
        const int height = full || batch ? 1216-top : 899;
        M5.Display.setClipRect(0,top,684,height);
        const int64_t setup_end = esp_timer_get_time();
        M5.Display.fillRect(0,top,684,height,TFT_WHITE);
        const int64_t clear_end = esp_timer_get_time();
        if(full) header();
        const int64_t header_end = esp_timer_get_time();
        if(style==Style::List) {
            M5.Display.fillRoundRect(36,216,612,788,20,TFT_WHITE);
            M5.Display.drawRoundRect(36,216,612,788,20,gray(80));
        }
        int first=page()*capacity();
        for(int slot=0;slot<capacity() && first+slot<int(books.size());++slot) {
            const int64_t slot_begin = esp_timer_get_time();
            if(folder(first+slot)) draw_group(slot,first+slot);
            else if(style==Style::List) list_row(slot,first+slot);
            else cover(slot,first+slot);
            draw_timing.slot_us[slot] = esp_timer_get_time() - slot_begin;
        }
        const int64_t items_end = esp_timer_get_time();
        if(style!=Style::List) for(int row=0;row<3;++row) {
            if(style==Style::Acrylic) glass(M5.Display,layout::rail(row));
            else {
                int y=438+282*row;
                M5.Display.fillRect(36,y,612,12,gray(48));
                M5.Display.drawFastHLine(36,y,612,gray(88));
                M5.Display.drawFastHLine(36,y+11,612,gray(16));
            }
        }
        const int64_t rails_end = esp_timer_get_time();
        if(books.empty()) ui_centered(ui_locale::text(query.empty()?Id::BookshelfEmpty:Id::ShelfNoMatch),342,270,28,600,0,255);
        if(keyboard_focus && !books.empty()) {
            auto r=layout::cover(style,focus%capacity());
            M5.Display.drawRect(r.x-3,r.y-3,r.w+6,r.h+6,TFT_BLACK);
        }
        if(batch) for(int slot=0;slot<capacity() && first+slot<int(books.size());++slot) {
            if(folder(first+slot)) continue;
            draw_selection(first+slot);
        }
        footer();
        if(panel!=Panel::None) panel_draw();
        M5.Display.setClipRect(clip_x,clip_y,clip_w,clip_h);
        const int64_t footer_end = esp_timer_get_time();
        M5.Display.display(0,top,684,height); M5.Display.endWrite();
        const int64_t end = esp_timer_get_time();
        char slots[192] = {};
        size_t at = 0;
        for (int slot=0;slot<capacity() && first+slot<int(books.size());++slot) {
            const int n = std::snprintf(slots+at,sizeof(slots)-at,"%s%lld",
                slot ? "/" : "", (long long)draw_timing.slot_us[slot]);
            if (n < 0 || size_t(n) >= sizeof(slots)-at) break;
            at += size_t(n);
        }
        ESP_LOGI("BOOKSHELF", "draw timing us: style=%d full=%u page=%d setup=%lld clear=%lld header=%lld items=%lld rails=%lld footer_overlay=%lld submit=%lld total=%lld cover=%lld fallback=%lld progress=%lld covers=%u/%u bin_hits=%u slots=[%s]",
            int(style),unsigned(full),page()+1,
            (long long)(setup_end-begin),(long long)(clear_end-setup_end),
            (long long)(header_end-clear_end),(long long)(items_end-header_end),
            (long long)(rails_end-items_end),(long long)(footer_end-rails_end),
            (long long)(end-footer_end),(long long)(end-begin),
            (long long)draw_timing.cover_us,(long long)draw_timing.fallback_us,
            (long long)draw_timing.progress_us,draw_timing.cover_ok,
            draw_timing.cover_missing,draw_timing.bin_hits,slots);
    }
public:
    ~BookshelfActivity() override {
        request_home_quality_refresh();
    }
    void on_hide() override { release_feedback(); }
    void on_standby_enter() override {} // Keep cover feedback caches for the restored page.
    void on_create() override {
        const int64_t begin = esp_timer_get_time();
        const auto preferences = bookshelf_preferences::load();
        style = preferences.style;
        by_name = preferences.by_name;
        opening_animation = preferences.animation;
        const int64_t settings_end = esp_timer_get_time();
        reload();
        const int64_t reload_end = esp_timer_get_time();
        draw();
        ESP_LOGI("BOOKSHELF", "open timing us: settings=%lld reload=%lld before_draw=%lld books=%u",
            (long long)(settings_end-begin),(long long)(reload_end-settings_end),
            (long long)(reload_end-begin),unsigned(books.size()));
    }
    void on_show() override {
        if(!shown) { shown=true; return; }
        if(keyboard) { keyboard=false; draw(); return; }
        if(apply_search) { apply_search=false; reload(false); draw(); return; }
        reload(); draw();
    }
    void loop() override {
        if(M5.Display.displayBusy()) return;
        if(deferred_touch) {
            const auto event=deferred_event;deferred_touch=false;
            on_touch(event);return; // May open another activity or delete this one.
        }
        if(panel!=Panel::None) return;
        const int wanted=animate()
            ? press_tracker.update(touch_input_contact(),style,page()*capacity(),int(books.size())) : -1;
        if(feedback_slot>=0 && wanted!=feedback_slot) {
            if(paint_press(feedback_slot,false)) return;
            // A rare composition/allocation failure must not strand a lifted
            // cover. Repaint the existing content area as a recovery fallback.
            draw(false); return;
        }
        if(wanted>=0 && feedback_slot!=wanted) {
            if(paint_press(wanted,true)) return;
            press_tracker.cancel(); // No allocation retry loop while held.
        }
        if(wanted>=0 || feedback_slot>=0) return;
        if(touch_input_needs_fast_poll()) return;
        char clock[24]="--:--";
        if(time_basis_system_clock_valid()) time_basis_format_clock(std::time(nullptr),clock,sizeof(clock));
        // Keep the minute cadence, but react to charging/network icon changes.
        // Redraw the whole status strip together, not independent icon updates.
        if(last_clock==clock && uint32_t(lgfx::millis()-last_status_ms)<60000 &&
           last_charging==battery_status::charging() &&
           last_network==shelf_status_bar::indicator_state()) return;
        const auto previous_mode=M5.Display.getEpdMode();
        M5.Display.startWrite();
        M5.Display.setEpdMode(epd_mode_t::epd_text);
        M5.Display.fillRect(0,0,M5.Display.width(),shelf_status_bar::height,TFT_WHITE);
        status();
        M5.Display.display(0,0,M5.Display.width(),shelf_status_bar::height);
        M5.Display.endWrite();
        M5.Display.setEpdMode(previous_mode);
    }
    bool on_touch(const TouchEvent &e) override {
        if(panel!=Panel::None) {
            if(e.type==TouchEventType::Back) { cancel(); return true; }
            if(e.type==TouchEventType::Tap && !M5.Display.displayBusy()) {
                for(auto b:buttons) if(b.area.contains(e.x,e.y) && b.area.contains(e.start_x,e.start_y)) {
                    execute(b); return true;
                }
                if(panel==Panel::Menu || e.x<54 || e.x>=630) cancel();
            } else if(panel==Panel::Move) {
                if((e.type==TouchEventType::SwipeLeft || e.type==TouchEventType::SwipeUp) &&
                   destination_page+1<layout::move_pages(int(library.groups.size()))) {
                    ++destination_page; show(Panel::Move);
                } else if((e.type==TouchEventType::SwipeRight || e.type==TouchEventType::SwipeDown) &&
                          destination_page>0) { --destination_page; show(Panel::Move); }
            }
            return true;
        }
        // Let the press refresh finish before a turn/open mutates framebuffer
        // contents. Existing release gestures are retained, not regenerated.
        if((batch || style!=Style::List) && M5.Display.displayBusy()) {
            if(!deferred_touch) {deferred_event=e;deferred_touch=true;}
            return true;
        }
        if(feedback_slot>=0 && e.type==TouchEventType::Tap &&
           (!layout::card(style,feedback_slot).contains(e.start_x,e.start_y) ||
            !layout::card(style,feedback_slot).contains(e.x,e.y))) {
            deferred_event=e;deferred_touch=true;
            press_tracker.cancel();
            paint_press(feedback_slot,false);
            return true;
        }
        press_tracker.cancel();
        if(e.type==TouchEventType::Back) {
            if(!root_view()) up();
            else if(batch) exit_batch();
            else ActivityManager::instance().pop();
            return true;
        }
        if(e.type==TouchEventType::SwipeLeft || e.type==TouchEventType::SwipeUp) { turn(1); return true; }
        if(e.type==TouchEventType::SwipeRight || e.type==TouchEventType::SwipeDown) { turn(-1); return true; }
        if(e.type==TouchEventType::LongPress) {
            for(int slot=0; slot<capacity(); ++slot) {
                const int index=page()*capacity()+slot;
                if(index>=int(books.size())) break;
                const auto card=layout::card(style,slot);
                if(card.contains(e.start_x,e.start_y) && card.contains(e.x,e.y)) {
                    if(!batch) manage(index);
                    break;
                }
            }
            return true;
        }
        if(e.type!=TouchEventType::Tap) return false;
        keyboard_focus=false;
        if(!root_view() && back_area.contains(e.x,e.y)) { up(); return true; }
        if(batch && exit_area.contains(e.x,e.y)) { exit_batch(); return true; }
        if(batch && e.y>=1097) {
            if(batch_button(0).contains(e.x,e.y)) exit_batch();
            else if(!selected.empty()) {
                if(batch_button(1).contains(e.x,e.y)) { destination_page=0; show(Panel::Move); }
                else if(batch_button(2).contains(e.x,e.y)) show(Panel::Delete);
            }
            return true;
        }
        const int tab=reading_navigation_layout::tab_at(e.x,e.y);
        if(tab>=0) {
            if(tab==0) launch_reading_home();
            else if(tab==2) switch_to_reading_files();
            return true;
        }
        if(!batch && layout::search(root_view() && has_opds).contains(e.x,e.y)) {
            input_search(); return true;
        }
        if(!batch && root_view() && has_opds && opds_switch_hit(e.x,e.y)) {
            launch_opds_browser([this] { panel=Panel::Menu; highlight=-1; });
            return true;
        }
        if(!batch && layout::menu.contains(e.x,e.y)) { show(Panel::Menu); return true; }
        if(layout::previous.contains(e.x,e.y)) { turn(-1); return true; }
        if(layout::next.contains(e.x,e.y)) { turn(1); return true; }
        for(int slot=0;slot<capacity();++slot)
            if(layout::card(style,slot).contains(e.x,e.y)) {
                if(style!=Style::List && !layout::card(style,slot).contains(e.start_x,e.start_y)) return true;
                open(page()*capacity()+slot); return true;
            }
        return false;
    }
    bool on_navigation_key(int direction) override { return on_key(direction < 0 ? APP_KEY_UP : APP_KEY_DOWN); }
    bool on_key(int key) override {
        if(key==APP_KEY_BACK) { TouchEvent e; e.type=TouchEventType::Back; return on_touch(e); }
        if(panel!=Panel::None) {
            if(key==APP_KEY_OK && highlight>=0 && highlight<int(buttons.size())) execute(buttons[highlight]);
            else if((key==APP_KEY_UP || key==APP_KEY_DOWN) && !buttons.empty()) {
                const int count=int(buttons.size());
                highlight=highlight<0?(key==APP_KEY_UP?count-1:0):(highlight+(key==APP_KEY_UP?-1:1)+count)%count;
                draw();
            }
            return true;
        }
        if(key==APP_KEY_UP || key==APP_KEY_DOWN) {
            if(!books.empty()) {
                focus=std::max(0,std::min(int(books.size())-1,focus+(key==APP_KEY_UP?-1:1)));
                keyboard_focus=true; draw(false);
            }
            return true;
        }
        if(key==APP_KEY_OK) { open(focus); return true; }
        return false;
    }
};
}
void launch_bookshelf() { ActivityManager::instance().push(new BookshelfActivity()); }
void switch_to_bookshelf() { ActivityManager::instance().show_above_root(new BookshelfActivity()); }
