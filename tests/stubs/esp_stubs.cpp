#include "esp_heap_caps.h"
#include "esp_app_desc.h"
#include "esp_random.h"
#include <cstdio>
#include <cstdlib>

size_t heap_caps_get_free_size(size_t) { return 1024 * 1024; }

void* heap_caps_realloc(void* ptr, size_t size, size_t) {
    if (size == 0) { free(ptr); return nullptr; }
    return realloc(ptr, size);
}

void heap_caps_free(void* ptr) { free(ptr); }

const esp_app_desc_t* esp_app_get_description() {
    static esp_app_desc_t desc;
    static bool init = false;
    if (!init) { std::snprintf(desc.version, sizeof(desc.version), "1.0.0-test"); init = true; }
    return &desc;
}

uint32_t esp_random() { return 12345u; }
