#include "parser/docx_parser.h"
#include "parser/epub_html.h"
#include <algorithm>
#include "storage/app_paths.h"
#include <sys/stat.h>
#include <memory>
#include <cctype>
#include <cstdlib>
#include <unordered_map>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace {
constexpr uint32_t XML_LIMIT = 256 * 1024 * 1024;
constexpr uint32_t HTML_LIMIT = 256 * 1024 * 1024;
constexpr size_t TOKEN_LIMIT = 128 * 1024;
constexpr size_t SECTION_TARGET = 64 * 1024;
struct Tag {
    std::string name;
    std::unordered_map<std::string, std::string> attrs;
    bool end = false, empty = false;
    size_t begin = 0, after = 0;
};
std::string local(const std::string &name)
{
    size_t colon = name.find(':');
    return name.substr(colon == std::string::npos ? 0 : colon + 1);
}
std::string attr(const Tag &tag, const char *key)
{
    auto it = tag.attrs.find(key);
    return it == tag.attrs.end() ? std::string() : it->second;
}
// No DTD/entity expansion, no DOM. Quotes and comments cannot terminate a tag.
bool next_tag(const std::string &xml, size_t *cursor, Tag *tag)
{
    while (*cursor < xml.size()) {
        const size_t start = xml.find('<', *cursor);
        if (start == std::string::npos) { *cursor = xml.size(); return false; }
        if (xml.compare(start, 4, "<!--") == 0) {
            const size_t end = xml.find("-->", start + 4);
            *cursor = end == std::string::npos ? xml.size() : end + 3;
            continue;
        }
        char quote = 0;
        size_t end = start + 1;
        for (; end < xml.size(); ++end) {
            const char c = xml[end];
            if (quote) { if (c == quote) quote = 0; }
            else if (c == '\'' || c == '"') quote = c;
            else if (c == '>') break;
        }
        if (end == xml.size()) { *cursor = end; return false; }
        *cursor = end + 1;
        if (xml[start + 1] == '?' || xml[start + 1] == '!') continue;
        *tag = {};
        tag->begin = start; tag->after = *cursor;
        size_t p = start + 1;
        tag->end = xml[p] == '/';
        if (tag->end) ++p;
        size_t first = p;
        while (p < end && !std::isspace((unsigned char)xml[p]) && xml[p] != '/') ++p;
        tag->name = local(xml.substr(first, p - first));
        tag->empty = xml[end - 1] == '/';
        while (p < end) {
            while (p < end && (std::isspace((unsigned char)xml[p]) || xml[p] == '/')) ++p;
            first = p;
            while (p < end && xml[p] != '=' && !std::isspace((unsigned char)xml[p])) ++p;
            std::string key = local(xml.substr(first, p - first));
            while (p < end && std::isspace((unsigned char)xml[p])) ++p;
            if (p >= end || xml[p++] != '=') break;
            while (p < end && std::isspace((unsigned char)xml[p])) ++p;
            if (p >= end || (xml[p] != '\'' && xml[p] != '"')) break;
            const char delimiter = xml[p++]; first = p;
            while (p < end && xml[p] != delimiter) ++p;
            tag->attrs[key] = xml.substr(first, p - first);
            if (p < end) ++p;
        }
        return !tag->name.empty();
    }
    return false;
}
void yield_due(int64_t *last)
{
    if (esp_timer_get_time() - *last >= 500000) {
        vTaskDelay(1);
        *last = esp_timer_get_time();
    }
}
bool read_xml(EpubZip &zip, const std::string &part, std::string *out, size_t limit)
{
    EpubZip::Entry info;
    if (!zip.entry_info(part, &info) || info.uncompressed_size > limit) return false;
    out->clear();
    out->reserve(info.uncompressed_size);
    return zip.stream_entry(part, uint32_t(limit), [&](const uint8_t *bytes, size_t size) {
        if (size) out->append(reinterpret_cast<const char *>(bytes), size);
        return true;
    });
}
std::string text_of(const std::string &html)
{
    std::vector<EpubContentBlock> blocks;
    epub_parse_xhtml_blocks("<p>" + html + "</p>", "", &blocks);
    std::string text;
    for (const auto &block : blocks) if (block.type == EpubContentBlockType::Text) text += block.text;
    return text;
}
std::string escape(const std::string &s)
{
    std::string out;
    for (char c : s) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '"') out += "&quot;";
        else out += c;
    }
    return out;
}
std::string directory(const std::string &part)
{
    const size_t slash = part.find_last_of('/');
    return slash == std::string::npos ? "" : part.substr(0, slash + 1);
}
std::string resolve(const std::string &part, const std::string &raw)
{
    const std::string target = text_of(raw);
    if (target.empty() || target.find(':') != std::string::npos ||
        target.find('\\') != std::string::npos) return "";
    const std::string joined = target[0] == '/' ? target.substr(1) : directory(part) + target;
    std::vector<std::string> segments;
    for (size_t p = 0; p < joined.size();) {
        size_t end = joined.find('/', p);
        if (end == std::string::npos) end = joined.size();
        std::string segment = joined.substr(p, end - p); p = end + 1;
        if (segment == "..") { if (segments.empty()) return ""; segments.pop_back(); }
        else if (!segment.empty() && segment != ".") segments.push_back(segment);
    }
    std::string out;
    for (const auto &segment : segments) { if (!out.empty()) out += '/'; out += segment; }
    return out;
}
struct Relationship { std::string type, target; };
using Relationships = std::unordered_map<std::string, Relationship>;
Relationships relationships(EpubZip &zip, const std::string &part)
{
    std::string xml;
    std::string file;
    if (part.empty()) file = "_rels/.rels";
    else file = directory(part) + "_rels/" + part.substr(directory(part).size()) + ".rels";
    Relationships result;
    if (!read_xml(zip, file, &xml, 1024 * 1024)) return result;
    size_t pos = 0; Tag tag;
    while (next_tag(xml, &pos, &tag)) {
        if (tag.name != "Relationship" || tag.end || attr(tag, "TargetMode") == "External") continue;
        const std::string target = resolve(part, attr(tag, "Target"));
        if (!target.empty()) result[attr(tag, "Id")] = {attr(tag, "Type"), target};
    }
    return result;
}
std::string part_for(const Relationships &rels, const char *type)
{
    const std::string suffix = std::string("/") + type;
    for (const auto &entry : rels) {
        const std::string &value = entry.second.type;
        if (value.size() >= suffix.size() && value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0)
            return entry.second.target;
    }
    return "";
}
bool enabled(const Tag &tag)
{
    const std::string value = attr(tag, "val");
    return value != "0" && value != "false" && value != "off";
}
struct Style {
    int heading = 0;
    int bold = -1, italic = -1;
    int size = 0;
    std::string parent;
    const char *alignment = nullptr;
};
using Styles = std::unordered_map<std::string, Style>;
constexpr char DEFAULT_RUN_STYLE[] = "<docDefaults>";
constexpr char DEFAULT_PARAGRAPH_STYLE[] = "<defaultParagraph>";

