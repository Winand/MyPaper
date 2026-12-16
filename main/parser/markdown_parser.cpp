#include "parser/markdown_parser.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <memory>
#include <climits>
#include <cstring>
#ifdef ESP_PLATFORM
#include "utils/CooperativeYield.h"
#endif

namespace {

struct InlineResult {
    std::string text;
    std::vector<inline_style::Span> styles;
};

static std::string trim(const std::string &value)
{
    size_t first = 0;
    while (first < value.size() && std::isspace((unsigned char)value[first])) ++first;
    size_t last = value.size();
    while (last > first && std::isspace((unsigned char)value[last - 1])) --last;
    return value.substr(first, last - first);
}

static bool marker_has_close(const std::string &source, size_t at, const std::string &marker)
{
    const size_t close = source.find(marker, at + marker.size());
    return close != std::string::npos && close > at + marker.size();
}

static bool underscore_delimiter(const std::string &source, size_t at, size_t count)
{
    const bool left_word = at > 0 && std::isalnum((unsigned char)source[at - 1]);
    const bool right_word = at + count < source.size() &&
                            std::isalnum((unsigned char)source[at + count]);
    return !(left_word && right_word);
}

static InlineResult parse_inline(const std::string &source, uint8_t initial_flags = inline_style::None)
{
    InlineResult result;
    uint8_t flags = inline_style::None;
    size_t run_start = 0;
    uint8_t run_flags = initial_flags;
    auto change_flags = [&](uint8_t next) {
        if (run_flags != inline_style::None && result.text.size() > run_start) {
            result.styles.push_back({run_start, result.text.size(), run_flags});
        }
        run_start = result.text.size();
        run_flags = next | initial_flags;
        flags = next;
    };

    for (size_t i = 0; i < source.size();) {
        if (source[i] == '\\' && i + 1 < source.size()) {
            result.text.push_back(source[i + 1]);
            i += 2;
            continue;
        }
        if (source[i] == '`') {
            size_t close = source.find('`', i + 1);
            if (close != std::string::npos) {
                const uint8_t before = flags;
                change_flags(flags | inline_style::Code);
                result.text.append(source, i + 1, close - i - 1);
                change_flags(before);
                i = close + 1;
                continue;
            }
        }
        if (source[i] == '[' || (source[i] == '!' && i + 1 < source.size() && source[i + 1] == '[')) {
            const bool image = source[i] == '!';
            const size_t label_start = i + (image ? 2 : 1);
            size_t label_end = source.find(']', label_start);
            if (label_end != std::string::npos && label_end + 1 < source.size() &&
                source[label_end + 1] == '(') {
                size_t url_end = source.find(')', label_end + 2);
                if (url_end != std::string::npos) {
                    result.text.append(source, label_start, label_end - label_start);
                    i = url_end + 1;
                    continue;
                }
            }
        }

        std::string marker;
        uint8_t mask = inline_style::None;
        if (i + 3 <= source.size() &&
            (source.compare(i, 3, "***") == 0 || source.compare(i, 3, "___") == 0)) {
            marker = source.substr(i, 3);
            mask = inline_style::Bold | inline_style::Italic;
        } else if (i + 2 <= source.size() &&
                   (source.compare(i, 2, "**") == 0 || source.compare(i, 2, "__") == 0)) {
            marker = source.substr(i, 2);
            mask = inline_style::Bold;
        } else if (source[i] == '*' || source[i] == '_') {
            marker.assign(1, source[i]);
            mask = inline_style::Italic;
        }
        if (!marker.empty() && (marker[0] != '_' || underscore_delimiter(source, i, marker.size())) &&
            ((flags & mask) != 0 || marker_has_close(source, i, marker))) {
            change_flags(flags ^ mask);
            i += marker.size();
            continue;
        }

        result.text.push_back(source[i++]);
    }
    if (run_flags != inline_style::None && result.text.size() > run_start) {
        result.styles.push_back({run_start, result.text.size(), run_flags});
    }
    return result;
}

static std::string dirname_of(const std::string &path)
{
    const size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

static std::string normalize_path(const std::string &path)
{
    std::string input = path;
    std::replace(input.begin(), input.end(), '\\', '/');
    std::string prefix;
    size_t start = 0;
    if (!input.empty() && input[0] == '/') { prefix = "/"; start = 1; }
    std::vector<std::string> parts;
    while (start <= input.size()) {
        size_t slash = input.find('/', start);
        std::string part = input.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (!part.empty() && part != ".") {
            if (part == ".." && !parts.empty()) parts.pop_back();
            else if (part != "..") parts.push_back(part);
        }
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    std::string out = prefix;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (!out.empty() && out.back() != '/') out += '/';
        out += parts[i];
    }
    return out;
}

static bool parse_image_line(const std::string &line, const std::string &source_path,
                             EpubContentBlock *block)
{
    const std::string value = trim(line);
    if (value.rfind("![", 0) != 0) return false;
    const size_t alt_end = value.find("](", 2);
    const size_t close = value.rfind(')');
    if (alt_end == std::string::npos || close == std::string::npos || close <= alt_end + 2) return false;
    if (!trim(value.substr(close + 1)).empty()) return false;
    std::string target = trim(value.substr(alt_end + 2, close - alt_end - 2));
    if (!target.empty() && target.front() == '<' && target.back() == '>') {
        target = target.substr(1, target.size() - 2);
    } else {
        const size_t title = target.find_first_of(" \t");
        if (title != std::string::npos) target.erase(title);
    }
    if (target.empty() || target.find("://") != std::string::npos || target.rfind("data:", 0) == 0) return false;
    if (target.front() != '/') target = dirname_of(source_path) + "/" + target;
    block->type = EpubContentBlockType::Image;
    block->href = normalize_path(target);
    block->blank_after = 1;
    return true;
}

static bool horizontal_rule(const std::string &line)
{
    std::string compact;
    for (char c : trim(line)) if (c != ' ' && c != '\t') compact.push_back(c);
    if (compact.size() < 3) return false;
    return std::all_of(compact.begin(), compact.end(), [&](char c) { return c == compact[0]; }) &&
           (compact[0] == '-' || compact[0] == '*' || compact[0] == '_');
}

static void append_text_block(std::vector<EpubContentBlock> *blocks,
                              const std::string &source, bool heading = false,
                              int heading_level = 0, uint8_t initial_style = inline_style::None)
{
    InlineResult parsed = parse_inline(trim(source), initial_style);
    if (parsed.text.empty()) return;
    EpubContentBlock block;
    block.type = EpubContentBlockType::Text;
    block.text = std::move(parsed.text);
    block.styles = std::move(parsed.styles);
    const auto font_scale = inline_style::heading_scale(heading_level);
    if (heading && font_scale != 100)
        block.styles.insert(block.styles.begin(), {0, block.text.size(), inline_style::None, font_scale});
    block.heading = heading;
    block.heading_level = heading_level;
    block.blank_before = heading ? 1 : 0;
    block.blank_after = 1;
    blocks->push_back(std::move(block));
}

size_t fence_width(const std::string &line)
{
    if (line.empty() || (line.front() != '~' && line.front() != '`')) return 0;
    const size_t end = line.find_first_not_of(line.front());
    return end == std::string::npos ? line.size() : end;
}

int heading_level(const std::string &line)
{
    size_t n = 0;
    while (n < line.size() && line[n] == '#') ++n;
    return n && n <= 6 && n < line.size() && (line[n] == ' ' || line[n] == '\t') ? int(n) : 0;
}

} // namespace

bool markdown_index(const char *path, MarkdownSections &sections)
{
    sections.clear();
    std::unique_ptr<FILE, decltype(&std::fclose)> file(std::fopen(path, "rb"), &std::fclose);
    if (!file) return false;
    constexpr size_t chunk = 32 * 1024;
    metadata_memory::Vector<char> buffer(chunk);
    metadata_memory::Budget budget;
    std::string line;
    uint32_t offset = 0, fence_len = 0, lines = 0;
    char fence = 0;
    bool continued = false, content = false;
    auto consume = [&](bool partial) {
        const uint32_t end = offset + uint32_t(line.size());
        if (end < offset || end > LONG_MAX) return false;
        if (!offset && line.compare(0, 3, "\xef\xbb\xbf") == 0) {
            line.erase(0, 3);
            offset += 3;
        }
        const auto stripped = trim(line);
        const auto markers = continued ? 0 : fence_width(stripped);
        const int level = fence || continued ? 0 : heading_level(stripped);
        // Skip empty space between chunks. Never create a blank chunk just
        // because the document ends with many blank lines or a closing fence.
        if (!content && stripped.empty() && !fence) {
            offset = end;
            continued = partial;
            line.clear();
            return true;
        }
        // Also bound dense lists: every small item becomes a separate layout block.
        if (sections.empty() || (content && (level || lines >= 512 ||
            end - sections.back().offset > 96 * 1024))) {
            if (!budget.add(sections.size(), sizeof(MarkdownSection), {level ? stripped.size() : 0}))
                return false;
            sections.emplace_back();
            auto &part = sections.back();
            part.offset = offset;
            part.fence = fence;
            part.fence_len = fence_len;
            content = false;
            lines = 0;
        }
        auto &part = sections.back();
        if (!content && end - part.offset > 96 * 1024) {
            part.offset = offset;
            part.fence = fence;
            part.fence_len = fence_len;
        }
        if (level) {
            auto title = trim(stripped.substr(level));
            while (!title.empty() && title.back() == '#') title.pop_back();
            part.title = parse_inline(trim(title), inline_style::Bold).text;
            part.depth = level - 1;
        }
        if (markers >= 3) {
            if (!fence) { fence = stripped[0]; fence_len = uint32_t(markers); }
            else if (stripped[0] == fence && markers >= fence_len) { fence = 0; fence_len = 0; }
        } else if (!stripped.empty()) content = true;
        ++lines;
        part.bytes = end - part.offset;
        offset = end;
        continued = partial;
        line.clear();
        return true;
    };
#ifdef ESP_PLATFORM
    CooperativeYield cooperative;
#endif
    for (;;) {
        const size_t n = std::fread(buffer.data(), 1, chunk, file.get());
        for (size_t i = 0; i < n; ++i) {
            const char c = buffer[i];
            if (line.size() >= chunk && (static_cast<unsigned char>(c) & 0xc0) != 0x80 &&
                !consume(true)) return false;
            line += c;
            if (c == '\n' && !consume(false)) return false;
        }
#ifdef ESP_PLATFORM
        cooperative.ifDue();
#endif
        if (n < chunk) break;
    }
    if (std::ferror(file.get()) || (!line.empty() && !consume(false))) return false;
    if (!content && !sections.empty()) sections.pop_back();
    return !sections.empty();
}

bool markdown_read(const char *path, const MarkdownSection &section, std::string *out)
{
    std::unique_ptr<FILE, decltype(&std::fclose)> file(std::fopen(path, "rb"), &std::fclose);
    if (!out || !file || std::fseek(file.get(), section.offset, SEEK_SET)) return false;
    // Reopen a fenced block split by a size boundary without changing the file.
    out->assign(section.fence_len, section.fence);
    if (section.fence) *out += '\n';
    const size_t prefix = out->size();
    out->resize(prefix + section.bytes);
    return std::fread(out->data() + prefix, 1, section.bytes, file.get()) == section.bytes;
}

bool markdown_parse_blocks(const std::string &source, const std::string &source_path,
                           std::vector<EpubContentBlock> *blocks,
                           std::vector<MarkdownTocItem> *toc)
{
    if (!blocks) return false;
    blocks->clear();
    if (toc) toc->clear();

    std::string paragraph;
    bool fenced = false;
    char fence_char = 0;
    size_t fence_len = 0;
    std::string code;
    auto flush_paragraph = [&]() {
        if (!paragraph.empty()) append_text_block(blocks, paragraph);
        paragraph.clear();
    };

    size_t pos = 0;
    while (pos <= source.size()) {
        size_t end = source.find('\n', pos);
        std::string line = source.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        pos = end == std::string::npos ? source.size() + 1 : end + 1;

        const std::string stripped = trim(line);
        const size_t marker_count = fence_width(stripped);
        if (marker_count >= 3) {
            if (!fenced) {
                flush_paragraph();
                fenced = true;
                fence_char = stripped[0];
                fence_len = marker_count;
                code.clear();
            } else if (stripped[0] == fence_char && marker_count >= fence_len) {
                append_text_block(blocks, code, false, 0, inline_style::Code);
                fenced = false;
                code.clear();
            }
            continue;
        }
        if (fenced) {
            if (!code.empty()) code += '\n';
            code += line;
            continue;
        }
        if (stripped.empty()) {
            flush_paragraph();
            continue;
        }

        if (const int hashes = heading_level(stripped)) {
            flush_paragraph();
            std::string heading_text = trim(stripped.substr(hashes + 1));
            while (!heading_text.empty() && heading_text.back() == '#') heading_text.pop_back();
            heading_text = trim(heading_text);
            append_text_block(blocks, heading_text, true, (int)hashes, inline_style::Bold);
            if (toc && !blocks->empty()) toc->push_back({blocks->back().text, (int)hashes - 1});
            continue;
        }
        if (horizontal_rule(stripped)) {
            flush_paragraph();
            EpubContentBlock block;
            block.type = EpubContentBlockType::HorizontalRule;
            blocks->push_back(std::move(block));
            continue;
        }
        EpubContentBlock image;
        if (parse_image_line(stripped, source_path, &image)) {
            flush_paragraph();
            blocks->push_back(std::move(image));
            continue;
        }

        std::string text = stripped;
        uint8_t initial_style = inline_style::None;
        if (text.rfind(">", 0) == 0) {
            flush_paragraph();
            text = "│ " + trim(text.substr(1));
            initial_style = inline_style::Italic;
            append_text_block(blocks, text, false, 0, initial_style);
            continue;
        }
        if (text.size() >= 2 && (text[0] == '-' || text[0] == '*' || text[0] == '+') && text[1] == ' ') {
            flush_paragraph();
            append_text_block(blocks, "• " + trim(text.substr(2)));
            continue;
        }
        size_t digit = 0;
        while (digit < text.size() && std::isdigit((unsigned char)text[digit])) ++digit;
        if (digit > 0 && digit + 1 < text.size() && text[digit] == '.' && text[digit + 1] == ' ') {
            flush_paragraph();
            append_text_block(blocks, text.substr(0, digit + 1) + " " + trim(text.substr(digit + 2)));
            continue;
        }

        if (!paragraph.empty()) paragraph += ' ';
        paragraph += stripped;
    }
    if (fenced && !code.empty()) append_text_block(blocks, code, false, 0, inline_style::Code);
    flush_paragraph();
    return !blocks->empty();
}
