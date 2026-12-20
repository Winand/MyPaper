#pragma once
#include <nvs.h>

namespace display_preferences {
enum class BatteryStyle : uint8_t { Horizontal, Vertical, Ring, Hidden };
constexpr uint8_t wallpaper = 4, logo = 8, percentage = 16;
constexpr uint8_t style_mask = 3;

inline uint8_t load() {
    nvs_handle_t handle;
    uint8_t flags = wallpaper;
    if (nvs_open("system_ui", NVS_READONLY, &handle) == ESP_OK) {
        if (nvs_get_u8(handle, "display_flags", &flags) != ESP_OK) flags = wallpaper;
        nvs_close(handle);
    }
    return flags;
}
inline uint8_t& flags() {
    static uint8_t value = load();
    return value;
}
inline bool enabled(uint8_t bit) { return (flags() & bit) != 0; }
inline BatteryStyle style() {
    auto value = flags() & style_mask;
    return value <= int(BatteryStyle::Hidden) ? BatteryStyle(value) : BatteryStyle::Horizontal;
}
inline esp_err_t save(uint8_t value) {
    nvs_handle_t handle;
    auto result = nvs_open("system_ui", NVS_READWRITE, &handle);
    if (result != ESP_OK) return result;
    result = nvs_set_u8(handle, "display_flags", value);
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    if (result == ESP_OK) flags() = value;
    return result;
}
inline esp_err_t next_style() {
    return save((flags() & ~style_mask) | ((int(style()) + 1) % (int(BatteryStyle::Hidden) + 1)));
}
inline esp_err_t toggle(uint8_t bit) { return save(flags() ^ bit); }
}
