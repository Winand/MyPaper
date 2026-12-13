#pragma once
#include <string>

void launch_weather();
void launch_weather_settings();

namespace weather {
struct Forecast;
// Borrowed for synchronous drawing on the UI thread only.
const Forecast *calendar_forecast(std::string &city);
void calendar_icon(int code, int x, int y, int size, bool inverse = false);
}
