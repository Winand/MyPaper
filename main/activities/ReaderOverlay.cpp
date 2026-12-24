#include "ui/BottomTabBar.h"
#include "ui/UiIconData.h"
#include "esp_timer.h"
#include "activities/ReaderOverlay.h"
#include "activities/SettingActivity.h"
#include "deepseek/ReaderTranslation.h"
#include "ui/ListFocus.h"
#include "ui/BookshelfFontFit.h"

#include "reader_font.h"
#include "reader_style.h"
#include "ui/SystemFont.h"
#include "ui/FontSizeUnits.h"
#include "ui/UiLocale.h"
#include "ui/reader_background.h"
#include "ui/reader_book_cover.h"

#include <M5Unified.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>

namespace {

constexpr int refresh_modes[] = {4,3,2,5,1};
void label(const std::string &value,int x,int cy,int width,int preferred,int align=0)
{
    if (value.empty() || width<=0) return;
    int px=bottom_tab_bar::fit_label(value,preferred,width);
    const std::string shown=system_font::ellipsize(value,width,px);
    const int gap=width-system_font::measure(shown,px);
    system_font::draw_left_sized(M5.Display,shown,x+gap*align/2,
        system_font::centered_y(shown,cy,px),px,TFT_BLACK);
}

constexpr int PANEL_PAD = 28;
constexpr int STEP_BOX_W = 76;
constexpr int STEP_BOX_GAP = 10;
constexpr int VALUE_W = 100;
constexpr int MAX_FONT_PREVIEW_PX = 56;
constexpr int CHAPTER_INDEX_H = 52;
constexpr int LEFT_MARGIN = 6, RIGHT_MARGIN = 9;
constexpr const char *FONT_PREVIEW_CN = "同一个世界，同一个梦想";
constexpr const char *FONT_PREVIEW_EN = "One world, One dream";

const char *base_name(const char *path)
{
    if (!path || !path[0]) return ui_locale::text(ui_locale::TextId::DefaultFont);
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

void setting_text(int index, script_conversion::Mode script_mode, bool script_failed,
                  reader_writing_mode::Mode writing_mode, ReaderProfile profile,
                  std::string *name, std::string *value)
{
    ReaderStyle style = reader_style_get(profile);
    char buf[64] = {};
    switch (index) {
    case 0:
        *name = ui_locale::text(ui_locale::TextId::Font);
        *value = base_name(reader_font_path(profile));
        break;
    case 1:
        *name = ui_locale::text(ui_locale::TextId::FontSize);
        *value = font_size_units::format_points(style.font_size);
        break;
    case 2:
        *name = ui_locale::text(ui_locale::TextId::LetterSpacing);
        snprintf(buf, sizeof(buf), "%d", style.letter_spacing);
        *value = buf;
        break;
    case 3:
        *name = ui_locale::text(ui_locale::TextId::LineSpacing);
        snprintf(buf, sizeof(buf), "%d", style.line_spacing);
        *value = buf;
        break;
    case 4:
        *name = ui_locale::text(ui_locale::TextId::FirstLineIndent);
        snprintf(buf, sizeof(buf), "%d", style.first_line_indent);
        *value = buf;
        break;
    case 5:
        *name = ui_locale::text(ui_locale::TextId::ParagraphGap);
        snprintf(buf, sizeof(buf), "%.1f", style.paragraph_spacing * 0.1f);
        *value = buf;
        break;
    case LEFT_MARGIN:
    case RIGHT_MARGIN:
        *name = ui_locale::text(index == LEFT_MARGIN ? ui_locale::TextId::LeftMargin : ui_locale::TextId::RightMargin);
        *value = std::to_string(index == LEFT_MARGIN ? style.margin_left : style.margin_right);
        break;
    case 7:
        *name = ui_locale::text(ui_locale::TextId::Script);
        *value = script_failed ? ui_locale::text(ui_locale::TextId::DictionaryMissing)
                 : ui_locale::text(script_mode == script_conversion::Mode::Simplified
                     ? ui_locale::TextId::Simplified
                     : script_mode == script_conversion::Mode::Traditional
                         ? ui_locale::TextId::Traditional : ui_locale::TextId::Original);
        break;
    case 8:
        *name = ui_locale::text(ui_locale::TextId::WritingDirection);
        *value = ui_locale::text(writing_mode == reader_writing_mode::Mode::VerticalRl
            ? ui_locale::TextId::VerticalRightToLeft
            : writing_mode == reader_writing_mode::Mode::Horizontal
                ? ui_locale::TextId::Horizontal : ui_locale::TextId::Automatic);
        break;
    default:
        name->clear();
        value->clear();
        break;
    }
}

// Stable style IDs shared by drawing, input, and physical keys.
enum Option { Underline, Header, Background, Cover, Refresh, Images, FullRefresh, AutoPage, Animation, UnderlineColor, Translation, KeyRemap, UnderlineWidth };
constexpr int appearance[] = {Background, Cover, Underline, UnderlineColor, UnderlineWidth, Header, Images, KeyRemap};
constexpr int more_options[] = {Refresh, FullRefresh, AutoPage, Animation};

ui_locale::TextId key_action_label(ReaderKeyAction action)
{
    switch (action) {
    case ReaderKeyAction::PreviousPage: return ui_locale::TextId::KeyPrevPage;
    case ReaderKeyAction::NextPage: return ui_locale::TextId::KeyNextPage;
    case ReaderKeyAction::PreviousChapter: return ui_locale::TextId::KeyPrevChapter;
    case ReaderKeyAction::NextChapter: return ui_locale::TextId::KeyNextChapter;
    default: return ui_locale::TextId::None;
    }
}

constexpr ReaderKey remap_keys[] = {
    ReaderKey::VirtualLeft, ReaderKey::VirtualRight, ReaderKey::VolumeUp, ReaderKey::VolumeDown};
constexpr int REMAP_KEY_COUNT = sizeof(remap_keys) / sizeof(remap_keys[0]);
constexpr int KEY_ACTION_COUNT = 5;
constexpr ui_locale::TextId remap_key_names[] = {
    ui_locale::TextId::VirtualLeftKey, ui_locale::TextId::VirtualRightKey,
    ui_locale::TextId::KeyVolumeUp, ui_locale::TextId::KeyVolumeDown};
constexpr int layout_options[] = {0, 1, 3, 2, 5, 4, LEFT_MARGIN, RIGHT_MARGIN, 8, 7};

struct HeaderOption {
    ReaderHeaderPart part;
    ui_locale::TextId label;
};

constexpr HeaderOption header_options[] = {
    {ReaderHeaderPart::Time, ui_locale::TextId::ReaderHeaderTime},
    {ReaderHeaderPart::Title, ui_locale::TextId::ReaderHeaderTitle},
    {ReaderHeaderPart::Progress, ui_locale::TextId::Progress},
    {ReaderHeaderPart::Divider, ui_locale::TextId::ReaderHeaderDivider},
};
constexpr int HEADER_OPTION_COUNT = sizeof(header_options) / sizeof(header_options[0]);

void beauty_text(int index, ReaderProfile profile, std::string *name, std::string *value)
{
    ReaderStyle style = reader_style_get(profile);
    char buf[64] = {};
    switch (index) {
    case KeyRemap:
        *name = ui_locale::text(ui_locale::TextId::ReaderKeyRemap);
        value->clear();
        break;
    case UnderlineColor:
        *name = ui_locale::text(ui_locale::TextId::UnderlineColor);
        *value = ui_locale::text(style.underline_color == 1 ? ui_locale::TextId::UnderlineGray
                  : style.underline_color == 2 ? ui_locale::TextId::UnderlineLight : ui_locale::TextId::UnderlineDark);
        break;
    case Underline:
        *name = ui_locale::text(ui_locale::TextId::Underline);
        *value = ui_locale::text(style.underline_type == 1 ? ui_locale::TextId::Solid
                  : style.underline_type == 2 ? ui_locale::TextId::Dashed : ui_locale::TextId::None);
        break;
    case UnderlineWidth:
        *name = ui_locale::text(ui_locale::TextId::UnderlineWidth);
        snprintf(buf, sizeof(buf), "%dpx", style.underline_px());
        *value = buf;
        break;
    case 1:
        if (profile == ReaderProfile::Rss) {
            *name = ui_locale::text(ui_locale::TextId::HideHeader);
            *value = ui_locale::text(style.hide_header ? ui_locale::TextId::On : ui_locale::TextId::Off);
        } else {
            *name = ui_locale::text(ui_locale::TextId::ReaderHeaderStyle);
            value->clear();
        }
        break;
    case 2:
        *name = ui_locale::text(ui_locale::TextId::Background);
        *value = reader_background_enabled(profile)
                   ? base_name(reader_background_path(profile))
                   : ui_locale::text(ui_locale::TextId::Off);
        break;
    case 3:
        *name = ui_locale::text(ui_locale::TextId::BookCover);
        if (reader_book_cover_uses_book(profile)) {
            *value = ui_locale::text(ui_locale::TextId::CurrentBookCover);
        } else {
            *value = reader_book_cover_enabled(profile)
                         ? base_name(reader_book_cover_path(profile))
                         : ui_locale::text(ui_locale::TextId::Off);
        }
        break;
    case 4:
        *name = ui_locale::text(ui_locale::TextId::Refresh);
        *value = reader_style_refresh_mode_name(style.refresh_mode);
        break;
    case 5:
        *name = ui_locale::text(ui_locale::TextId::ShowImages);
        *value = ui_locale::text(style.show_images ? ui_locale::TextId::On : ui_locale::TextId::Off);
        break;
    case 6:
        *name = ui_locale::text(ui_locale::TextId::FullRefresh);
        snprintf(buf, sizeof(buf), "%d", style.full_refresh_pages);
        *value = buf;
        break;
    case 8:
        *name = ui_locale::text(ui_locale::TextId::PageAnimation);
        *value = ui_locale::text(reader_page_animation_mode(profile)==ReaderAnimationMode::Slow ?
            ui_locale::TextId::AnimationSlow : reader_page_animation_mode(profile)==ReaderAnimationMode::Fast ?
            ui_locale::TextId::AnimationFast : ui_locale::TextId::Off);
        break;
    case 7: {
        *name = ui_locale::text(ui_locale::TextId::AutoPage);
        const int seconds = reader_auto_page_seconds(profile);
        if (seconds == 0) *value = ui_locale::text(ui_locale::TextId::Off);
        else {
            snprintf(buf, sizeof(buf), "%d%s", seconds, ui_locale::text(ui_locale::TextId::SecondsShort));
            *value = buf;
        }
        break;
    }
    default:
        name->clear();
        value->clear();
        break;
    }
}

} // namespace

void ReaderOverlay::set_chapters(const ReaderOverlayChapters &chapters)
{
    m_chapters = chapters;
}

void ReaderOverlay::set_chapters_enabled(bool enabled)
{
    m_chapters_enabled = enabled;
    if (!m_chapters_enabled) m_tab = Tab::Settings;
}

void ReaderOverlay::set_book_path(const char *path)
{
    m_book_path = path ? path : "";
    m_script_mode = script_conversion::book_mode(m_book_path.c_str());
    m_writing_mode = reader_writing_mode::book_mode(m_book_path.c_str());
    m_script_load_failed = !script_conversion::prepare(m_script_mode);
    if (m_script_load_failed) m_script_mode = script_conversion::Mode::Original;
}

int ReaderOverlay::option_id(int index) const
{
    if (m_tab == Tab::Settings) return layout_options[index];
    if (m_tab == Tab::Beauty) return appearance[index];
    return index < 4 ? more_options[index] : Translation + index - 4;
}

bool ReaderOverlay::is_navigation_setting(int index) const
{
    const int id = option_id(index);
    if (m_tab == Tab::Settings) return id == 0;
    return id == Refresh || id >= Translation || id == Background || id == Cover ||
           id == KeyRemap || (id == Header && m_profile != ReaderProfile::Rss);
}

bool ReaderOverlay::cycles_on_tap(int index) const
{
    const int id = option_id(index);
    if (m_tab == Tab::Settings) return id == 7 || id == 8;
    if (m_tab == Tab::Beauty) return id == Underline || id == UnderlineColor || id == UnderlineWidth;
    return m_tab == Tab::More && id == Animation;
}

ReaderOverlay::Row ReaderOverlay::setting_row(const Geometry &g, int i) const
{
    const int n = active_setting_count();
    const int unit = std::min(46, g.body_h / 18);
    if (m_tab == Tab::More) {
        const int h = (g.body_h - 3 * unit) / n;
        return {g.body_y + i*h + (1 + (i>=2) + (i>=4))*unit, h};
    }
    const int top = i * g.body_h / n;
    return {g.body_y + top, (i+1) * g.body_h / n - top};
}

ReaderOverlay::Geometry ReaderOverlay::geometry() const
{
    int screen_w = M5.Display.width();
    int screen_h = M5.Display.height();
    Geometry g;
    g.x = 0;
    g.w = screen_w;
    g.y = screen_h * 18 / 100;
    g.h = screen_h - g.y;
    g.tab_h = bottom_tab_layout::height;
    g.body_y = g.y;
    g.tab_y = g.y + g.h - g.tab_h;
    g.body_h = g.tab_y - g.body_y;
    return g;
}

int ReaderOverlay::chapter_count() const
{
    return m_chapters.count ? std::max(0, m_chapters.count(m_chapters.context)) : 0;
}

int ReaderOverlay::chapter_depth(int index) const
{
    return m_chapters.depth ? std::max(0, m_chapters.depth(m_chapters.context, index)) : 0;
}

bool ReaderOverlay::has_children(int index) const
{
    return index + 1 < chapter_count() && chapter_depth(index + 1) > chapter_depth(index);
}

int ReaderOverlay::chapter_text_offset(int index) const
{
    const int indent = std::clamp(system_font::line_height() / 2, 16, 30);
    return list_focus::text_inset() + std::min(chapter_depth(index), 5) * indent +
           (m_tree_gutter ? 46 : 0);
}

void ReaderOverlay::rebuild_chapters(int focus, bool reveal)
{
    const int count = chapter_count();
    m_expanded.resize(count, 0);
    m_visible_chapters.clear();
    m_chapter_focus = 0;
    if (!count) return;
    focus = std::clamp(focus, 0, count - 1);
    if (reveal) {
        int depth = chapter_depth(focus);
        for (int i = focus - 1; i >= 0 && depth > 0; --i) {
            if (chapter_depth(i) < depth) {
                m_expanded[i] = 1;
                depth = chapter_depth(i);
            }
        }
    }
    m_tree_gutter = false;
    int collapsed = -1;
    for (int i = 0; i < count; ++i) {
        const int depth = chapter_depth(i);
        if (depth > 0) m_tree_gutter = true;
        if (collapsed >= 0 && depth > collapsed) continue;
        if (i == focus) m_chapter_focus = int(m_visible_chapters.size());
        m_visible_chapters.push_back(i);
        collapsed = m_expanded[i] ? -1 : depth;
    }
}

int ReaderOverlay::visible_chapter_rows() const
{
    Geometry g = geometry();
    return std::max(1, (g.body_h - CHAPTER_INDEX_H - PROGRESS_AREA_H) / std::max(66, system_font::line_height() + 12));
}

void ReaderOverlay::clamp_chapter_scroll()
{
    int count = int(m_visible_chapters.size());
    if (count <= 0) {
        m_chapter_focus = 0;
        m_chapter_scroll = 0;
        return;
    }
    int rows = visible_chapter_rows();
    m_chapter_focus = std::max(0, std::min(count - 1, m_chapter_focus));
    int max_scroll = std::max(0, count - rows);
    m_chapter_scroll = std::max(0, std::min(max_scroll, m_chapter_scroll));
    if (m_chapter_focus < m_chapter_scroll) m_chapter_scroll = m_chapter_focus;
    if (m_chapter_focus >= m_chapter_scroll + rows) {
        m_chapter_scroll = m_chapter_focus - rows + 1;
    }
}

ReaderOverlay::Tab ReaderOverlay::tab_at(int index) const
{
    return static_cast<Tab>(index + (m_chapters_enabled ? 0 : 1));
}

int ReaderOverlay::tab_index() const
{
    return static_cast<int>(m_tab) - (m_chapters_enabled ? 0 : 1);
}

void ReaderOverlay::activate_ai_setting()
{
    m_ai_save_failed = false;
    if (m_ai_focus == 2) {
        launch_reader_translation_display_picker();
        return;
    }
    if (m_ai_focus == 1) {
        launch_reader_translation_language_picker();
        return;
    }
    DeepSeekConfig config;
    deepseek_config_load(&config);
    const auto preferences = reader_translation::load_preferences();
    const auto *current = reader_translation::selected_model(preferences, config);
    launch_ai_model_picker(current ? current->ref : preferences.model, [this](DeepSeekModel ref) {
        DeepSeekConfig config;
        deepseek_config_load(&config);
        const auto *model = ai_find_model(config, ref);
        m_ai_save_failed = !model || !reader_translation::save_model(*model);
    });
}

void ReaderOverlay::select_tab(Tab tab)
{
    if (!m_chapters_enabled && tab == Tab::Chapters) tab = Tab::Settings;
    m_refresh_focus = -1;
    m_key_remap_visible = false;
    m_key_action_picker = -1;
    m_tab = tab;
    m_setting_focus = 0;
    m_repeat_dir = 0;
    m_dragging = false;
    if (m_tab != Tab::Chapters) return;
    const int count = chapter_count();
    const int current = m_chapters.current ? m_chapters.current(m_chapters.context) : 0;
    rebuild_chapters(m_pending_progress >= 0 && count > 1
        ? (m_pending_progress * (count - 1) + 50) / 100 : current, true);
    m_chapter_scroll = std::max(0, m_chapter_focus - visible_chapter_rows() / 2);
    clamp_chapter_scroll();
}

void ReaderOverlay::open(Tab tab)
{
    m_expanded.clear();
    m_visible_chapters.clear();
    m_header_style_visible = false;
    m_key_remap_visible = false;
    m_key_action_picker = -1;
    m_fonts_visible = false;
    if (!m_visible) m_pending_progress = -1;
    m_visible = true;
    select_tab(tab);
}

void ReaderOverlay::close()
{
    m_header_style_visible = false;
    m_key_remap_visible = false;
    m_key_action_picker = -1;
    reset_font_preview();
    m_fonts_visible = false;
    m_fonts.clear();
    m_visible = false;
    m_pending_progress = -1;
}

bool ReaderOverlay::commit_pending_seek()
{
    if (m_pending_progress < 0 || !m_chapters.seek) return false;
    const int percent = m_pending_progress;
    m_pending_progress = -1;
    return m_chapters.seek(m_chapters.context, percent);
}

void ReaderOverlay::adjust_setting(int delta)
{
    ReaderStyle style = reader_style_get(m_profile);
    const int id = option_id(m_setting_focus);
    if (m_tab == Tab::Settings) {
        if (id == 0) return;
        if (id == 7) {
            if (m_book_path.empty()) return;
            int next = (static_cast<int>(m_script_mode) + (delta < 0 ? 2 : 1)) % 3;
            auto mode = static_cast<script_conversion::Mode>(next);
            if (script_conversion::set_book_mode(m_book_path.c_str(), mode)) {
                m_script_mode = mode;
                m_script_load_failed = false;
                m_settings_dirty = true;
            } else {
                m_script_load_failed = true;
            }
            return;
        }
        if (id == 8) {
            if (m_book_path.empty()) return;
            const int next = (static_cast<int>(m_writing_mode) + (delta < 0 ? 2 : 1)) % 3;
            const auto mode = static_cast<reader_writing_mode::Mode>(next);
            if (reader_writing_mode::set_book_mode(m_book_path.c_str(), mode)) {
                m_writing_mode = mode;
                m_settings_dirty = true;
            }
            return;
        }
        switch (id) {
        case 1:
            style.font_size += delta * 2;
            break;
        case 2:
            style.letter_spacing += delta;
            break;
        case 3:
            style.line_spacing += delta * 2;
            break;
        case 4:
            style.first_line_indent += delta;
            break;
        case 5:
            style.paragraph_spacing += delta;
            break;
        case LEFT_MARGIN:
            style.margin_left += delta * 2;
            break;
        case RIGHT_MARGIN:
            style.margin_right += delta * 2;
            break;
        default:
            return;
        }
    } else if (m_tab == Tab::Beauty || m_tab == Tab::More) {
        switch (id) {
        case UnderlineColor:
            style.underline_color = (style.underline_color + delta + 3) % 3;
            break;
        case Underline:
            style.underline_type = reader_style_next_underline_type(style.underline_type, delta);
            break;
        case UnderlineWidth: {
            const int current = style.underline_px() - 1;
            style.underline_width = (current + delta + 3) % 3 + 1;
            break;
        }
        case 1:
            if (m_profile != ReaderProfile::Rss) return;
            style.hide_header = style.hide_header ? 0 : 1;
            break;
        case 2:
            return;
        case 3:
            return;
        case 4:
            style.refresh_mode = reader_style_next_refresh_mode(style.refresh_mode, delta);
            break;
        case 5:
            style.show_images = style.show_images ? 0 : 1;
            break;
        case 6:
            style.full_refresh_pages += delta * 5;
            break;
        case 7:
            reader_auto_page_set_seconds(reader_auto_page_seconds(m_profile) + delta * 5, m_profile);
            return; // Timing-only setting: no text repagination needed.
        case Animation: {
            const auto mode = reader_page_animation_mode(m_profile);
            const auto next = mode == ReaderAnimationMode::Off ? ReaderAnimationMode::Slow
                            : mode == ReaderAnimationMode::Slow ? ReaderAnimationMode::Fast
                            : ReaderAnimationMode::Off;
            reader_page_animation_set_mode(next, m_profile);
            return;
        }
        default:
            return;
        }
    } else {
        return;
    }
    reader_style_set(style, m_profile);
    reader_style_save(m_profile);
    m_settings_dirty = true;
}

int ReaderOverlay::active_setting_count() const
{
    if (m_tab == Tab::More) return 4 + ai_setting_count();
    return m_tab == Tab::Beauty ? BEAUTY_COUNT
        : SETTING_COUNT - (m_book_path.empty() ? 2 : 0);
}

void ReaderOverlay::move_setting_focus(int delta)
{
    m_setting_focus = std::max(0, std::min(active_setting_count() - 1, m_setting_focus + delta));
}

void ReaderOverlay::move_chapter_focus(int delta)
{
    int count = int(m_visible_chapters.size());
    if (count <= 0) return;
    m_chapter_focus = std::max(0, std::min(count - 1, m_chapter_focus + delta));
    clamp_chapter_scroll();
}

int ReaderOverlay::hit_setting(int x, int y, int *direction) const
{
    if (direction) *direction = 0;
    Geometry g = geometry();
    int inner_x = g.x + PANEL_PAD;
    int inner_w = g.w - PANEL_PAD * 2;
    if (y < g.body_y || y >= g.tab_y) return -1;
    int count = active_setting_count();
    int index = 0;
    for (; index < count; ++index) {
        auto row = setting_row(g, index);
        if (y >= row.y && y < row.y + row.h) break;
    }
    int cell_x = inner_x;
    int cell_w = inner_w;
    if (index < 0 || index >= count || x < cell_x || x >= cell_x + cell_w) return -1;
    const int id = option_id(index);
    if (direction && !is_navigation_setting(index)) {
        const int plus = cell_x + cell_w - STEP_BOX_W;
        const int minus = plus - STEP_BOX_GAP * 2 - VALUE_W - STEP_BOX_W;
        if (cycles_on_tap(index) || (m_tab == Tab::Beauty && (id == Images || id == Header)))
            *direction = 1;
        else if (x >= minus && x < minus + STEP_BOX_W) *direction = -1;
        else if (x >= plus) *direction = 1;
    }
    return index;
}

int ReaderOverlay::hit_chapter(int y) const
{
    Geometry g = geometry();
    int list_y = g.body_y + CHAPTER_INDEX_H;
    int list_h = std::max(1, g.body_h - CHAPTER_INDEX_H - PROGRESS_AREA_H);
    if (y < list_y || y >= list_y + list_h) return -1;
    int index = m_chapter_scroll + (y - list_y) * visible_chapter_rows() / list_h;
    return index >= 0 && index < int(m_visible_chapters.size()) ? index : -1;
}

int ReaderOverlay::hit_progress(int x, int y) const
{
    if (!m_chapters.seek) return -1;
    Geometry g = geometry();
    const int area_y = g.tab_y - PROGRESS_AREA_H;
    if (y < area_y + PROGRESS_TRACK_TOP || y >= g.tab_y) return -1;
    const int bar_x = g.x + PANEL_PAD + 24;
    const int bar_w = std::max(1, g.w - (PANEL_PAD + 24) * 2);
    return std::clamp((x - bar_x) * 100 / bar_w, 0, 100);
}

ReaderOverlay::Action ReaderOverlay::activate_setting()
{
    if (m_tab == Tab::Settings && m_setting_focus == 0) {
        open_fonts();
        return Action::None;
    }
    if (m_tab == Tab::Beauty && option_id(m_setting_focus) == Header &&
        m_profile != ReaderProfile::Rss) {
        open_header_style();
        return Action::None;
    }
    if (m_tab == Tab::Beauty && option_id(m_setting_focus) == Background) {
        return Action::OpenBackground;
    }
    if (m_tab == Tab::Beauty && option_id(m_setting_focus) == Cover) {
        return Action::OpenBookCover;
    }
    if (m_tab == Tab::Beauty && option_id(m_setting_focus) == KeyRemap) {
        open_key_remap();
        return Action::None;
    }
    if (m_tab == Tab::More && m_setting_focus == 0) {
        const int mode = reader_style_get(m_profile).refresh_mode;
        m_refresh_focus = 0;
        for (int i=0;i<5;++i) if (refresh_modes[i]==mode) m_refresh_focus=i;
        redraw();
        return Action::None;
    }
    if (m_tab == Tab::More && m_setting_focus >= 4) {
        m_ai_focus = m_setting_focus - 4;
        activate_ai_setting();
        return Action::None;
    }
    adjust_setting(1);
    redraw();
    return Action::None;
}

ReaderOverlay::Action ReaderOverlay::activate_chapter()
{
    if (!m_chapters.activate || m_chapter_focus >= int(m_visible_chapters.size())) return Action::None;
    if (m_chapters.activate(m_chapters.context, m_visible_chapters[m_chapter_focus])) {
        m_pending_progress = -1;
        m_visible = false;
        return Action::ChapterOpened;
    }
    return Action::None;
}

ReaderOverlay::Action ReaderOverlay::on_key(int key)
{
    if (!m_visible) return Action::None;
    if (m_refresh_focus >= 0) {
        if (key == APP_KEY_BACK || key == APP_KEY_EXTRA || key == APP_KEY_OK)
            finish_refresh_picker(key == APP_KEY_OK);
        else if (key == APP_KEY_UP || key == APP_KEY_DOWN) {
            m_refresh_focus=std::clamp(m_refresh_focus+(key==APP_KEY_UP?-1:1),0,4);
            redraw();
        }
        return Action::None;
    }
    if (m_header_style_visible) {
        if (key == APP_KEY_BACK || key == APP_KEY_EXTRA) return_from_header_style();
        else if (key == APP_KEY_UP || key == APP_KEY_DOWN) {
            m_header_focus = std::clamp(m_header_focus + (key == APP_KEY_UP ? -1 : 1),
                                        0, HEADER_OPTION_COUNT - 1);
            redraw();
        } else if (key == APP_KEY_OK) toggle_header_part();
        return Action::None;
    }
    if (m_fonts_visible) {
        if (key == APP_KEY_BACK || key == APP_KEY_EXTRA) return_from_fonts();
        else if (key == APP_KEY_UP || key == APP_KEY_DOWN) {
            move_font_focus(key == APP_KEY_UP ? -1 : 1);
            redraw();
        } else if (key == APP_KEY_OK) choose_font();
        return Action::None;
    }
    if (m_key_action_picker >= 0) {
        if (key == APP_KEY_BACK || key == APP_KEY_EXTRA) finish_key_action_picker(false);
        else if (key == APP_KEY_UP || key == APP_KEY_DOWN) {
            m_key_action_focus = std::clamp(m_key_action_focus + (key == APP_KEY_UP ? -1 : 1),
                                            0, KEY_ACTION_COUNT - 1);
            redraw();
        } else if (key == APP_KEY_OK) {
            finish_key_action_picker(true);
        }
        return Action::None;
    }
    if (m_key_remap_visible) {
        if (key == APP_KEY_BACK || key == APP_KEY_EXTRA) return_from_key_remap();
        else if (key == APP_KEY_UP || key == APP_KEY_DOWN) {
            m_key_remap_focus = std::clamp(m_key_remap_focus + (key == APP_KEY_UP ? -1 : 1),
                                           0, REMAP_KEY_COUNT - 1);
            redraw();
        } else if (key == APP_KEY_OK) {
            open_key_action_picker(m_key_remap_focus);
        }
        return Action::None;
    }
    if (key == APP_KEY_BACK) return Action::Close;
    if (key == APP_KEY_EXTRA) {
        select_tab(tab_at((tab_index() + 1) % tab_count()));
        redraw();
        return Action::None;
    }
    if (m_tab != Tab::Chapters) {
        if (key == APP_KEY_UP) move_setting_focus(-1);
        else if (key == APP_KEY_DOWN) move_setting_focus(1);
        else if (key == APP_KEY_OK) return activate_setting();
        else return Action::None;
    } else {
        if (key == APP_KEY_UP) move_chapter_focus(-1);
        else if (key == APP_KEY_DOWN) move_chapter_focus(1);
        else if (key == APP_KEY_OK) return activate_chapter();
        else return Action::None;
    }
    redraw();
    return Action::None;
}

ReaderOverlay::Action ReaderOverlay::on_touch(const TouchEvent &event)
{
    if (!m_visible) return Action::None;
    Geometry g = geometry();
    if (m_refresh_focus >= 0) {
        if (event.type == TouchEventType::Back) finish_refresh_picker(false);
        else if (event.type == TouchEventType::Tap) {
            int offset = event.y - g.body_y - CHAPTER_INDEX_H;
            int h = (g.body_h - CHAPTER_INDEX_H) / 5;
            if (offset >= 0 && offset < h*5) {
                m_refresh_focus=offset/h;
                finish_refresh_picker(true);
            } else finish_refresh_picker(false);
        }
        return Action::None;
    }
    if (m_header_style_visible) {
        if (event.type == TouchEventType::Back) return_from_header_style();
        else if (event.type == TouchEventType::Tap) {
            if (event.x < g.x || event.x >= g.x + g.w || event.y < g.y || event.y >= g.tab_y) {
                return_from_header_style();
            } else {
                const int offset = event.y - (g.body_y + CHAPTER_INDEX_H);
                const int row = offset >= 0 ? offset / header_style_row_height(g) : -1;
                if (row >= 0 && row < HEADER_OPTION_COUNT) {
                    m_header_focus = row;
                    toggle_header_part();
                }
            }
        }
        return Action::None;
    }
    if (m_fonts_visible) {
        if (event.type == TouchEventType::Back) return_from_fonts();
        else if (event.type == TouchEventType::SwipeUp || event.type == TouchEventType::SwipeDown) {
            move_font_focus((event.type == TouchEventType::SwipeUp ? 1 : -1) * font_rows());
            redraw();
        } else if (event.type == TouchEventType::Tap) {
            if (event.y >= g.tab_y && event.y < g.y + g.h &&
                event.x >= g.x + g.w / 2 && event.x < g.x + g.w) {
                choose_font();
            } else if (event.x < g.x || event.x >= g.x + g.w || event.y < g.y || event.y >= g.tab_y) {
                return_from_fonts();
            } else {
                const int top = g.body_y + CHAPTER_INDEX_H;
                const int row_h = std::max(72, system_font::line_height() + 24);
                const int row = (event.y - top) / row_h;
                if (event.y >= top && row < font_rows() && m_font_scroll + row < int(m_fonts.size())) {
                    m_font_focus = m_font_scroll + row;
                    prepare_font_preview();
                    move_font_focus(0);
                    redraw();
                }
            }
        }
        return Action::None;
    }
    if (m_key_action_picker >= 0) {
        if (event.type == TouchEventType::Back) {
            finish_key_action_picker(false);
        } else if (event.type == TouchEventType::Tap) {
            const int top = g.body_y + CHAPTER_INDEX_H;
            const int h = remap_picker_row_height(g, KEY_ACTION_COUNT);
            const int offset = event.y - top;
            if (event.x >= g.x && event.x < g.x + g.w &&
                offset >= 0 && offset < h * KEY_ACTION_COUNT) {
                m_key_action_focus = offset / h;
                finish_key_action_picker(true);
            } else {
                finish_key_action_picker(false);
            }
        }
        return Action::None;
    }
    if (m_key_remap_visible) {
        if (event.type == TouchEventType::Back) return_from_key_remap();
        else if (event.type == TouchEventType::Tap) {
            if (event.x < g.x || event.x >= g.x + g.w || event.y < g.y || event.y >= g.tab_y) {
                return_from_key_remap();
            } else {
                const int top = g.body_y + CHAPTER_INDEX_H;
                const int row_h = key_remap_row_height(g);
                const int row = event.y >= top ? (event.y - top) / row_h : -1;
                if (row >= 0 && row < REMAP_KEY_COUNT) {
                    m_key_remap_focus = row;
                    open_key_action_picker(row);
                }
            }
        }
        return Action::None;
    }
    if (event.type == TouchEventType::Back) return Action::Close;

    if (m_tab == Tab::Chapters && m_chapters.seek &&
        (event.type == TouchEventType::SwipeLeft || event.type == TouchEventType::SwipeRight) &&
        hit_progress(event.start_x, event.start_y) >= 0) {
        // A fast swipe can be dispatched before poll_contact claims the drag.
        const auto c = touch_input_contact();
        const bool same = c.start_x == event.start_x && c.start_y == event.start_y;
        if (same && c.down) {
            m_contact_id = c.sequence;
            m_dragging = true;
            touch_input_claim_contact();
            return Action::None;
        }
        m_pending_progress = hit_progress(same ? c.x : event.x, event.start_y);
        select_tab(Tab::Chapters);
        redraw();
        return Action::None;
    }
    if (event.type == TouchEventType::SwipeLeft || event.type == TouchEventType::SwipeRight) {
        const int next = tab_index() + (event.type == TouchEventType::SwipeLeft ? 1 : -1);
        if (next >= 0 && next < tab_count()) {
            select_tab(tab_at(next));
            redraw();
        }
        return Action::None;
    }
    if (event.type == TouchEventType::SwipeUp || event.type == TouchEventType::SwipeDown) {
        int delta = event.type == TouchEventType::SwipeUp ? 1 : -1;
        if (m_tab != Tab::Chapters) move_setting_focus(delta);
        else move_chapter_focus(delta * visible_chapter_rows());
        redraw();
        return Action::None;
    }
    if (event.type != TouchEventType::Tap) return Action::None;

    if (event.x < g.x || event.x >= g.x + g.w || event.y < g.y || event.y >= g.y + g.h) {
        return Action::Close;
    }
    if (event.y >= g.tab_y) {
        select_tab(tab_at(event.x * tab_count() / g.w));
        redraw();
        return Action::None;
    }
    if (event.y < g.body_y) return Action::None;

    if (m_tab != Tab::Chapters) {
        int direction = 0;
        const int i = hit_setting(event.x,event.y,&direction);
        if (i < 0) return Action::None;
        const int old = m_setting_focus;
        m_setting_focus = i;
        if (is_navigation_setting(i)) return activate_setting();
        else if (direction) adjust_setting(direction);
        if (old == i) redraw_row(i);
        else redraw();
        return Action::None;
    }

    if (event.y >= g.tab_y - PROGRESS_AREA_H && event.y < g.tab_y - PROGRESS_AREA_H + PROGRESS_TRACK_TOP &&
        chapter_count() && (event.x < g.w/3 || event.x > g.w*2/3)) {
        const int current = m_chapters.current ? m_chapters.current(m_chapters.context) : 0;
        const int next = current + (event.x < g.w/3 ? -1 : 1);
        if (next >= 0 && next < chapter_count()) {
            rebuild_chapters(next,true);
            return activate_chapter();
        }
        return Action::None;
    }
    const int percent = hit_progress(event.x, event.y);
    if (percent >= 0) {
        m_pending_progress = percent;
        const int count = chapter_count();
        if (count > 0) {
            rebuild_chapters((percent * (count - 1) + 50) / 100, true);
            clamp_chapter_scroll();
        }
        redraw();
        return Action::None;
    }
    int index = hit_chapter(event.y);
    if (index < 0) return Action::None;
    const int toc = m_visible_chapters[index];
    if (has_children(toc) && event.x < g.x + PANEL_PAD + chapter_text_offset(toc)) {
        m_expanded[toc] ^= 1;
        rebuild_chapters(toc, false);
        clamp_chapter_scroll();
        redraw();
        return Action::None;
    }
    m_chapter_focus = index;
    return activate_chapter();
}

int ReaderOverlay::header_style_row_height(const Geometry &g) const
{
    return std::clamp((g.body_h - CHAPTER_INDEX_H) / HEADER_OPTION_COUNT, 1,
                      std::max(72, system_font::line_height() + 24));
}

int ReaderOverlay::key_remap_row_height(const Geometry &g) const
{
    return remap_picker_row_height(g, REMAP_KEY_COUNT);
}

int ReaderOverlay::remap_picker_row_height(const Geometry &g, int count) const
{
    return std::clamp((g.body_h - CHAPTER_INDEX_H) / std::max(1, count), 56, 96);
}

void ReaderOverlay::open_key_remap()
{
    m_key_remap_visible = true;
    m_key_remap_focus = 0;
    redraw();
}

void ReaderOverlay::return_from_key_remap()
{
    m_key_remap_visible = false;
    redraw();
}

void ReaderOverlay::open_key_action_picker(int index)
{
    if (index < 0 || index >= REMAP_KEY_COUNT) return;
    const bool chapters = chapter_count() >= 2;
    m_key_action_picker = index;
    m_key_action_focus = static_cast<int>(reader_key_action(m_profile, remap_keys[index], chapters));
    redraw();
}

void ReaderOverlay::finish_key_action_picker(bool apply)
{
    if (m_key_action_picker < 0) return;
    if (apply)
        reader_key_action_set(m_profile, remap_keys[m_key_action_picker],
                              static_cast<ReaderKeyAction>(m_key_action_focus));
    m_key_action_picker = -1;
    redraw();
}

void ReaderOverlay::draw_key_action_picker(const Geometry &g)
{
    using ui_locale::TextId;
    using ui_locale::text;
    auto &display = M5.Display;
    const int px = system_font::pixel_size();
    const int left = g.x + PANEL_PAD;
    const int width = g.w - 2 * PANEL_PAD;
    const auto title = system_font::ellipsize(text(remap_key_names[m_key_action_picker]), width);
    system_font::draw_center(display, title, g.x + g.w / 2,
        system_font::centered_y(title, g.body_y + CHAPTER_INDEX_H / 2, px));

    const bool chapters = chapter_count() >= 2;
    const int current = static_cast<int>(reader_key_action(m_profile, remap_keys[m_key_action_picker], chapters));
    const int h = remap_picker_row_height(g, KEY_ACTION_COUNT);
    for (int i = 0; i < KEY_ACTION_COUNT; ++i) {
        const int y = g.body_y + CHAPTER_INDEX_H + i * h;
        display.drawFastHLine(left, y, width, 0xBDF7);
        list_focus::draw(display, left, y, h, i == m_key_action_focus);
        label(text(key_action_label(static_cast<ReaderKeyAction>(i))), left + 22, y + h / 2,
              width - 120, px);
        if (i == current) display.fillCircle(g.x + g.w - 54, y + h / 2, 7, TFT_BLACK);
    }
    label(text(TextId::ReaderFontReturn), g.x, g.tab_y + g.tab_h / 2, g.w, px, 1);
}

void ReaderOverlay::draw_key_remap(const Geometry &g)
{
    using ui_locale::TextId;
    using ui_locale::text;
    using namespace ui_icons;
    auto &display = M5.Display;
    const int left = g.x + PANEL_PAD;
    const int width = g.w - 2 * PANEL_PAD;
    const int cx = g.x + g.w / 2;
    const int px = system_font::pixel_size();
    const auto title = system_font::ellipsize(text(TextId::ReaderKeyRemap), width);
    system_font::draw_center(display, title, cx,
        system_font::centered_y(title, g.body_y + CHAPTER_INDEX_H / 2, px));

    const int row_h = key_remap_row_height(g);
    const int top = g.body_y + CHAPTER_INDEX_H;
    const int text_x = left + list_focus::text_inset();
    const int right = left + width - 36;
    for (int i = 0; i < REMAP_KEY_COUNT; ++i) {
        const int y = top + i * row_h;
        const int cy = y + row_h / 2;
        display.drawFastHLine(left, y, width, TFT_BLACK);
        list_focus::draw(display, left, y + 1, row_h - 1, i == m_key_remap_focus);
        label(text(remap_key_names[i]), text_x, cy, right - text_x, px);
        draw_icon_1bpp(display, chevron_right, left + width - 12, cy);
    }
    display.drawFastHLine(left, top + REMAP_KEY_COUNT * row_h, width, TFT_BLACK);
    display.drawFastHLine(left, g.tab_y, width, TFT_BLACK);
    const std::string back = text(TextId::ReaderFontReturn);
    system_font::draw_center(display, back, cx,
        system_font::centered_y(back, g.tab_y + g.tab_h / 2, px));
}

void ReaderOverlay::open_header_style()
{
    m_header_style_visible = true;
    m_header_save_failed = false;
    m_header_focus = 0;
    redraw();
}

void ReaderOverlay::return_from_header_style()
{
    m_header_style_visible = false;
    redraw();
}

void ReaderOverlay::toggle_header_part()
{
    auto style = reader_header_style_get();
    style.toggle(header_options[m_header_focus].part);
    m_header_save_failed = !reader_header_style_save(style);
    if (!m_header_save_failed) m_settings_dirty = true;
    redraw();
}

void ReaderOverlay::draw_header_style(const Geometry &g)
{
    using ui_locale::TextId;
    using ui_locale::text;
    auto &display = M5.Display;
    const int left = g.x + PANEL_PAD;
    const int width = g.w - 2 * PANEL_PAD;
    const int cx = g.x + g.w / 2;
    const int px = system_font::pixel_size();
    const auto title = system_font::ellipsize(text(m_header_save_failed ?
        TextId::ReaderHeaderSaveFailed : TextId::ReaderHeaderStyle), width);
    system_font::draw_center(display, title, cx,
        system_font::centered_y(title, g.body_y + CHAPTER_INDEX_H / 2, px));

    const auto style = reader_header_style_get();
    const int row_h = header_style_row_height(g);
    const int top = g.body_y + CHAPTER_INDEX_H;
    constexpr int switch_w = 56;
    constexpr int switch_h = 30;
    const int switch_x = left + width - switch_w - 12;
    for (int i = 0; i < HEADER_OPTION_COUNT; ++i) {
        const int y = top + i * row_h;
        const int center_y = y + row_h / 2;
        const int switch_y = center_y - switch_h / 2;
        const bool enabled = style.shows(header_options[i].part);
        display.drawFastHLine(left, y, width, TFT_BLACK);
        list_focus::draw(display, left, y + 1, row_h - 1, i == m_header_focus);
        const int label_x = left + list_focus::text_inset();
        const auto label = system_font::ellipsize(text(header_options[i].label), switch_x - label_x - 12);
        system_font::draw_left(display, label, label_x, system_font::centered_y(label, center_y, px));
        if (enabled) display.fillRoundRect(switch_x, switch_y, switch_w, switch_h, 15, TFT_BLACK);
        else display.drawRoundRect(switch_x, switch_y, switch_w, switch_h, 15, TFT_BLACK);
        display.fillCircle(switch_x + (enabled ? 40 : 16), center_y, 10,
                           enabled ? TFT_WHITE : TFT_BLACK);
    }
    display.drawFastHLine(left, g.tab_y, width, TFT_BLACK);
    const std::string back = text(TextId::ReaderFontReturn);
    system_font::draw_center(display, back, cx,
        system_font::centered_y(back, g.tab_y + g.tab_h / 2, px));
}

int ReaderOverlay::font_rows() const
{
    const auto g = geometry();
    return std::max(1, (g.body_h - CHAPTER_INDEX_H - font_preview_height()) /
        std::max(72, system_font::line_height() + 24));
}

void ReaderOverlay::move_font_focus(int delta)
{
    if (m_fonts.empty()) { m_font_focus = m_font_scroll = 0; return; }
    m_font_focus = std::clamp(m_font_focus + delta, 0, int(m_fonts.size()) - 1);
    prepare_font_preview();
    const int rows = font_rows();
    if (m_font_focus < m_font_scroll) m_font_scroll = m_font_focus;
    if (m_font_focus >= m_font_scroll + rows) m_font_scroll = m_font_focus - rows + 1;
    m_font_scroll = std::clamp(m_font_scroll, 0, std::max(0, int(m_fonts.size()) - rows));
}

void ReaderOverlay::open_fonts()
{
    reset_font_preview();
    m_fonts.clear();
    m_font_save_failed = false;
    m_font_focus = m_font_scroll = 0;
    DIR *dir = opendir("/sdcard/fonts");
    if (dir) {
        while (auto *entry = readdir(dir)) {
            const char *ext = strrchr(entry->d_name, '.');
            if (!ext || (strcasecmp(ext, ".ttf") && strcasecmp(ext, ".otf") && strcasecmp(ext, ".bin"))) continue;
            std::string path = std::string("/sdcard/fonts/") + entry->d_name;
            struct stat st = {};
            if (stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode)) m_fonts.push_back(std::move(path));
        }
        closedir(dir);
    }
    std::sort(m_fonts.begin(), m_fonts.end());
    const std::string current = reader_font_path(m_profile);
    auto found = std::find(m_fonts.begin(), m_fonts.end(), current);
    if (found == m_fonts.end()) found = std::find_if(m_fonts.begin(), m_fonts.end(),
        [&](const std::string &path) { return strcmp(base_name(path.c_str()), base_name(current.c_str())) == 0; });
    if (found != m_fonts.end()) m_font_focus = int(found - m_fonts.begin());
    prepare_font_preview();
    m_font_scroll = std::max(0, m_font_focus - font_rows() / 2);
    move_font_focus(0);
    m_fonts_visible = true;
    redraw();
}

