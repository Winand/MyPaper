#pragma once

#include <string>

namespace font_size_units {
constexpr int display_ppi = 297;
constexpr int points_per_inch = 72;
constexpr int max_points = 30;
constexpr int max_pixels = (max_points * display_ppi + points_per_inch / 2) / points_per_inch;

inline std::string format_points(int pixels)
{
    // Show the requested point size at the cap, even if it rounded up in pixels.
    if (pixels == max_pixels) return std::to_string(max_points) + " pt";
    const int tenths = (pixels * points_per_inch * 10 + display_ppi / 2) / display_ppi;
    std::string value = std::to_string(tenths / 10);
    if (tenths % 10) value += "." + std::to_string(tenths % 10);
    return value + " pt";
}
}