int font_size(const Tag &tag)
{
    const std::string value = attr(tag, "val");
    char *end = nullptr;
    const long size = std::strtol(value.c_str(), &end, 10);
    return end != value.c_str() && *end == '\0' && size > 0 && size <= 3276 ? size : 0;
}

const char *paragraph_alignment(const Tag &tag)
{
    const auto value = attr(tag, "val");
    if (value == "left" || value == "start") return "left";
    if (value == "center") return "center";
    if (value == "right" || value == "end") return "right";
    if (value == "both" || value == "distribute") return "justify";
    return nullptr;
}

Styles read_styles(EpubZip &zip, const std::string &part, std::string &language)
{
    Styles styles; std::string xml;
    if (part.empty() || !read_xml(zip, part, &xml, 1024 * 1024)) return styles;
    size_t pos = 0; Tag tag; std::string id;
    bool in_default_run = false;
    bool in_default_paragraph = false;
    while (next_tag(xml, &pos, &tag)) {
        if (in_default_run && !tag.end && tag.name == "lang")
            language = attr(tag, "val").substr(0, 32);
        if (tag.name == "style") {
            id = tag.end ? "" : attr(tag, "styleId");
            const auto is_default = attr(tag, "default");
            if (!id.empty() && attr(tag, "type") == "paragraph" &&
                (is_default == "1" || is_default == "true"))
                styles[DEFAULT_PARAGRAPH_STYLE].parent = id;
            continue;
        }
        if (tag.name == "rPrDefault") in_default_run = !tag.end && !tag.empty;
        if (tag.name == "pPrDefault") in_default_paragraph = !tag.end && !tag.empty;
        if (tag.name == "sz" && !tag.end && in_default_run) styles[DEFAULT_RUN_STYLE].size = font_size(tag);
        if (tag.name == "jc" && !tag.end && in_default_paragraph)
            styles[DEFAULT_RUN_STYLE].alignment = paragraph_alignment(tag);
        if (id.empty() || tag.end) continue;
        auto &style = styles[id];
        if (tag.name == "outlineLvl") {
            const int value = std::atoi(attr(tag, "val").c_str());
            style.heading = value >= 0 && value < 6 ? value + 1 : 0;
        }
        if (tag.name == "basedOn") style.parent = attr(tag, "val");
        if (tag.name == "b") style.bold = enabled(tag);
        if (tag.name == "i") style.italic = enabled(tag);
        if (tag.name == "sz") style.size = font_size(tag);
        if (tag.name == "jc") style.alignment = paragraph_alignment(tag);
        if (tag.name == "name") {
            const std::string name = attr(tag, "val");
            if (name.size() == 9 && name.compare(0, 8, "heading ") == 0 && name[8] >= '1' && name[8] <= '6')
                style.heading = name[8] - '0';
        }
    }
    return styles;
}
Style style_for(const Styles &styles, const std::string &id, int depth = 0)
{
    auto it = styles.find(id);
    if (depth > 8) return {};
    if (it == styles.end()) {
        Style fallback;
        std::string name = id;
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        if (name.size() == 8 && name.compare(0, 7, "heading") == 0 && name[7] >= '1' && name[7] <= '6')
            fallback.heading = name[7] - '0';
        return fallback;
    }
    Style result = style_for(styles, it->second.parent, depth + 1);
    if (it->second.heading) result.heading = it->second.heading;
    if (it->second.bold >= 0) result.bold = it->second.bold;
    if (it->second.italic >= 0) result.italic = it->second.italic;
    if (it->second.size > 0) result.size = it->second.size;
    if (it->second.alignment) result.alignment = it->second.alignment;
    return result;
}
struct Paragraph { std::string html, title; int heading = 0; };
// Word paragraphs/runs map to XHTML; rows and cells intentionally linearize.
template<class Read, class Emit>
bool paragraphs(Read read, const Relationships &rels, const Styles &styles,
                const std::string &notes_href, Emit emit, bool document)
{
    bool root_seen = false, ok = true;
    bool in_p = false, in_text = false, in_run = false, numbered = false, in_properties = false;
    int skip = 0, heading = 0, bold = -1, italic = -1, size = 0;
    const Style normal = style_for(styles, "Normal");
    const Style defaults = style_for(styles, DEFAULT_RUN_STYLE);
    const Style default_paragraph = style_for(styles, DEFAULT_PARAGRAPH_STYLE);
    const int base_size = default_paragraph.size > 0 ? default_paragraph.size :
                          normal.size > 0 ? normal.size : (defaults.size > 0 ? defaults.size : 22);
    const char *default_alignment = styles.count(DEFAULT_PARAGRAPH_STYLE)
        ? default_paragraph.alignment : normal.alignment;
    if (!default_alignment) default_alignment = defaults.alignment;
    const char *direct_alignment = nullptr;
    Style paragraph_style, run_style;
    std::string body;
    int64_t last_yield = esp_timer_get_time();
    size_t total = 0;
    std::vector<std::string> elements;
    auto flush = [&]() {
        if (body.empty()) return;
        if (numbered) body.insert(0, "&#8226; ");
        const std::string name = heading ? "h" + std::to_string(heading) : "p";
        const char *alignment = direct_alignment ? direct_alignment :
            paragraph_style.alignment ? paragraph_style.alignment : default_alignment;
        std::string html = "<" + name;
        if (alignment) html += std::string(" align=\"") + alignment + "\"";
        html += ">" + body + "</" + name + ">";
        total += html.size();
        if (total > HTML_LIMIT || !emit(Paragraph{std::move(html), heading ? text_of(body) : "", heading}))
            ok = false;
        body.clear();
    };
    auto styled_text = [&](const std::string &text) {
        const bool b = bold < 0 ? (run_style.bold < 0 ? paragraph_style.bold == 1 : run_style.bold == 1) : bold != 0;
        const bool i = italic < 0 ? (run_style.italic < 0 ? paragraph_style.italic == 1 : run_style.italic == 1) : italic != 0;
        const int half_points = size > 0 ? size : (run_style.size > 0 ? run_style.size : paragraph_style.size);
        const int font_scale = half_points > 0
            ? std::clamp((100 * half_points + base_size / 2) / base_size, 25, 300) : 0;
        const bool explicit_scale = font_scale > 0 && (font_scale != 100 || heading);
        if (explicit_scale) body += "<span data-reader-font-scale=\"" + std::to_string(font_scale) + "\">";
        if (b) body += "<strong>";
        if (i) body += "<em>";
        body += text;
        if (i) body += "</em>";
        if (b) body += "</strong>";
        if (explicit_scale) body += "</span>";
    };
    // Keep paragraph/run state across ZIP chunks. Only the text before an
    // unfinished tag and that tag itself need to survive the next read.
    std::string xml;
    const bool complete = read([&](const uint8_t *data, size_t length) {
        if (length) xml.append(reinterpret_cast<const char *>(data), length);
        size_t previous = 0, pos = 0;
        Tag tag;
        while (next_tag(xml, &pos, &tag)) {
            yield_due(&last_yield);
            if (document && elements.empty()) {
                if (root_seen || tag.end || tag.name != "document") return false;
                root_seen = true;
            }
            if (tag.end) {
                if (elements.empty() || elements.back() != tag.name) return false;
                elements.pop_back();
            } else if (!tag.empty) {
                if (elements.size() >= 256) return false;
                elements.push_back(tag.name);
            }
            if (in_text && !skip && tag.begin > previous) styled_text(xml.substr(previous, tag.begin - previous));
            previous = tag.after;
            if (tag.name == "del" || tag.name == "moveFrom" || tag.name == "Fallback") {
                if (tag.end) { if (skip) --skip; } else if (!tag.empty) ++skip;
                continue;
            }
            if (skip) continue;
            if (tag.name == "p") {
                if (tag.end) { flush(); in_p = false; }
                else {
                    flush(); in_p = !tag.empty; in_text = false; in_run = false;
                    numbered = false; heading = 0; paragraph_style = {}; body.clear();
                    direct_alignment = nullptr;
                    in_properties = false;
                }
            } else if (in_p) {
                if (tag.name == "t") in_text = !tag.end && !tag.empty;
                else if (tag.name == "pPr") in_properties = !tag.end && !tag.empty;
                else if (tag.name == "r") {
                    in_run = !tag.end && !tag.empty; bold = italic = -1; size = 0; run_style = {};
                } else if (!tag.end) {
                    if (tag.name == "pStyle") {
                        paragraph_style = style_for(styles, attr(tag, "val")); heading = paragraph_style.heading;
                    } else if (tag.name == "jc" && in_properties) direct_alignment = paragraph_alignment(tag);
                    else if (tag.name == "rStyle") run_style = style_for(styles, attr(tag, "val"));
                    else if (tag.name == "outlineLvl") {
                        int level = std::atoi(attr(tag, "val").c_str());
                        heading = level >= 0 && level < 6 ? level + 1 : 0;
                    } else if (tag.name == "b") { if (in_run) bold = enabled(tag); else paragraph_style.bold = enabled(tag); }
                    else if (tag.name == "i") { if (in_run) italic = enabled(tag); else paragraph_style.italic = enabled(tag); }
                    else if (tag.name == "sz") { if (in_run) size = font_size(tag); else paragraph_style.size = font_size(tag); }
                    else if (tag.name == "numPr") numbered = true;
                    else if (tag.name == "tab") body += " ";
                    else if (tag.name == "br" || tag.name == "cr") body += "<br/>";
                    else if (tag.name == "blip" || tag.name == "imagedata") {
                        auto image = rels.find(attr(tag, tag.name == "blip" ? "embed" : "id"));
                        if (image != rels.end()) {
                            // Absolute package href: existing HTML resolver strips leading slash.
                            body += "<img src=\"/" + escape(image->second.target) + "\"/>";
                        }
                    } else if (tag.name == "footnoteReference" || tag.name == "endnoteReference") {
                        const std::string kind = tag.name == "footnoteReference" ? "fn" : "en";
                        const std::string id = text_of(attr(tag, "id"));
                        body += "<a epub:type=\"noteref\" href=\"/" + escape(notes_href) + "#" + kind + escape(id) + "\">[" + escape(id) + "]</a>";
                    }
                }
            }
            if (!ok) return false;
            if (body.size() >= SECTION_TARGET) {
                flush();
                heading = 0;
                numbered = false;
                if (!ok) return false;
            }
        }
        xml.erase(0, previous);
        // A single w:t may contain the entire document. Consume complete
        // UTF-8 text here, preserving incomplete entities across ZIP chunks.
        if (in_text && xml.size() >= 16 * 1024) {
            size_t take = std::min(xml.size(), xml.find('<'));
            if (take == xml.size()) {
                while (take && (uint8_t(xml[take - 1]) & 0xc0) == 0x80) --take;
                if (take && uint8_t(xml[take - 1]) >= 0xc0) --take;
                const auto amp = xml.rfind('&', take);
                if (amp != std::string::npos && take - amp < 32 &&
                    xml.find(';', amp) >= take) take = amp;
            }
            if (take && !skip) styled_text(xml.substr(0, take));
            xml.erase(0, take);
            if (body.size() >= SECTION_TARGET / 2) {
                flush();
                heading = 0;
                numbered = false;
            }
        }
        return ok && xml.size() <= TOKEN_LIMIT;
    });
    return complete && ok && !in_p && elements.empty() && total > 0 && (!document || root_seen);
}
std::string notes(EpubZip &zip, const std::string &part, const char *element, const char *prefix,
                  const Styles &styles)
{
    std::string xml, result;
    if (part.empty() || !read_xml(zip, part, &xml, 2 * 1024 * 1024)) return result;
    const auto rels = relationships(zip, part);
    size_t pos = 0, start = 0; Tag tag; std::string id;
    while (next_tag(xml, &pos, &tag)) {
        if (tag.name != element) continue;
        if (!tag.end && !tag.empty) { id = text_of(attr(tag, "id")); start = tag.after; }
        else if (tag.end && !id.empty()) {
            if (id[0] != '-' && id != "0") {
                result += "<aside epub:type=\"footnote\" id=\"" + std::string(prefix) + escape(id) + "\">";
                paragraphs([&](auto feed) {
                    return feed(reinterpret_cast<const uint8_t *>(xml.data() + start), tag.begin - start);
                }, rels, styles, "", [&](Paragraph p) { result += p.html; return true; }, false);
                result += "</aside>";
            }
            id.clear();
        }
    }
    return result;
}
// File layout: consecutive XHTML sections, then their index, then a fixed
// footer. Publish only after all three have been written and closed.
using Sections = metadata_memory::Vector<DocxSection>;
struct Footer {
    uint64_t key;
    uint32_t offset, count;
};

