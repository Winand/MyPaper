#pragma once
#include "parser/epub_html.h"
#include "renderer/DocumentLayout.h"

namespace chapter_pages {

inline uint64_t start(const document_layout::Page &page)
{
    for (const auto &item : page)
        if (item.type != document_layout::PageItemType::Space) return item.content_position;
    return page.empty() ? 0 : page.front().content_position;
}

inline int find(const document_layout::Pages &pages, uint64_t position)
{
    auto after = std::upper_bound(pages.begin(), pages.end(), position,
        [](uint64_t pos, const auto &page) { return pos < start(page); });
    return std::max(0, int(after - pages.begin()) - 1);
}

inline void resolve(EpubTocAnchors &anchors, const document_layout::Pages &pages)
{
    for (auto &anchor : anchors)
        if (anchor.block != SIZE_MAX) anchor.page = find(pages, anchor.position);
}

} // namespace chapter_pages
