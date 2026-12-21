#pragma once
#include "ui/BookshelfLayout.h"
#include <M5Unified.h>

namespace bookshelf_layout {
inline void draw_search(bool has_switch) {
    const auto area=search(has_switch);
    const int x=area.x+39, y=116;
    for(int i=0;i<4;++i) {
        M5.Display.drawCircle(x,y,15-i,TFT_BLACK);
        M5.Display.drawLine(x+9+i,y+9,x+18+i,y+18,TFT_BLACK);
    }
}
}
