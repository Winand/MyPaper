#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include "memory/MetadataAllocator.h"
#include <vector>
#include "renderer/InlineStyle.h"
#include "renderer/ParagraphAlignment.h"

struct EpubFootnoteRef {
    enum class Kind : uint8_t { LinkedFootnote, RubyText, InlineSup };
    size_t byte_start = 0;
    size_t byte_end = 0;
    std::string target;
    std::string content;
    Kind kind = Kind::LinkedFootnote;
};

struct EpubSourcePoint {
    size_t display = 0;
    size_t source = 0;
};

enum class EpubContentBlockType {
    Text,
    Image,
    HorizontalRule,
    PageBreak,
};

struct EpubTextBlock {
    std::string text;
    int blank_before = 0;
    int blank_after = 1;
    bool heading = false;
    int heading_level = 0;
    bool page_break_before = false;
};

struct EpubContentBlock {
    EpubContentBlockType type = EpubContentBlockType::Text;
    std::string text;
    std::string href;
    int image_width = 0;
    int image_height = 0;
    int blank_before = 0;
    int blank_after = 1;
    bool heading = false;
    int heading_level = 0;
    bool page_break_before = false;
    std::vector<EpubFootnoteRef> footnotes;
    size_t source_text_bytes = 0;
    std::vector<EpubSourcePoint> source_points;
    std::vector<inline_style::Span> styles;
    ParagraphAlignment alignment = ParagraphAlignment::Automatic;
};

// IDs borrow the book's immutable TOC strings for the lifetime of this layout.
struct EpubTocAnchor {
    std::string_view id;
    int toc;
    size_t block = SIZE_MAX;
    uint64_t position = 0;
    int page = 0;
};
using EpubTocAnchors = metadata_memory::Vector<EpubTocAnchor>;

bool epub_parse_xhtml_text_blocks(const std::string &xhtml, std::vector<EpubTextBlock> *blocks);
using EpubStylesheetReader = bool (*)(const std::string &href, size_t max_size, std::string *css);
bool epub_parse_xhtml_blocks(const std::string &xhtml, const std::string &item_href,
                             std::vector<EpubContentBlock> *blocks,
                             bool inline_sup_annotations = false,
                             bool preserve_inline_styles = false,
                             bool preserve_book_styles = false,
                             EpubStylesheetReader read_stylesheet = nullptr,
                             const char *fallback_stylesheet = nullptr,
                             bool web_fragment = false, EpubTocAnchors *anchors = nullptr);
bool epub_resolve_footnote(const std::string &xhtml, const std::string &item_href,
                           const std::string &target, std::string *content);