void ReaderOverlay::return_from_fonts()
{
    reset_font_preview();
    m_fonts_visible = false;
    m_fonts.clear();
    m_tab = Tab::Settings;
    m_setting_focus = 0;
    redraw();
}

void ReaderOverlay::choose_font()
{
    if (m_fonts.empty()) return;
    const auto &path = m_fonts[m_font_focus];
    if (path != reader_font_path(m_profile)) {
        if (!reader_font_set(path.c_str(), m_profile)) {
            m_font_save_failed = true;
            redraw();
            return;
        }
        // The owner reloads the text renderer and repaginates when this overlay closes.
        m_settings_dirty = true;
    }
    return_from_fonts();
}

void ReaderOverlay::draw_fonts(const Geometry &g)
{
    prepare_font_preview();
    const int rows = font_rows();
    const int row_h = std::max(72, system_font::line_height() + 24);
    const int top = g.body_y + CHAPTER_INDEX_H;
    const int left = g.x + PANEL_PAD, width = g.w - PANEL_PAD * 2;
    const char *title = ui_locale::text(m_font_save_failed ? ui_locale::TextId::ReaderFontSaveFailed : ui_locale::TextId::Fonts);
    system_font::draw_center(M5.Display, title, g.x + g.w / 2,
        g.body_y + std::max(1, (CHAPTER_INDEX_H - system_font::line_height()) / 2));
    M5.Display.drawFastHLine(left, top, width, TFT_BLACK);
    if (m_fonts.empty()) {
        const auto hint = system_font::ellipsize(ui_locale::text(ui_locale::TextId::NoFontsHint), width - 24);
        system_font::draw_center(M5.Display, hint, g.x + g.w / 2, top + 32);
    }
    for (int row = 0; row < rows && m_font_scroll + row < int(m_fonts.size()); ++row) {
        const int index = m_font_scroll + row, y = top + row * row_h;
        list_focus::draw(M5.Display, left, y, row_h, index == m_font_focus);
        M5.Display.drawFastHLine(left, y + row_h - 1, width, TFT_BLACK);
        const auto name = system_font::ellipsize(base_name(m_fonts[index].c_str()), width - list_focus::text_inset() - 64);
        const int text_y = y + std::max(1, (row_h - system_font::line_height()) / 2);
        system_font::draw_left(M5.Display, name, left + list_focus::text_inset(), text_y);
        if (m_fonts[index] == reader_font_path(m_profile))
            system_font::draw_right(M5.Display, "*", left + width - 12, text_y);
    }
    draw_font_preview(g);
    M5.Display.drawFastHLine(g.x, g.tab_y, g.w, TFT_BLACK);
    M5.Display.drawFastVLine(g.x + g.w / 2, g.tab_y, g.tab_h, TFT_BLACK);
    system_font::draw_center(M5.Display, ui_locale::text(ui_locale::TextId::ReaderFontReturn), g.x + g.w / 4,
        g.tab_y + std::max(1, (g.tab_h - system_font::line_height()) / 2));
    system_font::draw_center(M5.Display, ui_locale::text(ui_locale::TextId::ReaderFontUse), g.x + g.w * 3 / 4,
        g.tab_y + std::max(1, (g.tab_h - system_font::line_height()) / 2));
}

