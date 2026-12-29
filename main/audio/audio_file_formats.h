#pragma once

#ifdef ESP_PLATFORM
#include <sdkconfig.h>
#endif

#if CONFIG_IDF_TARGET_ESP32S31
#define AUDIO_FILE_ACCEPT_EXTENSIONS ".mp3,.flac,.wav,.m4a,.aac,.ogg,.opus,.amr,.awb"
#else
#define AUDIO_FILE_ACCEPT_EXTENSIONS ".mp3,.flac,.wav,.m4a,.aac,.ogg,.opus"
#endif

namespace audio_file_formats {

// Accepts either a bare file name or a complete path.
bool is_supported(const char *path);

}  // namespace audio_file_formats
