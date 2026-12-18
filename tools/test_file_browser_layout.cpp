#include "../main/ui/FileBrowserLayout.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>
namespace fl = file_browser_layout;
int main() {
    auto measure=[](const std::string &s){ return int(s.size()); };
    assert(fl::compact_path("/sdcard/books",13,measure)=="/sdcard/books");
    assert(fl::compact_path("/sdcard/longfolder/books/小说",24,measure)=="/sdcard/.../books/小说");
    assert(fl::compact_path("/sdcard/很长很长的目录名",17,measure)=="/sdcard/...录名");
    assert(fl::content(true,32,36,30,33,120,42).count==8);
    assert(fl::content(false,32,36,30,33,120,42).count==10);
    for(int i=0;i<3;++i) {
        auto r=fl::transfer(i);
        assert(r.contains(r.x,r.y));
        assert(!r.contains(r.x+r.w,r.y));
        assert(!r.contains(r.x,r.y+r.h));
        assert(r.x>=0 && r.x+r.w<=684);
        assert(fl::transfer_menu.contains(r.x,r.y));
        assert(fl::transfer_menu.contains(r.x+r.w-1,r.y+r.h-1));
        if(i<2) assert(r.y+r.h<=fl::transfer(i+1).y);
    }
    for(int i=0;i<3;++i) {
        auto r=fl::action(i);
        assert(fl::sheet.contains(r.x,r.y));
        assert(fl::sheet.contains(r.x+r.w-1,r.y+r.h-1));
        assert(r.y+r.h < fl::cancel.y);
    }
    assert(fl::cancel.y+fl::cancel.h < fl::sheet.y+fl::sheet.h);
    assert(fl::sheet.y+fl::sheet.h < fl::nav_top);
    for(bool home : {true,false}) {
        for(int name_h : {30,42,60,80}) {
            const auto c=fl::content(home,name_h,name_h,name_h-4,name_h,180,name_h+8);
            assert(c.row_h>=name_h+(name_h-4)+18);
            assert(c.count>=1);
            if(home) {
                assert(c.usage_center+(name_h+8)/2<c.usage_bar.y);
                assert(c.root_y>=c.usage_bar.y+c.usage_bar.h+12);
                assert(c.root_h>=name_h+10);
                assert(c.top>=c.root_y+c.root_h+10);
                assert(c.sort_button.y==c.root_y && c.sort_button.h==c.root_h);
                assert(c.sort_button.x+c.sort_button.w==648);
                const auto toggle=c.hidden_switch();
                assert(toggle.x+toggle.w<c.sort_button.x);
                assert(toggle.y>=c.usage_bar.y+c.usage_bar.h && toggle.y+toggle.h<=c.top);
                assert(toggle.contains(toggle.x+40,toggle.y+toggle.h/2));
                assert(!toggle.contains(c.sort_button.x,c.sort_button.y));
            }
            assert(c.bottom()<=1025);
            if(!home) {
                assert(c.path_center-name_h/2>=76);
                assert(c.separator_y>=c.path_center+name_h/2+6);
                assert(c.top>=c.separator_y+6);
            }
            assert(c.row_at(c.top-1)==-1);
            assert(c.row_at(c.bottom())==-1);
            for(int i=0;i<c.count;++i) {
                assert(c.row_at(c.top+i*c.row_h)==i);
                assert(c.row_at(c.top+(i+1)*c.row_h-1)==i);
            }
        }
    }
    std::puts("File browser layout: PASS");
}