void ReaderOverlay::reset_font_preview()
{
    m_font_preview.end();
    m_preview_path.clear();
    m_preview_size = 0;
    m_preview_ready = false;
}

void ReaderOverlay::prepare_font_preview()
{
    const std::string path = m_fonts.empty() ? reader_font_path(m_profile) : m_fonts[m_font_focus];
    const int size = std::min(reader_style_get(m_profile).font_size, MAX_FONT_PREVIEW_PX);
    if (path == m_preview_path && size == m_preview_size) return;
    m_preview_path = path;
    m_preview_size = size;
    ReaderTextStyle style;
    style.font_path = m_preview_path.c_str();
    style.font_size = size;
    style.line_spacing = 0;
    style.letter_spacing = 0;
    style.glyph_cache_limit = 96;
    style.advance_cache_limit = 96;
    style.glyph_pool_bytes = 64 * 1024;
    style.font_stream_windows = 4;
    m_preview_ready = m_font_preview.begin(style);
    if (m_preview_ready) m_preview_ready = m_font_preview.preparePage(
        std::string(FONT_PREVIEW_CN) + "\n" + FONT_PREVIEW_EN);
}

int ReaderOverlay::font_preview_height() const
{
    const int line = std::max(std::min(reader_style_get(m_profile).font_size, MAX_FONT_PREVIEW_PX) * 3 / 2,
        m_preview_ready ? m_font_preview.lineHeight() : 0);
    const auto g = geometry();
    const int maximum = std::max(0, g.body_h - CHAPTER_INDEX_H -
        std::max(72, system_font::line_height() + 24));
    return std::min(maximum, std::max(180, line * 2 + 48));
}

