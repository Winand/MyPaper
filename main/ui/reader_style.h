#pragma once

#include "ui/ReaderProfile.h"

#include <cstdint>

struct ReaderStyle {
    int font_size = 36;
    int line_spacing = 8;
    int margin_left = 20;
    int margin_right = 20;
    int margin_top = 5;
    int margin_bottom = 10;
    int refresh_mode = 2;           // epd_text
    int show_images = 1;
    int first_line_indent = 2;      // Full-width character cells.
    int paragraph_spacing = 0;      // Tenths of a line: 0..20 means 0.0..2.0 lines.
    int full_refresh_pages = 30;    // Force one quality refresh after this many non-quality page refreshes.
    int underline_type = 0;         // 0=None, 1=Solid, 2=Dashed.
    int hide_header = 0;            // RSS header and compatibility with older local reader profiles.
    int letter_spacing = 0;         // Extra pixels between adjacent characters.
    int underline_color = 0;        // 0=black, 1=dark gray, 2=light gray (DU4 levels 0, 5, 10).
    int underline_width = 1;        // 1..3 pixels.
    uint16_t underline_rgb565() const {
        return underline_color == 2 ? 0xAD55 : underline_color == 1 ? 0x52AA : 0;
    }
    int underline_px() const { return underline_width < 1 ? 1 : underline_width > 3 ? 3 : underline_width; }
    int underline_cache_key() const {
        return underline_type ? underline_type + 3 * underline_color + 9 * (underline_px() - 1) : 0;
    }
};

void reader_style_init();
ReaderStyle reader_style_get(ReaderProfile profile = ReaderProfile::Shared);
void reader_style_set(const ReaderStyle &style, ReaderProfile profile = ReaderProfile::Shared);
bool reader_style_save(ReaderProfile profile = ReaderProfile::Shared);
ReaderStyle reader_style_clamp(ReaderStyle style);
const char *reader_style_refresh_mode_name(int mode);
int reader_style_next_refresh_mode(int mode, int delta);
const char *reader_style_underline_name(int type);
int reader_style_next_underline_type(int type, int delta);
enum class ReaderHeaderPart : uint8_t { Time = 1, Title = 2, Progress = 4, Divider = 8 };

struct ReaderHeaderStyle {
    static constexpr uint8_t all_parts = 0x0f;
    uint8_t mask = all_parts;

    constexpr bool has_visible_parts() const { return mask != 0; }
    constexpr bool shows(ReaderHeaderPart part) const { return (mask & static_cast<uint8_t>(part)) != 0; }
    constexpr void toggle(ReaderHeaderPart part) { mask ^= static_cast<uint8_t>(part); }
};

// Local books share this preference. RSS keeps its own style_v9 setting.
ReaderHeaderStyle reader_header_style_get();
bool reader_header_style_save(ReaderHeaderStyle style);

// Separate NVS key preserves the existing style_v9 blob and RSS profile.
constexpr int READER_AUTO_PAGE_MAX_SECONDS = 300;
constexpr int reader_auto_page_clamp_seconds(int seconds)
{
    return (seconds < 0 ? 0 : seconds > READER_AUTO_PAGE_MAX_SECONDS
        ? READER_AUTO_PAGE_MAX_SECONDS : seconds) / 5 * 5;
}
int reader_auto_page_seconds(ReaderProfile profile = ReaderProfile::Shared);
bool reader_auto_page_set_seconds(int seconds, ReaderProfile profile = ReaderProfile::Shared);
bool reader_page_animation_enabled(ReaderProfile profile = ReaderProfile::Shared);
bool reader_page_animation_set_enabled(bool enabled, ReaderProfile profile = ReaderProfile::Shared);

// Remappable keys and actions in the reading page.
enum class ReaderKey : uint8_t {
    VirtualLeft = 0,
    VirtualRight = 1,
    VolumeUp = 2,
    VolumeDown = 3,
};
enum class ReaderKeyAction : uint8_t {
    PreviousPage = 0,
    NextPage = 1,
    PreviousChapter = 2,
    NextChapter = 3,
    None = 4, // Virtual keys: disabled in the reading page. Volume keys: global volume.
};
// Returns the user's override, or the historical default: previous/next
// chapter when chapters are available, otherwise previous/next page. Volume
// keys default to None (global volume control).
ReaderKeyAction reader_key_action(ReaderProfile profile, ReaderKey key, bool chapters_available);
bool reader_key_action_set(ReaderProfile profile, ReaderKey key, ReaderKeyAction action);
// NVS-compatible values: old boolean 1 becomes Fast.
enum class ReaderAnimationMode : unsigned char { Off=0, Fast=1, Slow=2 };
ReaderAnimationMode reader_page_animation_mode(ReaderProfile profile = ReaderProfile::Shared);
bool reader_page_animation_set_mode(ReaderAnimationMode mode, ReaderProfile profile = ReaderProfile::Shared);
