#pragma once

#include <cstdint>
#include <string>

namespace last_played {
inline constexpr char nvs_namespace[] = "media_resume";
enum class Source { Music, Radio };

// Access from the application task, which has an internal-RAM stack.
std::string load(Source source, uint32_t *position_ms = nullptr);
void save(Source source, const std::string &identity, uint32_t position_ms = 0);
}
