#pragma once

#include "ui/UiLocale.h"
#include <functional>
#include <string>

void launch_sd_file_picker(ui_locale::TextId title, ui_locale::TextId empty_message,
                           bool (*accept_file)(const char *name),
                           std::function<void(const std::string &path)> callback);
