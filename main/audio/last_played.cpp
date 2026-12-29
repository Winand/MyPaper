#include "audio/last_played.h"

#include <esp_log.h>
#include <nvs.h>
#include <cstring>

namespace last_played {
namespace {
constexpr const char *tag = "LAST_PLAYED";
// Covers a full FAT path at the music scanner's supported directory depth.
constexpr size_t max_identity_bytes = 16 * 1024;

const char *key(Source source)
{
    return source == Source::Music ? "track" : "station";
}
}

std::string load(Source source, uint32_t *position_ms)
{
    if (position_ms) *position_ms = 0;
    nvs_handle_t handle;
    if (nvs_open(nvs_namespace, NVS_READONLY, &handle) != ESP_OK) return {};

    std::string identity;
    size_t size = 0;
    if (nvs_get_blob(handle, key(source), nullptr, &size) == ESP_OK &&
        size > 0 && size <= max_identity_bytes + 1 + sizeof(uint32_t)) {
        identity.resize(size);
        if (nvs_get_blob(handle, key(source), identity.data(), &size) != ESP_OK) identity.clear();
    }
    nvs_close(handle);
    // Original entries contain just the path. A NUL separates the optional
    // offset from the path so both are replaced by one NVS blob write.
    const auto end = identity.find('\0');
    if (end != std::string::npos) {
        if (source != Source::Music || identity.size() != end + 1 + sizeof(uint32_t)) return {};
        if (position_ms) std::memcpy(position_ms, identity.data() + end + 1, sizeof(uint32_t));
        identity.resize(end);
    }
    if (identity.size() > max_identity_bytes) return {};
    return identity;
}

void save(Source source, const std::string &identity, uint32_t position_ms)
{
    if (identity.empty() || identity.size() > max_identity_bytes) return;
    if (source != Source::Music) position_ms = 0;
    uint32_t saved_ms = 0;
    if (identity == load(source, &saved_ms) && position_ms == saved_ms) return;
    std::string record = identity;
    if (position_ms) {
        record.push_back('\0');
        record.append(reinterpret_cast<const char *>(&position_ms), sizeof(position_ms));
    }

    nvs_handle_t handle;
    auto result = nvs_open(nvs_namespace, NVS_READWRITE, &handle);
    if (result == ESP_OK) {
        result = nvs_set_blob(handle, key(source), record.data(), record.size());
        if (result == ESP_OK) result = nvs_commit(handle);
        nvs_close(handle);
    }
    if (result != ESP_OK)
        ESP_LOGW(tag, "Could not save %s: %s", key(source), esp_err_to_name(result));
}
}