void ReaderOverlay::draw_font_preview(const Geometry &g)
{
    const int top = g.tab_y - font_preview_height();
    const int left = g.x + PANEL_PAD, width = g.w - PANEL_PAD * 2;
    if (g.tab_y - top <= 16) return;
    M5.Display.drawFastHLine(left, top, width, TFT_BLACK);
    if (!m_preview_ready) {
        system_font::draw_center(M5.Display, ui_locale::text(ui_locale::TextId::ReaderFontPreviewFailed),
            g.x + g.w / 2, top + 32);
        return;
    }
    int32_t clip_x, clip_y, clip_w, clip_h;
    M5.Display.getClipRect(&clip_x, &clip_y, &clip_w, &clip_h);
    M5.Display.setClipRect(left + 8, top + 8, width - 16, g.tab_y - top - 16);
    const int line_h = m_font_preview.lineHeight();
    int y = top + std::max(12, (g.tab_y - top - line_h * 2 - 16) / 2);
    for (const char *sample : {FONT_PREVIEW_CN, FONT_PREVIEW_EN}) {
        const int measured = m_font_preview.measureUtf8(sample);
        const int x = left + std::max(8, (width - measured) / 2);
        m_font_preview.drawUtf8Line(M5.Display, sample, x, y, TFT_BLACK);
        y += line_h + 16;
    }
    M5.Display.setClipRect(clip_x, clip_y, clip_w, clip_h);
}

