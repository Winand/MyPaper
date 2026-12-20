#pragma once

#include "ui/UiLocale.h"
#include <nvs.h>

namespace keyboard_preferences {
enum Language : uint8_t { Chinese, English, Russian, Count };
constexpr uint8_t bit(Language lang) { return 1u << lang; }
constexpr uint8_t all = (1u << Count) - 1;
constexpr const char *names[] = {"中文", "English", "Русский"};
constexpr const char *labels[] = {"中", "EN", "RU"};

struct Settings {
    uint8_t mask = bit(Chinese) | bit(English);
    Language primary = Chinese;
    bool nine_key = false;

    bool enabled(Language lang) const { return (mask & bit(lang)) != 0; }
    Language next(Language current) const {
        for (int i = 1; i < Count; ++i) {
            auto candidate = Language((current + i) % Count);
            if (enabled(candidate)) return candidate;
        }
        return current;
    }
    bool toggle(Language lang) {
        if (mask == bit(lang)) return false;
        mask ^= bit(lang);
        if (!enabled(primary)) primary = next(primary);
        return true;
    }
};

inline Settings load() {
    Settings s;
    if (ui_locale::get() == ui_locale::Language::Russian) {
        s.mask = bit(Russian) | bit(English);
        s.primary = Russian;
    } else if (ui_locale::get() == ui_locale::Language::English) {
        s.primary = English;
    }
    nvs_handle_t handle;
    if (nvs_open("text_input", NVS_READONLY, &handle) != ESP_OK) return s;
    uint8_t value = 0;
    if (nvs_get_u8(handle, "languages", &value) == ESP_OK) {
        const auto primary = Language(value >> 4);
        if (primary < Count && (value & bit(primary))) {
            s.mask = value & all;
            s.primary = primary;
        }
    }
    s.nine_key = nvs_get_u8(handle, "cn_layout", &value) == ESP_OK && value == 1;
    nvs_close(handle);
    return s;
}

inline esp_err_t save(const Settings &s, bool layout_only = false) {
    nvs_handle_t handle;
    auto err = nvs_open("text_input", NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    // Store enabled languages and default atomically. Keep the existing layout key.
    if (!layout_only) err = nvs_set_u8(handle, "languages", s.mask | (s.primary << 4));
    if (err == ESP_OK) err = nvs_set_u8(handle, "cn_layout", s.nine_key);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}
} // namespace keyboard_preferences
