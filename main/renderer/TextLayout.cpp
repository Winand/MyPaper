#include "renderer/TextLayout.h"
#include "renderer/EnglishHyphenationTrie.h"

#include "renderer/RussianHyphenationTrie.h"
#include "renderer/hyphenation/de.h"
#include "renderer/hyphenation/es.h"
#include "renderer/hyphenation/fi.h"
#include "renderer/hyphenation/fr.h"
#include "renderer/hyphenation/it.h"
#include "renderer/hyphenation/pl.h"
#include "renderer/hyphenation/pt.h"
#include "renderer/hyphenation/sv.h"
#include "renderer/hyphenation/uk.h"

#include <algorithm>

namespace text_layout {
namespace {

struct Token {
    uint32_t codepoint = 0;
    size_t start = 0;
    size_t end = 0;
    int width = 0;
    int hyphen_width = -1;
};

static size_t next_utf8(const std::string &text, size_t pos, uint32_t *codepoint)
{
    if (codepoint) *codepoint = 0;
    if (pos >= text.size()) return pos;

    const uint8_t c0 = (uint8_t)text[pos++];
    if (c0 < 0x80) {
        if (codepoint) *codepoint = c0;
        return pos;
    }

    int continuation = 0;
    uint32_t cp = 0xFFFD;
    if ((c0 & 0xE0) == 0xC0) {
        continuation = 1;
        cp = c0 & 0x1F;
    } else if ((c0 & 0xF0) == 0xE0) {
        continuation = 2;
        cp = c0 & 0x0F;
    } else if ((c0 & 0xF8) == 0xF0) {
        continuation = 3;
        cp = c0 & 0x07;
    } else {
        if (codepoint) *codepoint = cp;
        return pos;
    }

    if (pos + (size_t)continuation > text.size()) {
        if (codepoint) *codepoint = 0xFFFD;
        return pos;
    }
    for (int i = 0; i < continuation; ++i) {
        uint8_t cx = (uint8_t)text[pos];
        if ((cx & 0xC0) != 0x80) {
            if (codepoint) *codepoint = 0xFFFD;
            return pos;
        }
        cp = (cp << 6) | (cx & 0x3F);
        ++pos;
    }
    if (codepoint) *codepoint = cp;
    return pos;
}

static bool ascii_space(uint32_t cp)
{
    return cp == ' ' || cp == '\t';
}

static bool line_is_cjk_dominant(const std::vector<Token> &tokens, size_t start, size_t end)
{
    int glyphs = 0;
    int cjk = 0;
    end = std::min(end, tokens.size());
    for (size_t i = start; i < end; ++i) {
        uint32_t cp = tokens[i].codepoint;
        if (cp == '\r' || cp == '\n') continue;
        ++glyphs;
        if (is_cjk_or_fullwidth(cp) || is_cjk_punctuation(cp)) ++cjk;
    }
    return glyphs > 1 && cjk * 2 >= glyphs;
}

} // namespace

bool is_cjk_or_fullwidth(uint32_t cp)
{
    return (cp >= 0x2E80 && cp <= 0xA4CF) ||
           (cp >= 0xAC00 && cp <= 0xD7AF) ||
           (cp >= 0xF900 && cp <= 0xFAFF) ||
           (cp >= 0xFE10 && cp <= 0xFE6F) ||
           (cp >= 0xFF00 && cp <= 0xFFEF) ||
           (cp >= 0x20000 && cp <= 0x3FFFF);
}

bool is_cjk_punctuation(uint32_t cp)
{
    return (cp >= 0x3000 && cp <= 0x303F) ||
           cp == 0x2014 || cp == 0x2018 || cp == 0x2019 ||
           cp == 0x201C || cp == 0x201D || cp == 0x2026;
}

bool prohibited_at_line_start(uint32_t cp)
{
    // Closing punctuation, separators, iteration marks and closing quotes.
    switch (cp) {
    case 0x0021: case 0x0025: case 0x0029: case 0x002C:
    case 0x002E: case 0x003A: case 0x003B: case 0x003F:
    case 0x005D: case 0x007D:
    case 0x00B7: case 0x00BB:
    case 0x2014: case 0x2019: case 0x201D: case 0x2025: case 0x2026:
    case 0x2030: case 0x2032: case 0x2033:
    case 0x3001: case 0x3002: case 0x3005:
    case 0x3009: case 0x300B: case 0x300D: case 0x300F:
    case 0x3011: case 0x3015: case 0x3017: case 0x3019:
    case 0x301B: case 0x301E: case 0x301F:
    case 0xFF01: case 0xFF05: case 0xFF09: case 0xFF0C:
    case 0xFF0E: case 0xFF1A: case 0xFF1B: case 0xFF1F:
    case 0xFF3D: case 0xFF5D:
        return true;
    default:
        return false;
    }
}

bool prohibited_at_line_end(uint32_t cp)
{
    // Opening brackets and opening quotation marks.
    switch (cp) {
    case 0x0028: case 0x005B: case 0x007B:
    case 0x00AB:
    case 0x2018: case 0x201C:
    case 0x3008: case 0x300A: case 0x300C: case 0x300E:
    case 0x3010: case 0x3014: case 0x3016: case 0x3018:
    case 0x301A: case 0x301D:
    case 0xFF08: case 0xFF3B: case 0xFF5B:
        return true;
    default:
        return false;
    }
}

namespace {

constexpr uint32_t SOFT_HYPHEN = 0x00AD;
constexpr int64_t INF_COST = INT64_MAX / 8;

struct BreakChoice {
    size_t end = 0;
    size_t next = 0;
    bool append_hyphen = false;
    bool valid = false;
};

static bool ascii_letter(uint32_t cp)
{
    return (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z');
}

struct TrieState {
    size_t address = 0;
    uint8_t stride = 1;
    size_t child_count = 0;
    const uint8_t *transitions = nullptr;
    const uint8_t *targets = nullptr;
    const uint8_t *levels = nullptr;
    size_t levels_length = 0;
    bool valid = false;
};

static TrieState decode_state(const HyphenationPatterns &patterns, size_t address)
{
    TrieState state;
    if (address >= patterns.size) return state;
    const uint8_t *base = patterns.data + address;
    const size_t remaining = patterns.size - address;
    size_t pos = 0;
    const uint8_t header = base[pos++];
    const bool has_levels = (header & 0x80u) != 0;
    uint8_t stride = static_cast<uint8_t>((header >> 5) & 0x03u);
    if (stride == 0) stride = 1;
    size_t child_count = header & 0x1Fu;
    if (child_count == 31u) {
        if (pos >= remaining) return TrieState();
        child_count = base[pos++];
    }

    const uint8_t *levels = nullptr;
    size_t levels_length = 0;
    if (has_levels) {
        if (pos + 1 >= remaining) return TrieState();
        const uint8_t high = base[pos++];
        const uint8_t low_and_length = base[pos++];
        const size_t offset = (static_cast<size_t>(high) << 4) |
                              (low_and_length >> 4);
        levels_length = low_and_length & 0x0Fu;
        if (offset < 4 || offset + levels_length > patterns.size) {
            return TrieState();
        }
        levels = patterns.data + offset - 4;
    }
    if (pos + child_count > remaining) return TrieState();
    const uint8_t *transitions = base + pos;
    pos += child_count;
    if (pos + child_count * stride > remaining) return TrieState();

    state.address = address;
    state.stride = stride;
    state.child_count = child_count;
    state.transitions = transitions;
    state.targets = base + pos;
    state.levels = levels;
    state.levels_length = levels_length;
    state.valid = true;
    return state;
}

static int32_t decode_delta(const uint8_t *data, uint8_t stride)
{
    if (stride == 1) return static_cast<int8_t>(data[0]);
    if (stride == 2) {
        return static_cast<int16_t>((static_cast<uint16_t>(data[0]) << 8) |
                                    static_cast<uint16_t>(data[1]));
    }
    const int32_t value = (static_cast<int32_t>(data[0]) << 16) |
                          (static_cast<int32_t>(data[1]) << 8) |
                          static_cast<int32_t>(data[2]);
    return value - (1 << 23);
}

static bool transition(const HyphenationPatterns &patterns, const TrieState &state, uint8_t letter,
                               TrieState *output)
{
    if (!state.valid || !output) return false;
    for (size_t index = 0; index < state.child_count; ++index) {
        if (state.transitions[index] != letter) continue;
        const int32_t delta = decode_delta(
            state.targets + index * state.stride, state.stride);
        const int64_t next = static_cast<int64_t>(state.address) + delta;
        if (next < 0 || static_cast<size_t>(next) >= patterns.size) return false;
        *output = decode_state(patterns, static_cast<size_t>(next));
        return output->valid;
    }
    return false;
}

static bool russian_letter(uint32_t cp)
{
    return (cp >= 0x0410 && cp <= 0x044f) || cp == U'衼' || cp == U'褢';
}

static bool western_letter(uint32_t cp)
{
    return ascii_letter(cp) || cp == 0x1e9e || (cp >= 0x00c0 && cp <= 0x024f && cp != 0xd7 && cp != 0xf7) ||
           (cp >= 0x0400 && cp <= 0x0481) || (cp >= 0x048a && cp <= 0x052f);
}

static uint32_t lowercase(uint32_t cp)
{
    if (cp == 0x1e9e) return 0xdf; // capital sharp S
    if (cp == 0x178) return 0xff;
    if ((cp >= 'A' && cp <= 'Z') || (cp >= 0xc0 && cp <= 0xde && cp != 0xd7) ||
        (cp >= 0x410 && cp <= 0x42f)) return cp + 32;
    if (cp >= 0x400 && cp <= 0x40f) return cp + 80;
    if ((cp >= 0x100 && cp <= 0x12f) || (cp >= 0x132 && cp <= 0x137) ||
        (cp >= 0x14a && cp <= 0x177)) return cp | 1;
    if ((cp >= 0x139 && cp <= 0x148) || (cp >= 0x179 && cp <= 0x17e)) return cp + (cp & 1);
    return cp == 0x490 ? 0x491 : cp;
}

static const HyphenationPatterns *dictionary(std::string_view language)
{
    struct Entry {
        const char *iso, *alias;
        const HyphenationPatterns *data;
    };
    static constexpr Entry entries[] = {
        {"en", "eng", &en_patterns}, {"ru", "rus", &ru_patterns},
        {"de", "deu", &de_patterns}, {"es", "spa", &es_patterns},
        {"fr", "fra", &fr_patterns}, {"fi", "fin", &fi_patterns},
        {"it", "ita", &it_patterns}, {"pt", "por", &pt_patterns},
        {"pl", "pol", &pl_patterns}, {"sv", "swe", &sv_patterns},
        {"uk", "ukr", &uk_patterns}, {"de", "ger", &de_patterns},
        {"fr", "fre", &fr_patterns},
    };
    char code[4] = {};
    size_t n = 0;
    for (char c : language) {
        if (c == '-' || c == '_' || c == '\0' || c == ' ') break;
        if (n == 3) return nullptr;
        code[n++] = static_cast<char>(lowercase(static_cast<unsigned char>(c)));
    }
    for (const auto &entry : entries)
        if (std::string_view(code) == entry.iso || std::string_view(code) == entry.alias)
            return entry.data;
    return nullptr;
}

// Patterns use UTF-8 byte distances. A boundary inside a multibyte
// character is never a legal break. All scratch storage is per word.
static void mark_pattern_hyphens(const std::vector<Token> &tokens, size_t start, size_t end,
                                 const HyphenationPatterns &patterns, std::vector<uint8_t> &break_flags)
{
    constexpr size_t MAX_WORD_CHARS = 70;
    const size_t length = end - start;
    const size_t minimum = &patterns == &en_patterns ? 3 : 2;
    if (length < 2 * minimum || length > MAX_WORD_CHARS) return;
    uint8_t word[2 * MAX_WORD_CHARS + 2] = {};
    uint8_t boundary_at[sizeof(word)] = {};
    uint8_t scores[MAX_WORD_CHARS + 2] = {};
    size_t augmented_length = 0;
    word[augmented_length++] = '.';
    for (size_t i = start; i < end; ++i) {
        const auto cp = lowercase(tokens[i].codepoint);
        boundary_at[augmented_length] = static_cast<uint8_t>(i - start + 1);
        if (cp < 128) {
            word[augmented_length++] = static_cast<uint8_t>(cp);
        } else if (cp < 0x800) {
            word[augmented_length++] = 0xc0 | (cp >> 6);
            word[augmented_length++] = 0x80 | (cp & 63);
        } else return;
    }
    word[augmented_length++] = '.';
    const TrieState root = decode_state(patterns, patterns.root_offset);
    if (!root.valid) return;

    for (size_t word_start = 0; word_start < augmented_length; ++word_start) {
        if (word_start && !boundary_at[word_start]) continue;
        TrieState state = root;
        for (size_t cursor = word_start; cursor < augmented_length; ++cursor) {
            TrieState next;
            if (!transition(patterns, state, word[cursor], &next)) break;
            state = next;
            if (!state.levels || state.levels_length == 0) continue;
            size_t offset = 0;
            for (size_t i = 0; i < state.levels_length; ++i) {
                const uint8_t packed = state.levels[i];
                offset += packed / 10;
                const size_t byte = word_start + offset;
                if (byte >= augmented_length || !boundary_at[byte]) continue;
                const size_t boundary = boundary_at[byte];
                scores[boundary] = std::max<uint8_t>(scores[boundary], packed % 10);
            }
        }
    }

    for (size_t split = minimum; split + minimum <= length; ++split) {
        if ((scores[split + 1] & 1u) != 0) break_flags[start + split] = 1;
    }
}

static void mark_word_hyphens(const std::vector<Token> &tokens, std::string_view language,
                              std::vector<uint8_t> &break_flags)
{
    const auto *selected = dictionary(language);
    const bool cyrillic = selected == &uk_patterns || selected == &ru_patterns;
    const auto *latin = selected && !cyrillic ? selected : &en_patterns;
    bool ukrainian = selected == &uk_patterns;
    if (!selected) {
        for (const auto &token : tokens) {
            const auto cp = lowercase(token.codepoint);
            if (cp == U'і' || cp == U'ї' || cp == U'є' || cp == U'ґ') {
                ukrainian = true;
                break;
            }
        }
    }
    size_t i = 0;
    while (i < tokens.size()) {
        const size_t start = i;
        bool is_latin = true, is_cyrillic = true, has_lower = false;
        while (i < tokens.size()) {
            const uint32_t cp = tokens[i].codepoint;
            if (!western_letter(cp) && cp != SOFT_HYPHEN && !(cp >= 0x0300 && cp <= 0x036f) &&
                !(cp >= '0' && cp <= '9') && cp != '_') break;
            const auto lower = lowercase(cp);
            is_latin &= ascii_letter(cp) || (latin != &en_patterns && lower >= 0xc0 && lower <= 0x024f);
            is_cyrillic &= russian_letter(cp) || lower == U'і' || lower == U'ї' ||
                           lower == U'є' || lower == U'ґ';
            has_lower |= lower == cp;
            ++i;
        }
        // Preserve explicit soft hyphens and leave mixed-script identifiers intact.
        if (i == start) ++i;
        else if (is_latin) mark_pattern_hyphens(tokens, start, i, *latin, break_flags);
        else if (is_cyrillic && has_lower)
            mark_pattern_hyphens(tokens, start, i, ukrainian ? uk_patterns : ru_patterns, break_flags);
    }
}

static size_t skip_spaces(const std::vector<Token> &tokens, size_t index)
{
    while (index < tokens.size() && ascii_space(tokens[index].codepoint)) ++index;
    return index;
}

static size_t trim_line_end(const std::vector<Token> &tokens, size_t start, size_t end)
{
    while (end > start && (ascii_space(tokens[end - 1].codepoint) ||
                           tokens[end - 1].codepoint == SOFT_HYPHEN)) {
        --end;
    }
    return end;
}

static size_t ascii_space_count(const std::vector<Token> &tokens, size_t start, size_t end)
{
    end = trim_line_end(tokens, start, end);
    size_t count = 0;
    for (size_t i = start; i < end; ++i) {
        if (ascii_space(tokens[i].codepoint)) ++count;
    }
    return count;
}

static int64_t western_line_cost(const std::vector<Token> &tokens,
                                 size_t start, size_t end,
                                 int width, int max_width, bool last_line)
{
    if (last_line) return 0;
    const int64_t remaining = std::max(0, max_width - width);
    const size_t spaces = ascii_space_count(tokens, start, end);
    if (spaces == 0) return remaining * remaining * 4;

    // The renderer permits each word space to grow by approximately one
    // natural space. Penalize candidates exceeding that capacity so the DP
    // will prefer a later Liang breakpoint instead of leaving a ragged edge
    // or creating telephone-pole-sized spaces.
    int64_t stretch_capacity = 0;
    for (size_t i = start; i < end; ++i) {
        if (ascii_space(tokens[i].codepoint)) {
            stretch_capacity += std::max(2, tokens[i].width);
        }
    }
    const int64_t distributed = remaining * remaining /
                                std::max<int64_t>(1, static_cast<int64_t>(spaces));
    if (remaining <= stretch_capacity) return distributed;
    const int64_t excess = remaining - stretch_capacity;
    return distributed + excess * excess * 8;
}

static bool boundary_allowed(const std::vector<Token> &tokens,
                             const std::vector<uint8_t> &word_hyphens,
                             size_t boundary, const Options &options,
                             bool *append_hyphen)
{
    if (append_hyphen) *append_hyphen = false;
    if (boundary == 0 || boundary > tokens.size()) return false;
    if (boundary == tokens.size()) return true;
    const uint32_t left = tokens[boundary - 1].codepoint;
    const uint32_t right = tokens[boundary].codepoint;
    if (ascii_space(left)) return true;
    if (left == SOFT_HYPHEN) {
        if (append_hyphen) *append_hyphen = true;
        return true;
    }
    if (left == '-' || left == 0x2010 || left == 0x2012 || left == 0x2013) return true;
    if (boundary < word_hyphens.size() && word_hyphens[boundary]) {
        if (append_hyphen) *append_hyphen = true;
        return true;
    }
    if ((is_cjk_or_fullwidth(left) || is_cjk_or_fullwidth(right) ||
         is_cjk_punctuation(left) || is_cjk_punctuation(right))) {
        return !options.apply_cjk_kinsoku ||
               (!prohibited_at_line_end(left) && !prohibited_at_line_start(right));
    }
    return false;
}

static int range_width(const std::vector<Token> &tokens, size_t start, size_t end,
                       bool append_hyphen, const Options &options,
                       MeasureCodepointFn measure, MeasureKerningFn measure_kerning,
                       void *context)
{
    end = trim_line_end(tokens, start, end);
    int width = 0;
    uint32_t previous = 0;
    for (size_t i = start; i < end; ++i) {
        const uint32_t cp = tokens[i].codepoint;
        if (cp == SOFT_HYPHEN) continue;
        if (previous != 0) {
            width += options.letter_spacing;
            if (measure_kerning) width += measure_kerning(context, previous, cp);
        }
        width += tokens[i].width;
        previous = cp;
    }
    if (append_hyphen) {
        if (previous != 0) {
            width += options.letter_spacing;
            if (measure_kerning) width += measure_kerning(context, previous, '-');
        }
        const int styled_width = end > start ? tokens[end - 1].hyphen_width : -1;
        width += styled_width >= 0 ? styled_width : (measure ? std::max(0, measure(context, '-')) : 0);
    }
    return width;
}

static std::string line_text(const std::string &text, const std::vector<Token> &tokens,
                             size_t start, size_t end, bool append_hyphen,
                             size_t *byte_start, size_t *byte_end)
{
    const size_t visible_end = trim_line_end(tokens, start, end);
    *byte_start = start < tokens.size() ? tokens[start].start : text.size();
    *byte_end = visible_end > start ? tokens[visible_end - 1].end : *byte_start;
    std::string out;
    if (*byte_end > *byte_start) out = text.substr(*byte_start, *byte_end - *byte_start);
    for (size_t pos = 0; (pos = out.find("\xC2\xAD", pos)) != std::string::npos;) {
        out.erase(pos, 2);
    }
    if (append_hyphen) out.push_back('-');
    return out;
}

static bool western_dominant(const std::vector<Token> &tokens)
{
    size_t western = 0;
    size_t cjk = 0;
    for (const auto &token : tokens) {
        if (western_letter(token.codepoint)) ++western;
        else if (is_cjk_or_fullwidth(token.codepoint)) ++cjk;
    }
    return western >= 4 && western > cjk;
}

static BreakChoice farthest_fitting(const std::vector<Token> &tokens,
                                    const std::vector<uint8_t> &word_hyphens,
                                    size_t start, int available, const Options &options,
                                    MeasureCodepointFn measure, MeasureKerningFn kerning,
                                    void *context)
{
    BreakChoice best;
    for (size_t end = start + 1; end <= tokens.size(); ++end) {
        bool append_hyphen = false;
        if (!boundary_allowed(tokens, word_hyphens, end, options, &append_hyphen)) continue;
        const int width = range_width(tokens, start, end, append_hyphen, options, measure, kerning, context);
        if (width <= available) {
            best = {end, skip_spaces(tokens, end), append_hyphen, true};
        } else if (best.valid) {
            break;
        }
    }
    if (best.valid) return best;

    // An unbreakable URL/identifier or a glyph wider than the viewport must
    // still make progress.  Split at the largest visible codepoint boundary.
    size_t end = start;
    for (size_t candidate = start + 1; candidate <= tokens.size(); ++candidate) {
        int width = range_width(tokens, start, candidate, false, options, measure, kerning, context);
        if (width > available && end > start) break;
        end = candidate;
        if (width > available) break;
    }
    return {end, end, false, true};
}

static void optimize_western_choices(const std::vector<Token> &tokens,
                                     const std::vector<uint8_t> &word_hyphens,
                                     int max_width, const Options &options,
                                     MeasureCodepointFn measure, MeasureKerningFn kerning,
                                     void *context, std::vector<BreakChoice> &choices,
                                     std::vector<int64_t> &costs)
{
    const size_t count = tokens.size();
    choices.assign(count + 1, BreakChoice());
    costs.assign(count + 1, INF_COST);
    costs[count] = 0;

    // Only positions reached after a legal break can become a line start.
    // Solving the dynamic program for every character in every word makes a
    // long TXT paragraph needlessly expensive on the reader's CPU.
    std::vector<uint8_t> legal_starts(count + 1, 0);
    legal_starts[0] = 1;
    for (size_t boundary = 1; boundary <= count; ++boundary) {
        bool append_hyphen = false;
        if (boundary_allowed(tokens, word_hyphens, boundary, options, &append_hyphen)) {
            legal_starts[skip_spaces(tokens, boundary)] = 1;
        }
    }

    const int64_t hyphen_penalty =
        std::max<int64_t>(1, static_cast<int64_t>(max_width) * max_width / 48);
    for (size_t reverse = count; reverse-- > 0;) {
        const size_t start = reverse;
        if (!legal_starts[start] || ascii_space(tokens[start].codepoint)) continue;
        for (size_t end = start + 1; end <= count; ++end) {
            bool append_hyphen = false;
            if (!boundary_allowed(tokens, word_hyphens, end, options, &append_hyphen)) continue;
            const int width = range_width(tokens, start, end, append_hyphen, options, measure, kerning, context);
            if (width > max_width) {
                if (choices[start].valid) break;
                continue;
            }
            const size_t next = skip_spaces(tokens, end);
            if (costs[next] == INF_COST) continue;
            const int64_t line_cost = western_line_cost(
                tokens, start, end, width, max_width, next == count);
            // Automatic/soft hyphenation is a fallback for an otherwise loose
            // line, not a mechanism for filling every line to its last pixel.
            const int64_t total = line_cost + costs[next] +
                                  (append_hyphen ? hyphen_penalty : 0);
            if (!choices[start].valid || total <= costs[start]) {
                costs[start] = total;
                choices[start] = {end, next, append_hyphen, true};
            }
        }
        if (!choices[start].valid) {
            choices[start] = farthest_fitting(tokens, word_hyphens, start, max_width,
                                              options, measure, kerning, context);
            costs[start] = costs[choices[start].next] == INF_COST ? 0 : costs[choices[start].next];
        }
    }
}

} // namespace

std::vector<Line> break_utf8(const std::string &text,
                             const Options &options,
                             MeasureCodepointFn measure,
                             void *measure_context,
                             MeasureKerningFn measure_kerning,
                             MeasureCodepointAtFn measure_at)
{
    std::vector<Line> result;
    if (text.empty()) {
        Line empty;
        empty.paragraph_last = true;
        result.push_back(empty);
        return result;
    }

    const int max_width = std::max(1, options.max_width);
    size_t segment_start = 0;
    bool first_output_line = true;
    while (segment_start < text.size()) {
        size_t segment_end = segment_start;
        size_t next_segment = text.size();
        bool hard_break = false;
        while (segment_end < text.size()) {
            uint32_t cp = 0;
            const size_t next = next_utf8(text, segment_end, &cp);
            if (cp == '\r' || cp == '\n') {
                hard_break = true;
                next_segment = next;
                if (cp == '\r' && next_segment < text.size() && text[next_segment] == '\n') ++next_segment;
                break;
            }
            segment_end = next;
        }

        std::vector<Token> tokens;
        tokens.reserve((segment_end - segment_start) / 2 + 1);
        for (size_t pos = segment_start; pos < segment_end;) {
            Token token;
            token.start = pos;
            token.end = next_utf8(text, pos, &token.codepoint);
            token.width = token.codepoint == SOFT_HYPHEN
                        ? 0
                        : (measure_at ? std::max(0, measure_at(measure_context, token.codepoint, pos))
                           : (measure ? std::max(0, measure(measure_context, token.codepoint)) : 0));
            tokens.push_back(token);
            pos = token.end;
        }

        if (tokens.empty()) {
            Line empty;
            empty.byte_start = segment_start;
            empty.byte_end = segment_start;
            empty.hard_break = hard_break;
            empty.x_offset = first_output_line ? std::max(0, options.first_line_indent) : 0;
            result.push_back(std::move(empty));
            first_output_line = false;
        } else {
            std::vector<uint8_t> word_hyphens(tokens.size() + 1, 0);
            if (options.hyphenate_words) mark_word_hyphens(tokens, options.language, word_hyphens);
            if (measure_at) {
                for (size_t i = 0; i < tokens.size(); ++i) {
                    if (word_hyphens[i + 1] || tokens[i].codepoint == SOFT_HYPHEN)
                        tokens[i].hyphen_width = std::max(0, measure_at(measure_context, '-', tokens[i].start));
                }
            }
            const bool optimize = options.optimize_western_lines && western_dominant(tokens);
            std::vector<BreakChoice> choices;
            std::vector<int64_t> costs;
            if (optimize) {
                optimize_western_choices(tokens, word_hyphens, max_width, options,
                                         measure, measure_kerning, measure_context, choices, costs);
            }

            size_t start = skip_spaces(tokens, 0);
            while (start < tokens.size()) {
                const int indent = first_output_line
                                 ? std::max(0, std::min(options.first_line_indent, max_width - 1)) : 0;
                const int available = std::max(1, max_width - indent);
                BreakChoice choice;
                if (optimize && !first_output_line && start < choices.size()) choice = choices[start];
                if (optimize && first_output_line) {
                    int64_t best_cost = INF_COST;
                    for (size_t end = start + 1; end <= tokens.size(); ++end) {
                        bool append_hyphen = false;
                        if (!boundary_allowed(tokens, word_hyphens, end, options, &append_hyphen)) continue;
                        const int width = range_width(tokens, start, end, append_hyphen, options,
                                                      measure, measure_kerning, measure_context);
                        if (width > available) {
                            if (choice.valid) break;
                            continue;
                        }
                        const size_t next = skip_spaces(tokens, end);
                        if (next >= costs.size() || costs[next] == INF_COST) continue;
                        const int64_t line_cost = western_line_cost(
                            tokens, start, end, width, available, next == tokens.size());
                        const int64_t total = line_cost + costs[next] +
                                              (append_hyphen
                                                   ? std::max<int64_t>(1,
                                                         static_cast<int64_t>(max_width) * max_width / 48)
                                                   : 0);
                        if (!choice.valid || total <= best_cost) {
                            best_cost = total;
                            choice = {end, next, append_hyphen, true};
                        }
                    }
                }
                if (!choice.valid) {
                    choice = farthest_fitting(tokens, word_hyphens, start, available,
                                              options, measure, measure_kerning, measure_context);
                }

                Line line;
                line.text = line_text(text, tokens, start, choice.end, choice.append_hyphen,
                                      &line.byte_start, &line.byte_end);
                line.x_offset = indent;
                line.hard_break = hard_break && choice.next >= tokens.size();
                const size_t visible_end = trim_line_end(tokens, start, choice.end);
                line.justify = choice.next < tokens.size() &&
                               (line_is_cjk_dominant(tokens, start, visible_end) ||
                                ascii_space_count(tokens, start, visible_end) > 0);
                result.push_back(std::move(line));
                first_output_line = false;
                if (choice.next <= start) choice.next = start + 1;
                start = skip_spaces(tokens, choice.next);
            }
        }

        if (!hard_break) break;
        segment_start = next_segment;
        if (segment_start == text.size()) {
            Line empty;
            empty.byte_start = segment_start;
            empty.byte_end = segment_start;
            empty.hard_break = true;
            result.push_back(std::move(empty));
        }
    }

    if (result.empty()) result.push_back(Line());
    for (auto &line : result) line.paragraph_last = false;
    result.back().paragraph_last = true;
    return result;
}

} // namespace text_layout
