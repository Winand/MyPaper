#pragma once
#include "ui/BookshelfLayout.h"
#include <nvs.h>

namespace bookshelf_preferences {
using bookshelf_layout::Style;
struct Preferences {
    Style style = Style::Acrylic;
    bool animation = true;
    bool by_name = false;
    bool resume_on_boot = false;
};

inline Preferences load() {
    Preferences result;
    nvs_handle_t handle;
    if (nvs_open("bookshelf_ui", NVS_READONLY, &handle) != ESP_OK) return result;
    uint8_t value;
    if (nvs_get_u8(handle, "style", &value) == ESP_OK) {
        const auto style = static_cast<Style>(value);
        if (style == Style::Acrylic || style == Style::DarkRail || style == Style::List)
            result.style = style;
    }
    if (nvs_get_u8(handle, "open_anim", &value) == ESP_OK) result.animation = value != 0;
    if (nvs_get_u8(handle, "by_name", &value) == ESP_OK) result.by_name = value == 1;
    if (nvs_get_u8(handle, "resume_boot", &value) == ESP_OK) result.resume_on_boot = value == 1;
    nvs_close(handle);
    return result;
}

inline esp_err_t save(const char *key, uint8_t value) {
    nvs_handle_t handle;
    auto result = nvs_open("bookshelf_ui", NVS_READWRITE, &handle);
    if (result != ESP_OK) return result;
    result = nvs_set_u8(handle, key, value);
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    return result;
}
}
