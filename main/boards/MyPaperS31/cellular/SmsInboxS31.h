#pragma once
#include "modem/ml307_sms.h"
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>

namespace nt26::sms_sync {
constexpr const char *INBOX_CACHE = "/sdcard/.reader/sms/inbox.bin";
constexpr const char *INBOX_TEMP = "/sdcard/.reader/sms/inbox.tmp";
constexpr const char *INBOX_BACKUP = "/sdcard/.reader/sms/inbox.bak";
constexpr uint32_t INBOX_VERSION = 0x534D5302;

struct InboxRecord {
    int64_t sort_key;
    int32_t index;
    uint8_t flags;
    uint8_t reserved[3];
    char address[ML307_SMS_ADDRESS_SIZE];
    char timestamp[ML307_SMS_TIME_SIZE];
    char text[ML307_SMS_TEXT_SIZE];
};

struct Inbox {
    uint64_t identity = 0;
    unsigned used = 0;
    bool complete = false;
    size_t count = 0;
    ml307_sms_message_t messages[ML307_SMS_MAX_MESSAGES]{};
};
inline void load_inbox_cache(Inbox &result)
{
    result.complete = false;
    result.used = 0;
    result.count = 0;
    if (!result.identity) return;
    auto *file = std::fopen(INBOX_CACHE, "rb");
    if (!file) file = std::fopen(INBOX_BACKUP, "rb");
    if (!file) return;
    uint32_t header[3]{};
    uint64_t id = 0;
    if (std::fread(header, sizeof(header), 1, file) == 1 &&
        header[0] == INBOX_VERSION && header[1] <= ML307_SMS_MAX_MESSAGES &&
        header[2] <= 256 && header[1] <= header[2] &&
        std::fread(&id, sizeof(id), 1, file) == 1 && id && id == result.identity) {
        result.used = header[2];
        result.complete = true;
        for (uint32_t i = 0; i < header[1]; ++i) {
            InboxRecord record{};
            if (std::fread(&record, sizeof(record), 1, file) != 1 || record.index < 0 || record.index > 256 ||
                (record.flags & ~3u) || !std::memchr(record.address, 0, sizeof(record.address)) ||
                !std::memchr(record.timestamp, 0, sizeof(record.timestamp)) ||
                !std::memchr(record.text, 0, sizeof(record.text))) {
                result.used = 0;
                result.complete = false;
                result.count = 0;
                break;
            }
            auto &message = result.messages[result.count++];
            message.archive_id = 0;
            message.sort_key = record.sort_key;
            message.index = record.index;
            message.unread = (record.flags & 1) != 0;
            message.outgoing = (record.flags & 2) != 0;
            std::memcpy(message.address, record.address, sizeof(record.address));
            std::memcpy(message.timestamp, record.timestamp, sizeof(record.timestamp));
            std::memcpy(message.text, record.text, sizeof(record.text));
        }
    }
    std::fclose(file);
}

inline bool save_inbox_cache(const Inbox &result)
{
    mkdir("/sdcard/.reader", 0775);
    mkdir("/sdcard/.reader/sms", 0775);
    auto *file = std::fopen(INBOX_TEMP, "wb");
    if (!file) return false;
    const uint32_t header[]{INBOX_VERSION, static_cast<uint32_t>(result.count), result.used};
    bool ok = std::fwrite(header, sizeof(header), 1, file) == 1 &&
              std::fwrite(&result.identity, sizeof(result.identity), 1, file) == 1;
    for (size_t i = 0; ok && i < result.count; ++i) {
        const auto &message = result.messages[i];
        InboxRecord record{};
        record.sort_key = message.sort_key;
        record.index = message.index;
        record.flags = (message.unread ? 1 : 0) | (message.outgoing ? 2 : 0);
        std::memcpy(record.address, message.address, sizeof(record.address));
        std::memcpy(record.timestamp, message.timestamp, sizeof(record.timestamp));
        std::memcpy(record.text, message.text, sizeof(record.text));
        ok = std::fwrite(&record, sizeof(record), 1, file) == 1;
    }
    const bool closed = std::fclose(file) == 0;
    if (!ok || !closed) {
        std::remove(INBOX_TEMP);
        return false;
    }
    // When only the backup exists after an interruption, keep it until the
    // new snapshot is in place.
    struct stat existing{};
    const bool has_current = stat(INBOX_CACHE, &existing) == 0;
    if ((!has_current && errno != ENOENT) ||
        (has_current && ((std::remove(INBOX_BACKUP) != 0 && errno != ENOENT) ||
                         std::rename(INBOX_CACHE, INBOX_BACKUP) != 0))) {
        std::remove(INBOX_TEMP);
        return false;
    }
    if (std::rename(INBOX_TEMP, INBOX_CACHE) != 0) {
        if (has_current) std::rename(INBOX_BACKUP, INBOX_CACHE);
        std::remove(INBOX_TEMP);
        return false;
    }
    std::remove(INBOX_BACKUP);
    return true;
}
}
