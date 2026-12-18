#pragma once
#include "ui/ReadingNavigationLayout.h"
#include <string>

// Portrait geometry adapted from read-pico-reader app_files.c.
// Copyright 2026 mindreset. SPDX-License-Identifier: Apache-2.0
namespace file_browser_layout {
struct Rect {
    int x, y, w, h;
    constexpr bool contains(int px, int py) const {
        return px >= x && px < x+w && py >= y && py < y+h;
    }
};
constexpr int nav_top = reading_navigation_layout::top;
constexpr int path_x = 104, path_width = 648 - path_x;
constexpr Rect transfer_add{592,90,56,56};
constexpr Rect transfer_menu{368,158,280,332};
constexpr Rect transfer(int i) {
    return {transfer_menu.x+20,transfer_menu.y+20+i*100,transfer_menu.w-40,92};
}
constexpr Rect sheet{20,430,644,626};
constexpr Rect close{596,446,56,64};
constexpr Rect cancel{40,930,604,76};
constexpr Rect action(int i) { return {40+(i%2)*312,648+(i/2)*122,292,100}; }
// Font metrics determine content bounds; rendering and hit testing share them.
struct Content {
    int path_center, separator_y, top, row_h, count;
    Rect usage_bar, sort_button;
    int usage_center, root_y, root_h;
    constexpr Rect hidden_switch() const { return {sort_button.x-96,root_y,80,root_h}; }
    constexpr int bottom() const { return top + count * row_h; }
    constexpr int row_at(int y) const {
        return y >= top && y < bottom() ? (y-top)/row_h : -1;
    }
};
constexpr int maximum(int a,int b) { return a>b?a:b; }
constexpr Content content(bool home,int path_h,int name_h,int detail_h,int root_h,int sort_w,int storage_h) {
    const int path_center = 76 + maximum(34, (path_h+1)/2+6);
    const int separator = 2*path_center - 76;
    const int usage_top = 168;
    const int usage_h = maximum(detail_h,storage_h);
    const Rect bar{36,usage_top+usage_h+6,612,18};
    const int root_y = bar.y+bar.h+12;
    const int root_height = maximum(48,maximum(root_h,detail_h)+10);
    const int top = home ? root_y+root_height+10 : separator+6;
    const int available = 1025-top;
    const int count = maximum(1,available/maximum(78,name_h+detail_h+18));
    return {path_center,separator,top,available/count,count,bar,
            {648-sort_w,root_y,sort_w,root_height},usage_top+usage_h/2,root_y,root_height};
}

// Keep the root and as many trailing whole folders as will fit. Only shorten
// the leaf itself if it alone exceeds the space left after the root.
template<class Measure>
std::string compact_path(const std::string &path, int width, Measure measure) {
    if (measure(path) <= width) return path;
    const auto root_end = path.find('/',1);
    const auto last = path.rfind('/');
    const std::string root = path.substr(0,root_end);
    if (root_end != std::string::npos) {
        for (auto slash=path.find('/',root_end+1); slash!=std::string::npos;
             slash=path.find('/',slash+1)) {
            auto candidate = root+"/..."+path.substr(slash);
            if (measure(candidate)<=width) return candidate;
        }
    }
    const auto leaf = last == std::string::npos ? 0 : last+1;
    std::string prefix = root_end==std::string::npos ? path.substr(0,leaf)
        : root_end==last ? root+"/" : root+"/.../";
    if (measure(prefix+"...")>width) prefix.clear();
    std::string tail;
    for (size_t i=path.size(); i>leaf;) {
        --i;
        while (i>leaf && (static_cast<unsigned char>(path[i])&0xc0)==0x80) --i;
        if (measure(prefix+"..."+path.substr(i))>width) break;
        tail=path.substr(i);
    }
    return prefix+"..."+tail;
}
}
