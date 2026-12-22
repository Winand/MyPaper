#pragma once
#include "BootProbe.h"
#include <esp_mac.h>
#include <esp_log.h>
#include <nvs.h>

namespace s31_probe {
inline constexpr char storage[] = "s31_hw";
inline constexpr char camera[] = "camera";
inline constexpr char modem[] = "modem";

// Bind snapshots to this board even when a full flash backup is cloned.
inline bool identity(uint64_t &id) {
    uint8_t mac[6];
    if (esp_efuse_mac_get_default(mac) != ESP_OK) return false;
    id = 0;
    for (auto b : mac) id = (id << 8) | b;
    return true;
}
inline State load(const char *key) {
    uint64_t id, value;
    nvs_handle_t handle;
    if (!identity(id) || nvs_open(storage, NVS_READONLY, &handle) != ESP_OK)
        return State::Unknown;
    const auto err = nvs_get_u64(handle, key, &value);
    nvs_close(handle);
    return err == ESP_OK ? decode(id, value) : State::Unknown;
}
inline void store(const char *key, State state) {
    uint64_t id;
    if (!identity(id) || load(key) == state) return;
    nvs_handle_t handle;
    auto err = nvs_open(storage, NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_u64(handle, key, encode(id, state));
        if (err == ESP_OK) err = nvs_commit(handle);
        nvs_close(handle);
    }
    if (err != ESP_OK) ESP_LOGW("S31_HW", "cache %s: %s", key, esp_err_to_name(err));
}
inline esp_err_t clear() {
    nvs_handle_t handle;
    auto err = nvs_open(storage, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_erase_all(handle);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}
}
