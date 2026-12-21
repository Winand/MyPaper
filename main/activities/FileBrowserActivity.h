#pragma once
#include <string>

bool can_delete_book_file(const std::string &path);

void launch_file_browser(const char *start_path);
// Only the initial frame uses HD; subsequent browsing keeps Text mode.
void launch_file_browser(const char *start_path, bool initial_hd);
void switch_to_reading_files();
