#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *stage;
    int status;
    uint16_t mtu;
    uint8_t channel;
    uint8_t mcu[2], dsp[2], env[2], ready;
    bool received;
} bt_ota_probe_t;

typedef enum { BT_PROBE_DISCOVER, BT_PROBE_PAIR, BT_PROBE_SPP } bt_probe_mode_t;

// Exclusive board entry point. Caller must not be playing or on a call.
esp_err_t bluetooth_probe_wireless(bt_ota_probe_t *report, bt_probe_mode_t operation);
// Transport only, called with the external module in receive mode.
esp_err_t bluetooth_probe_transport(const char *local_name, bt_ota_probe_t *report, bt_probe_mode_t operation);

#ifdef __cplusplus
}
#endif
