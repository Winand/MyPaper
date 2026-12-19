#include "Board.h"
#include "ui/SystemFont.h"
#include "ui/UiLocale.h"
#include <M5Unified.h>
#include <esp_log.h>

namespace mypaper::board {
void show_boot_hint() {
    auto &display = M5.Display;
    if (!display.width() || !display.height()) return;
    const auto previous_mode = display.getEpdMode();
    const char *label = ui_locale::text(ui_locale::TextId::StartingUp);
    display.startWrite();
    display.setEpdMode(lgfx::epd_mode_t::epd_text);
    display.setDither(false);
    display.fillScreen(TFT_WHITE);
    system_font::draw_center(display, label, display.width() / 2,
        display.height() / 2 - system_font::line_height() / 2, TFT_BLACK);
    display.display();
    display.endWrite();
    display.waitDisplay();
    display.setEpdMode(previous_mode);
}
bool supports(Capability capability) {
    return (profile().driver_capabilities & bit(capability)) != 0;
}
void log_profile() {
    const auto& p = profile();
    ESP_LOGI("BOARD", "%s target=%s panel=%ux%u bus=%u touch=%s audio=%s bootstrap=%d",
             p.name, p.target, unsigned(p.panel_width), unsigned(p.panel_height),
             unsigned(p.epd_bus_width), p.touch_controller, p.audio_backend, p.bootstrap_only);
}
} // namespace mypaper::board