void ReaderOverlay::poll_contact()
{
    if (!m_visible || m_refresh_focus>=0 || m_fonts_visible || m_header_style_visible ||
        m_key_remap_visible) return;
    const auto c = touch_input_contact();
    const auto g = geometry();
    if (!c.down) {
        if (m_dragging && m_tab == Tab::Chapters) {
            // The input queue may deliver the final move and release together.
            if (c.sequence == m_contact_id)
                m_pending_progress = hit_progress(c.x, c.start_y);
            select_tab(Tab::Chapters);
            redraw();
        }
        m_repeat_dir = 0;
        return;
    }
    const auto now = esp_timer_get_time();
    if (m_contact_id != c.sequence) {
        m_contact_id = c.sequence;
        m_repeat_at = now + 420000;
        m_repeat_dir = 0;
        m_dragging = false;
    }
    if (m_tab == Tab::Chapters) {
        if (hit_progress(c.start_x, c.start_y) < 0) return;
        if (!m_dragging && !c.gesture_claimed && std::abs(c.x-c.start_x)>10) {
            touch_input_claim_contact();
            m_dragging = true;
        }
        if (m_dragging) {
            const int p = hit_progress(c.x,c.start_y);
            if (p != m_pending_progress) {
                m_pending_progress = p;
                if (!M5.Display.displayBusy()) redraw();
            }
        }
        return;
    }
    if (now < m_repeat_at || c.max_move > 22 || M5.Display.displayBusy() ||
        (c.gesture_claimed && !m_repeat_dir)) return;
    int dir = 0;
    int i = hit_setting(c.start_x,c.start_y,&dir);
    if (i < 0 || !dir || cycles_on_tap(i) || !(m_tab == Tab::Settings ||
        (m_tab == Tab::More && (i == 1 || i == 2)))) return;
    if (!m_repeat_dir) touch_input_claim_contact();
    m_repeat_dir = dir;
    m_repeat_at = now + 220000;
    const int old = m_setting_focus;
    m_setting_focus = i;
    adjust_setting(dir);
    if (old == i) redraw_row(i);
    else redraw();
}

