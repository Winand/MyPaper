#pragma once

#include "parser/epub_html.h"

#include <string>
#include <vector>

struct MarkdownTocItem {
    std::string title;
    int depth = 0;
};

struct MarkdownSection {
    uint32_t offset = 0, bytes = 0;
    char fence = 0;
    uint32_t fence_len = 0;
    metadata_memory::String title;
    int depth = 0;
};
using MarkdownSections = metadata_memory::Vector<MarkdownSection>;
bool markdown_index(const char *path, MarkdownSections &sections);
bool markdown_read(const char *path, const MarkdownSection &section, std::string *out);

// Parses UTF-8 Markdown into the same neutral blocks used by the reflow
// reader. Image hrefs are resolved against source_path.
bool markdown_parse_blocks(const std::string &source,
                           const std::string &source_path,
                           std::vector<EpubContentBlock> *blocks,
                           std::vector<MarkdownTocItem> *toc = nullptr);
