#pragma once

#include <atomic>
#include <cstdint>
#include <esp_err.h>

namespace bluetooth_firmware {
struct UartProbe {
    bool in_ota = false;
    uint8_t ready = 0;
};
esp_err_t probe_uart(UartProbe &report);
// Query an already running bootloader without entering OTA or changing slots.
esp_err_t query_ota_state(UartProbe &report);
bool busy();
esp_err_t install(const char *path, std::atomic<int> &progress);

// Called after image validation, before transfer can change the active slot.
void invalidate_version();

// Board audio backend entry point. Requires exclusive ownership of UART1.
esp_err_t transfer_image(const char *path, std::atomic<int> &progress);
}