void ReaderOverlay::redraw_row(int i)
{
    auto &d = M5.Display;
    const auto g = geometry();
    const auto r = setting_row(g,i);
    d.startWrite();
    d.setEpdMode(epd_mode_t::epd_fast);
    d.fillRect(0,r.y+2,g.w,r.h-2,TFT_WHITE);
    std::string name,value;
    if (m_tab == Tab::Settings)
        setting_text(option_id(i),m_script_mode,m_script_load_failed,m_writing_mode,m_profile,&name,&value);
    else beauty_text(option_id(i),m_profile,&name,&value);
    draw_row(g,i,name,value);
    d.display();
    d.endWrite();
}

void ReaderOverlay::draw_settings(const Geometry &g)
{
    for (int i=0; i<active_setting_count(); ++i) {
        std::string name,value;
        setting_text(option_id(i),m_script_mode,m_script_load_failed,m_writing_mode,m_profile,&name,&value);
        draw_row(g,i,name,value);
    }
}

void ReaderOverlay::draw_chapters(const Geometry &g)
{
    int count = int(m_visible_chapters.size());
    clamp_chapter_scroll();
    int rows = visible_chapter_rows();
    int list_y = g.body_y + CHAPTER_INDEX_H;
    int list_h = std::max(1, g.body_h - CHAPTER_INDEX_H - PROGRESS_AREA_H);
    char position[40] = {};
    if (count > 0) snprintf(position, sizeof(position), "%s  %d / %d",
                            ui_locale::text(ui_locale::TextId::Chapter), m_visible_chapters[m_chapter_focus] + 1, chapter_count());
    else snprintf(position, sizeof(position), "%s", ui_locale::text(ui_locale::TextId::NoChapterDirectory));
    int index_text_y = g.body_y + std::max(1, (CHAPTER_INDEX_H - system_font::line_height()) / 2);
    system_font::draw_center(M5.Display, position, g.x + g.w / 2, index_text_y, TFT_BLACK);
    M5.Display.drawFastHLine(g.x + PANEL_PAD, list_y, g.w - PANEL_PAD * 2, TFT_BLACK);

    const int current = m_chapters.current ? m_chapters.current(m_chapters.context) : -1;
    for (int i = 0; count > 0 && i < rows; ++i) {
        const int row = m_chapter_scroll + i;
        if (row >= count) break;
        const int index = m_visible_chapters[row];
        int row_y0 = list_y + i * list_h / rows;
        int row_y1 = list_y + (i + 1) * list_h / rows;
        int row_h = row_y1 - row_y0;
        bool selected = index == current;
        constexpr uint16_t bg = TFT_WHITE;
        constexpr uint16_t fg = TFT_BLACK;
        M5.Display.fillRect(g.x + PANEL_PAD, row_y0 + 1, g.w - PANEL_PAD * 2, row_h - 1, bg);
        list_focus::draw(M5.Display, g.x + PANEL_PAD, row_y0, row_h, selected);
        if (row == m_chapter_focus && !selected)
            M5.Display.fillCircle(g.x + g.w - PANEL_PAD - 8, row_y0 + row_h / 2, 4, fg);
        if (i + 1 < rows && row + 1 < count) {
            M5.Display.drawFastHLine(g.x + PANEL_PAD, row_y1, g.w - PANEL_PAD * 2, TFT_BLACK);
        }
        std::string title = m_chapters.title ? m_chapters.title(m_chapters.context, index) : std::string();
        const int text_x = g.x + PANEL_PAD + chapter_text_offset(index);
        if (has_children(index)) {
            const int x = text_x - 24, y = row_y0 + row_h / 2;
            if (m_expanded[index])
                M5.Display.fillTriangle(x - 10, y - 6, x + 10, y - 6, x, y + 7, fg);
            else
                M5.Display.fillTriangle(x - 6, y - 10, x - 6, y + 10, x + 7, y, fg);
        }
        title = system_font::ellipsize(title, g.x + g.w - PANEL_PAD - 18 - text_x);
        int text_y = row_y0 + std::max(1, (row_h - system_font::line_height()) / 2);
        system_font::draw_left(M5.Display, title, text_x, text_y, fg);
    }

    const int progress_y = g.tab_y - PROGRESS_AREA_H;
    M5.Display.drawFastHLine(g.x + PANEL_PAD, progress_y,
                             g.w - PANEL_PAD * 2, TFT_BLACK);
    const int percent = m_pending_progress >= 0
        ? m_pending_progress
        : std::clamp(m_chapters.progress ? m_chapters.progress(m_chapters.context) : 0,
                     0, 100);
    char progress_label[32] = {};
    snprintf(progress_label, sizeof(progress_label), "%s  %d%%",
             ui_locale::text(ui_locale::TextId::Progress), percent);
    system_font::draw_center(M5.Display, progress_label, g.x + g.w / 2,
                             progress_y + 10, TFT_BLACK);
    const int bar_x = g.x + PANEL_PAD + 24;
    const int bar_w = std::max(1, g.w - (PANEL_PAD + 24) * 2);
    if (count) {
        label(ui_locale::text(ui_locale::TextId::ReaderTabPrev), PANEL_PAD, progress_y+30,g.w/4,28);
        label(ui_locale::text(ui_locale::TextId::ReaderTabNext), g.w-PANEL_PAD-g.w/4,progress_y+30,g.w/4,28,2);
    }
    const int bar_y = progress_y + 84;
    M5.Display.drawFastHLine(bar_x, bar_y, bar_w, TFT_DARKGRAY);
    M5.Display.drawFastHLine(bar_x, bar_y + 1, bar_w, TFT_DARKGRAY);
    const int filled = bar_w * percent / 100;
    if (filled > 0) {
        M5.Display.fillRect(bar_x, bar_y - 1, filled, 4, TFT_BLACK);
    }
    const int knob_x = bar_x + std::min(bar_w - 1, filled);
    M5.Display.fillCircle(knob_x, bar_y, 7, TFT_BLACK);
}

