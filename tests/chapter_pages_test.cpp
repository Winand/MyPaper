#include "renderer/ChapterPages.h"
#include <cassert>

int main()
{
    EpubTocAnchors anchors{{"a", 0}, {"b", 1}, {"c", 2}, {"missing", 3}, {"a", 4}};
    std::vector<EpubContentBlock> blocks;
    assert(epub_parse_xhtml_blocks(
        "<p>ABC</p><h1 id='a'>xyz</h1><p><a name='b'/>def<span id='c'>ghi</span></p>",
        "body.xhtml", &blocks, false, true, true, nullptr, nullptr, false, &anchors));
    assert(anchors[0].position == 4 && anchors[1].position == 8 && anchors[2].position == 11);
    assert(anchors[3].block == SIZE_MAX && anchors[4].position == 4);

    document_layout::Pages pages;
    auto add = [&](uint64_t pos) {
        document_layout::PageItem item;
        item.content_position = pos;
        pages.push_back({item});
    };
    add(0); add(8);
    chapter_pages::resolve(anchors, pages);
    assert(anchors[0].page == 0 && anchors[1].page == 1 && anchors[2].page == 1);
    pages.clear();
    add(0); add(4); add(8); add(11);
    chapter_pages::resolve(anchors, pages);
    assert(anchors[0].page == 1 && anchors[1].page == 2 && anchors[2].page == 3);
    assert(anchors[4].page == 1);
}
