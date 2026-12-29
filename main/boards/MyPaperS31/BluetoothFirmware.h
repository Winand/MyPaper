#pragma once

#include <atomic>
#include <esp_err.h>

namespace bluetooth_firmware {
bool busy();
esp_err_t install(const char *path, std::atomic<int> &progress);

// Called after image validation, before transfer can change the active slot.
void invalidate_version();

// Board audio backend entry point. Requires exclusive ownership of UART1.
esp_err_t transfer_image(const char *path, std::atomic<int> &progress);
}