void ReaderOverlay::finish_refresh_picker(bool apply)
{
    if (apply) {
        auto style=reader_style_get(m_profile);
        style.refresh_mode=refresh_modes[m_refresh_focus];
        reader_style_set(style,m_profile);
        reader_style_save(m_profile);
        m_settings_dirty=true;
    }
    m_refresh_focus=-1;
    redraw();
}

void ReaderOverlay::draw_refresh_picker(const Geometry &g)
{
    const int h=(g.body_h-CHAPTER_INDEX_H)/5;
    const int px=system_font::pixel_size();
    const int current=reader_style_get(m_profile).refresh_mode;
    label(ui_locale::text(ui_locale::TextId::Refresh),0,g.y+CHAPTER_INDEX_H/2,g.w,px,1);
    for (int i=0;i<5;++i) {
        int y=g.body_y+CHAPTER_INDEX_H+i*h;
        M5.Display.drawFastHLine(PANEL_PAD,y,g.w-2*PANEL_PAD,0xBDF7);
        list_focus::draw(M5.Display,PANEL_PAD,y,h,i==m_refresh_focus);
        label(reader_style_refresh_mode_name(refresh_modes[i]),PANEL_PAD+22,y+h/2,g.w-120,px);
        if (refresh_modes[i]==current) M5.Display.fillCircle(g.w-54,y+h/2,7,TFT_BLACK);
    }
    label(ui_locale::text(ui_locale::TextId::ReaderFontReturn),0,g.tab_y+g.tab_h/2,g.w,px,1);
}

