#pragma once

#include "activities/Activity.h"
#include "ui/ReaderProfile.h"

#include <string>
#include "memory/MetadataAllocator.h"
#include <vector>
#include "renderer/TextRenderer.h"
#include "ui/script_conversion.h"
#include "ui/reader_writing_mode.h"

struct ReaderOverlayChapters {
    void *context = nullptr;
    int (*count)(void *context) = nullptr;
    int (*current)(void *context) = nullptr;
    std::string (*title)(void *context, int index) = nullptr;
    int (*depth)(void *context, int index) = nullptr;
    bool (*activate)(void *context, int index) = nullptr;
    int (*progress)(void *context) = nullptr;                  // 0..100 percent.
    bool (*seek)(void *context, int percent) = nullptr;
};

class ReaderOverlay {
public:
    enum class Tab {
        Chapters,
        Settings,
        Beauty,
        More,
    };

    enum class Action {
        None,
        Close,
        OpenFont,
        OpenBackground,
        OpenBookCover,
        ChapterOpened,
    };

    void set_profile(ReaderProfile profile) { m_profile = profile; }
    void set_chapters(const ReaderOverlayChapters &chapters);
    void set_chapters_enabled(bool enabled);
    void set_book_path(const char *path);
    script_conversion::Mode script_mode() const { return m_script_mode; }
    reader_writing_mode::Mode writing_mode() const { return m_writing_mode; }
    void open(Tab tab);
    void close();
    // Applies the last progress-bar selection, if any. The selection remains
    // a preview until the owner explicitly closes the overlay.
    bool commit_pending_seek();

    bool visible() const { return m_visible; }
    bool settings_dirty() const { return m_settings_dirty; }
    void clear_settings_dirty() { m_settings_dirty = false; }

    Action on_key(int key);
    Action on_touch(const TouchEvent &event);

    // Paints into the current M5.Display transaction.
    void draw();
    // Repaints just the floating panel using the fast waveform.
    void redraw();
    void poll_contact();

private:
    static constexpr int SETTING_COUNT = 10;
    static constexpr int BEAUTY_COUNT = 8;
    static constexpr int PROGRESS_AREA_H = 118;
    static constexpr int PROGRESS_TRACK_TOP = 56; // Reserve the label and chapter buttons above.

    struct Geometry {
        int x = 0;
        int y = 0;
        int w = 0;
        int h = 0;
        int tab_h = 0;
        int body_y = 0;
        int body_h = 0;
        int tab_y = 0;
    };

    Geometry geometry() const;
    void select_tab(Tab tab);
    Tab tab_at(int index) const;
    int tab_count() const { return m_chapters_enabled ? 4 : 3; }
    void activate_ai_setting();
    int ai_setting_count() const { return m_profile == ReaderProfile::Rss ? 3 : 2; }
    void adjust_setting(int delta);
    int tab_index() const;
    struct Row { int y, h; };
    Row setting_row(const Geometry &g, int index) const;
    int option_id(int index) const;
    bool cycles_on_tap(int index) const;
    int m_refresh_focus = -1;
    void draw_refresh_picker(const Geometry &g);
    void finish_refresh_picker(bool apply);
    void draw_more(const Geometry &g);
    void draw_row(const Geometry &g, int index, const std::string &name, const std::string &value);
    void redraw_row(int index);
    uint32_t m_contact_id = 0;
    int64_t m_repeat_at = 0;
    int m_repeat_dir = 0;
    bool m_dragging = false;
    bool is_navigation_setting(int index) const;
    void move_setting_focus(int delta);
    int active_setting_count() const;
    void move_chapter_focus(int delta);
    int chapter_count() const;
    int chapter_depth(int index) const;
    bool has_children(int index) const;
    int chapter_text_offset(int index) const;
    void rebuild_chapters(int focus, bool reveal);
    int visible_chapter_rows() const;
    void clamp_chapter_scroll();
    int hit_setting(int x, int y, int *direction) const;
    int hit_chapter(int y) const;
    int hit_progress(int x, int y) const;
    Action activate_setting();
    Action activate_chapter();
    void draw_settings(const Geometry &g);
    void draw_beauty(const Geometry &g);
    void draw_chapters(const Geometry &g);
    void draw_tabs(const Geometry &g);

    int key_remap_row_height(const Geometry &g) const;
    int remap_picker_row_height(const Geometry &g, int count) const;
    void open_key_remap();
    void return_from_key_remap();
    void open_key_action_picker(int index);
    void finish_key_action_picker(bool apply);
    void draw_key_remap(const Geometry &g);
    void draw_key_action_picker(const Geometry &g);
    bool m_key_remap_visible = false;
    int m_key_remap_focus = 0;
    int m_key_action_picker = -1;
    int m_key_action_focus = 0;

    int header_style_row_height(const Geometry &g) const;
    void open_header_style();
    void return_from_header_style();
    void toggle_header_part();
    void draw_header_style(const Geometry &g);
    void open_fonts();
    void return_from_fonts();
    void choose_font();
    void move_font_focus(int delta);
    int font_rows() const;
    void draw_fonts(const Geometry &g);
    int font_preview_height() const;
    void prepare_font_preview();
    void draw_font_preview(const Geometry &g);
    void reset_font_preview();

    ReaderProfile m_profile = ReaderProfile::Shared;
    ReaderOverlayChapters m_chapters;
    bool m_chapters_enabled = true;
    bool m_visible = false;
    bool m_settings_dirty = false;
    std::string m_book_path;
    script_conversion::Mode m_script_mode = script_conversion::Mode::Original;
    reader_writing_mode::Mode m_writing_mode = reader_writing_mode::Mode::Auto;
    bool m_script_load_failed = false;
    Tab m_tab = Tab::Settings;
    int m_setting_focus = 0;
    int m_ai_focus = 0;
    bool m_ai_save_failed = false;
    bool m_tree_gutter = false;
    metadata_memory::Vector<int> m_visible_chapters;
    metadata_memory::Vector<uint8_t> m_expanded;
    int m_chapter_focus = 0; // Row in the visible tree, never a source TOC index.
    int m_chapter_scroll = 0;
    int m_pending_progress = -1;
    bool m_header_style_visible = false;
    bool m_header_save_failed = false;
    int m_header_focus = 0;
    bool m_fonts_visible = false;
    bool m_font_save_failed = false;
    std::vector<std::string> m_fonts;
    int m_font_focus = 0;
    int m_font_scroll = 0;
    TextRenderer m_font_preview;
    std::string m_preview_path;
    int m_preview_size = 0;
    bool m_preview_ready = false;
};
