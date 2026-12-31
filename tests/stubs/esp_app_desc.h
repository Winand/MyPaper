#pragma once
#include <cstddef>

extern "C" typedef struct {
    char version[32];
} esp_app_desc_t;

extern "C" const esp_app_desc_t* esp_app_get_description(void);