void ReaderOverlay::draw_more(const Geometry &g)
{
    using ui_locale::TextId;
    using ui_locale::text;
    const TextId groups[] = {TextId::ReaderTabScreen, TextId::ReaderTabTurning, TextId::ReaderTabTranslation};
    for (int i=0; i<3; ++i) {
        auto r = setting_row(g,i*2);
        const int h = std::min(46,g.body_h/18);
        if (i) M5.Display.drawFastHLine(PANEL_PAD,r.y-h,g.w-2*PANEL_PAD,0xBDF7);
        label(text(groups[i]),PANEL_PAD,r.y-h/2,g.w-2*PANEL_PAD,26);
    }
    for (int i=0;i<4;++i) {
        std::string name,value;
        beauty_text(option_id(i),m_profile,&name,&value);
        draw_row(g,i,name,value);
    }
    DeepSeekConfig config;
    deepseek_config_load(&config);
    const auto prefs = reader_translation::load_preferences();
    const auto *model = reader_translation::selected_model(prefs,config);
    const std::string model_name = model && ai_text_chat_available(config,*model)
        ? ai_model_label(config,model->ref) : text(TextId::NotConfigured);
    draw_row(g,4,text(TextId::AiTranslationModel),m_ai_save_failed ? text(TextId::ModelSaveFailed) : model_name);
    draw_row(g,5,text(TextId::AiTranslationLanguage),text(reader_translation::language_label(prefs.language)));
    if (ai_setting_count()==3)
        draw_row(g,6,text(TextId::AiTranslationDisplay),text(reader_translation::display_mode_label(prefs.display_mode)));
}

void ReaderOverlay::draw_beauty(const Geometry &g)
{
    for (int i=0;i<BEAUTY_COUNT;++i) {
        std::string name,value;
        beauty_text(option_id(i),m_profile,&name,&value);
        draw_row(g,i,name,value);
    }
}

void ReaderOverlay::draw_row(const Geometry &g,int i,const std::string &name,const std::string &value)
{
    using namespace ui_icons;
    auto &d=M5.Display;
    const auto r=setting_row(g,i);
    const int id=option_id(i), x=PANEL_PAD, w=g.w-2*x, end=x+w, cy=r.y+r.h/2;
    const bool layout=m_tab==Tab::Settings;
    const int px=std::min(system_font::pixel_size(),r.h-18);
    if ((layout && (i==2 || i==8)) || (m_tab==Tab::Beauty && (i==2 || i==5)))
        d.drawFastHLine(x,r.y,w,0xBDF7);
    list_focus::draw(d,x-18,r.y+4,r.h-8,i==m_setting_focus);
    static constexpr const IconBitmap1bpp *layout_icons[]={
        &reader_letters,&reader_size,&reader_lines,&reader_letters,&reader_paragraph,
        &reader_indent,&reader_paragraph,&reader_right,&reader_header,&reader_language};
    static_assert(sizeof(layout_icons)/sizeof(*layout_icons) == SETTING_COUNT);
    static constexpr const IconBitmap1bpp *more_icons[]={
        &sms_refresh,&reader_layers,&reader_clock,&reader_turn,&reader_model,&reader_language,&reader_header};
    const auto *symbol = layout ? layout_icons[i] : m_tab == Tab::More ? more_icons[i]
                       : id == Header ? &reader_header : id == Underline ? &reader_underline
                       : id == UnderlineColor ? &reader_ink : id == UnderlineWidth ? &reader_underline_width
                       : id == Cover ? &reader_turn
                       : id == KeyRemap ? &reader_keymap : &reader_picture;
    draw_icon_1bpp(d,*symbol,x+18,cy);
    const int left=x+55;
    if (cycles_on_tap(i)) {
        const int available = end - left - 20;
        const int name_w = system_font::measure(name,px);
        const int value_w = system_font::measure(value,px);
        const int split = name_w + value_w <= available ? name_w
            : available * name_w / (name_w + value_w);
        label(name,left,cy,split,px);
        label(value,left+split+20,cy,available-split,px,2);
    } else if (is_navigation_setting(i)) {
        int space=std::min(w/2,system_font::measure(name,px)+6);
        label(name,left,cy,space,px);
        const int value_width = end-36-left-space-8;
        const bool filename = m_tab == Tab::Beauty && (id == Cover || id == Background);
        label(filename ? system_font::ellipsize(value,value_width,px) : value,
              left+space+8,cy,value_width,px,2);
        draw_icon_1bpp(d,chevron_right,end-12,cy);
    } else if (!layout && (id==Header || id==Images)) {
        const auto style=reader_style_get(m_profile);
        const bool checked=id==Images?style.show_images:style.hide_header;
        label(name,left,cy,w-150,px);
        if(checked) d.fillRoundRect(end-72,cy-20,72,40,20,TFT_BLACK);
        else d.drawRoundRect(end-72,cy-20,72,40,20,TFT_BLACK);
        d.fillCircle(end-(checked?20:52),cy,14,checked?TFT_WHITE:TFT_BLACK);
    } else {
        const int minus=end-2*STEP_BOX_W-2*STEP_BOX_GAP-VALUE_W;
        label(name,left,cy,minus-left,px);
        label("-",minus,cy,STEP_BOX_W,40,1);
        label(value,minus+STEP_BOX_W+STEP_BOX_GAP,cy,VALUE_W,px,1);
        label("+",end-STEP_BOX_W,cy,STEP_BOX_W,40,1);
    }
}

void ReaderOverlay::draw_tabs(const Geometry &)
{
    using namespace ui_icons;
    using ui_locale::TextId;
    using TabItem = bottom_tab_bar::Tab<IconBitmap1bpp>;
    static constexpr TabItem books[] = {
        {TextId::ReaderTabContents,&reader_contents},{TextId::ReaderTabLayout,&reader_type},
        {TextId::ReaderTabAppearance,&reader_appearance},{TextId::ReaderTabMore,&reader_more}};
    static constexpr TabItem rss[] = {books[1],books[2],books[3]};
    if (m_chapters_enabled) bottom_tab_bar::draw(books,tab_index());
    else bottom_tab_bar::draw(rss,tab_index());
}

void ReaderOverlay::draw()
{
    if (!m_visible) return;
    Geometry g = geometry();
    M5.Display.fillRect(g.x, g.y, g.w, g.h, TFT_WHITE);
    if (m_refresh_focus >= 0) draw_refresh_picker(g);
    else if (m_header_style_visible) draw_header_style(g);
    else if (m_fonts_visible) draw_fonts(g);
    else if (m_key_action_picker >= 0) draw_key_action_picker(g);
    else if (m_key_remap_visible) draw_key_remap(g);
    else if (m_tab == Tab::Settings) draw_settings(g);
    else if (m_tab == Tab::Beauty) draw_beauty(g);
    else if (m_tab == Tab::More) draw_more(g);
    else draw_chapters(g);
    if (m_refresh_focus<0 && !m_header_style_visible && !m_fonts_visible && !m_key_remap_visible) draw_tabs(g);
    M5.Display.drawFastHLine(g.x, g.y, g.w, TFT_BLACK);
}

void ReaderOverlay::redraw()
{
    if (!m_visible) return;
    M5.Display.startWrite();
    M5.Display.setEpdMode(epd_mode_t::epd_text);
    draw();
    M5.Display.display();
    M5.Display.endWrite();
}
