#pragma once

#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace battery_test_log {

// No open handle between samples. Only the first write may create a file.
// Never truncate an earlier run, or restart an interrupted log on a different card.
inline int append(const char *path, const char *row, size_t length, off_t &saved, const char *&stage)
{
    static constexpr char header[] = "unix_time,utc_time,elapsed_s,voltage_mv,current_ma,level_pct,gauge,source,soc_pct,estimate_pct,design_mah,full_mah,remaining_mah\n";
    stage = saved ? "open" : "create";
    const int fd = ::open(path, O_WRONLY | (saved ? 0 : O_CREAT | O_EXCL), 0664);
    if (fd < 0) return errno ? errno : EIO;

    int error = 0;
    off_t expected = saved;
    auto write_part = [&](const char *data, size_t size) {
        const auto n = ::write(fd, data, size);
        if (n != static_cast<ssize_t>(size)) error = n < 0 && errno ? errno : ENOSPC;
        else expected += n;
    };
    if (!saved) {
        stage = "header";
        write_part(header, sizeof(header) - 1);
    } else {
        stage = "seek";
        const auto end = ::lseek(fd, 0, SEEK_END);
        if (end != saved) error = end < 0 && errno ? errno : EIO;
    }
    if (!error) {
        stage = "write";
        write_part(row, length);
    }
    if (!error) {
        stage = "sync";
        if (::fsync(fd) != 0) error = errno ? errno : EIO;
    }
    if (::close(fd) != 0 && !error) {
        stage = "close";
        error = errno ? errno : EIO;
    }
    if (error) return error;

    stage = "stat";
    struct stat info{};
    if (::stat(path, &info) != 0) return errno ? errno : EIO;
    if (info.st_size != expected) return EIO;
    saved = expected;
    return 0;
}

} // namespace battery_test_log
