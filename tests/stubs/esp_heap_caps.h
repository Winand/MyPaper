#pragma once
#include <cstddef>
#include <cstdlib>

#define MALLOC_CAP_8BIT 1
#define MALLOC_CAP_SPIRAM 2

extern "C" size_t heap_caps_get_free_size(size_t caps);
extern "C" void* heap_caps_realloc(void* ptr, size_t size, size_t caps);
extern "C" void heap_caps_free(void* ptr);