bool write_index(FILE *file, const Sections &sections, uint64_t key)
{
    long offset = std::ftell(file);
    if (offset <= 0 || uint64_t(offset) > HTML_LIMIT) return false;
    for (const auto &part : sections) {
        const uint32_t fields[] = {part.bytes, uint32_t(part.depth), uint32_t(part.continuation),
                                   uint32_t(part.title.size())};
        if (std::fwrite(fields, sizeof(fields), 1, file) != 1 ||
            std::fwrite(part.title.data(), 1, fields[3], file) != fields[3]) return false;
    }
    Footer footer{key, uint32_t(offset), uint32_t(sections.size())};
    return std::fwrite(&footer, sizeof(footer), 1, file) == 1;
}

using File = std::unique_ptr<FILE, decltype(&std::fclose)>;
bool read_index(const std::string &path, uint64_t key, const std::string &base, Sections &out)
{
    File file(std::fopen(path.c_str(), "rb"), &std::fclose);
    Footer footer{};
    if (!file || std::fseek(file.get(), -long(sizeof(footer)), SEEK_END)) return false;
    const long end = std::ftell(file.get());
    if (end <= 0 || std::fread(&footer, sizeof(footer), 1, file.get()) != 1 ||
        footer.key != key || !footer.count || footer.offset > HTML_LIMIT || footer.offset >= uint32_t(end) ||
        !metadata_memory::Budget::reserve_allowed(footer.count, sizeof(DocxSection)) ||
        std::fseek(file.get(), footer.offset, SEEK_SET)) return false;
    Sections sections;
    metadata_memory::Budget budget;
    uint32_t offset = 0;
    for (uint32_t i = 0; i < footer.count; ++i) {
        uint32_t fields[4];
        if (std::fread(fields, sizeof(fields), 1, file.get()) != 1 ||
            !fields[0] || fields[0] > footer.offset - offset || fields[0] > 4 * TOKEN_LIMIT ||
            fields[1] > 5 || fields[2] > 1 || (!i && fields[2]) || fields[3] > TOKEN_LIMIT ||
            !budget.add(i, sizeof(DocxSection), {base.size()+48,fields[3]})) return false;
        DocxSection item;
        item.href = base + "docx-section-" + std::to_string(i) + ".html";
        item.title.resize(fields[3]);
        if (std::fread(item.title.data(), 1, fields[3], file.get()) != fields[3]) return false;
        item.offset = offset;
        item.bytes = fields[0];
        item.continuation = fields[2];
        item.depth = fields[1];
        sections.push_back(std::move(item));
        offset += fields[0];
    }
    if (offset != footer.offset || std::ftell(file.get()) != end) return false;
    out.swap(sections);
    return true;
}
} // namespace

