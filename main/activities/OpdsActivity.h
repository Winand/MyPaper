#pragma once
#include <functional>

bool opds_configured();
void draw_opds_switch(bool online);
bool opds_switch_hit(int x, int y);
void launch_opds_settings();
void launch_opds_browser(std::function<void()> menu);