bool DocxBook::open(const char *path)
{
    close();
    const int64_t began = esp_timer_get_time();
    if (!path || !zip_.open(path)) { error_ = "Could not open DOCX package"; return false; }
    const auto root = relationships(zip_, "");
    std::string part = part_for(root, "officeDocument");
    if (part.empty()) part = "word/document.xml";
    EpubZip::Entry info;
    if (!zip_.entry_info(part, &info) || info.uncompressed_size > XML_LIMIT) { error_ = "DOCX main document missing or too large"; return false; }
    const auto rels = relationships(zip_, part);
    const auto styles = read_styles(zip_, part_for(rels, "styles"), language);
    const std::string base = directory(part);
    notes_href_ = base + "docx-notes.html";
    std::string name(path);
    size_t slash = name.find_last_of("/\\"), dot = name.find_last_of('.');
    const size_t first = slash == std::string::npos ? 0 : slash + 1;
    title_ = name.substr(first, dot == std::string::npos || dot < first ? std::string::npos : dot - first);
    std::string metadata;
    const std::string core = part_for(root, "core-properties");
    if (!core.empty() && read_xml(zip_, core, &metadata, 64 * 1024)) {
        size_t pos = 0; Tag tag;
        while (next_tag(metadata, &pos, &tag)) if ((tag.name == "title" || tag.name == "language") && !tag.end && !tag.empty) {
            const size_t end = metadata.find('<', tag.after);
            const std::string value = text_of(metadata.substr(tag.after, end - tag.after));
            if (value.empty()) continue;
            if (tag.name == "language") language = value.substr(0, 32);
            else title_ = value;
        }
    }
    struct stat st{};
    const bool reusable = stat(path, &st) == 0;
    uint64_t hash = 14695981039346656037ULL;
    for (unsigned char c : name) hash = (hash ^ c) * 1099511628211ULL;
    char leaf[48];
    std::snprintf(leaf, sizeof(leaf), "/docx-%016llx.bin", (unsigned long long)hash);
    cache_ = std::string(app_paths::epub_cache_dir()) + leaf;
    for (uint64_t v : {uint64_t(1), uint64_t(st.st_size), uint64_t(st.st_mtime),
                       uint64_t(info.uncompressed_size), uint64_t(info.compressed_size)})
        hash = (hash ^ v) * 1099511628211ULL;
    const bool cached = reusable && read_index(cache_, hash, base, sections_);
    if (!cached) {
        app_paths::ensure_dir(app_paths::epub_cache_dir());
        const std::string temp = cache_ + ".tmp";
        File file(std::fopen(temp.c_str(), "wb"), &std::fclose);
        if (!file) { error_ = "Could not create DOCX cache on SD card"; return false; }
        metadata_memory::Budget budget;
        uint32_t offset = 0;
        unsigned paragraphs_in_part = 0;
        auto emit = [&](Paragraph p) {
            if (sections_.empty() || p.heading || paragraphs_in_part >= 512 ||
                sections_.back().bytes + p.html.size() > SECTION_TARGET) {
                const bool continuation = !sections_.empty() && !p.heading;
                const std::string &label = p.title.empty() && !continuation ? title_ : p.title;
                if (label.size() > TOKEN_LIMIT ||
                    !budget.add(sections_.size(), sizeof(DocxSection), {base.size()+48,label.size()})) {
                    error_ = "DOCX navigation exceeds metadata memory limit";
                    return false;
                }
                sections_.push_back({base + "docx-section-" + std::to_string(sections_.size()) + ".html",
                                     label, offset, 0, continuation, std::max(0, p.heading - 1)});
                paragraphs_in_part = 0;
            }
            if (std::fwrite(p.html.data(), 1, p.html.size(), file.get()) != p.html.size()) {
                error_ = "Could not write DOCX cache on SD card";
                return false;
            }
            offset += p.html.size();
            sections_.back().bytes += p.html.size();
            ++paragraphs_in_part;
            return true;
        };
        bool ok = paragraphs([&](const EpubZip::EntrySink &feed) {
            return zip_.stream_entry(part, XML_LIMIT, feed);
        }, rels, styles, notes_href_, emit, true);
        if (!ok && error_.empty()) error_ = "Could not parse DOCX main document";
        if (ok) ok = write_index(file.get(), sections_, hash);
        if (std::fclose(file.release())) ok = false;
        if (ok) {
            std::remove(cache_.c_str()); // FAT rename cannot replace an existing file.
            ok = std::rename(temp.c_str(), cache_.c_str()) == 0;
        }
        if (!ok) {
            std::remove(temp.c_str());
            metadata_memory::release(sections_);
            if (error_.empty()) error_ = "Could not save DOCX cache on SD card";
            return false;
        }
    }
    notes_html_ = notes(zip_, part_for(rels, "footnotes"), "footnote", "fn", styles) +
                  notes(zip_, part_for(rels, "endnotes"), "endnote", "en", styles);
    ESP_LOGI("DOCX", "opened sections=%u cached=%u xml=%u time=%lld ms",
             (unsigned)sections_.size(), unsigned(cached), unsigned(info.uncompressed_size),
             (long long)((esp_timer_get_time() - began) / 1000));
    return true;
}
void DocxBook::close()
{
    zip_.close(); title_.clear(); language.clear(); error_.clear();
    metadata_memory::release(sections_); std::string().swap(notes_html_); notes_href_.clear(); cache_.clear();
}
bool DocxBook::read_section(const std::string &href, std::string *out) const
{
    if (!out) return false;
    if (href == notes_href_) { *out = notes_html_; return !out->empty(); }
    for (const auto &section : sections_) if (section.href == href) {
        File file(std::fopen(cache_.c_str(), "rb"), &std::fclose);
        if (!file || std::fseek(file.get(), section.offset, SEEK_SET)) return false;
        out->resize(section.bytes);
        return std::fread(out->data(), 1, section.bytes, file.get()) == section.bytes;
    }
    return false;
}
bool DocxBook::read_prefix(const std::string &href, std::vector<uint8_t> *out, size_t size)
{ return zip_.read_entry_prefix(href, out, size); }
bool DocxBook::read_resource(const std::string &href, std::vector<uint8_t> *out, uint32_t size)
{ return zip_.read_entry_to_memory(href, out, size); }
bool DocxBook::extract_resource(const std::string &href, const std::string &path)
{ return zip_.extract_entry_to_file(href, path); }
