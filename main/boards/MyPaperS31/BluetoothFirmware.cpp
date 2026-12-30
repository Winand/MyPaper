// BH1098G UART OTA protocol adapted from CloudZao Metalio-E-INK4-Plus:
// main/boards/common/audio/bluetooth/bt_chip_ota.cc (MIT).
//
// Copyright (c) 2025 Shenzhen Xinzhi Future Technology Co., Ltd.
// Copyright (c) 2025 Project Contributors
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

#include "boards/MyPaperS31/BluetoothFirmware.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <sys/stat.h>
#include <driver/uart.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace bluetooth_firmware {
namespace {
constexpr auto port = UART_NUM_1;
constexpr char tag[] = "BtFirmware";
constexpr size_t header_size = 32;
constexpr size_t max_data = 512;
constexpr size_t partition_name_size = 16;

enum Command : uint8_t {
    Query = 0x01, Info = 0x02, Request = 0x03, Accept = 0x04, Data = 0x05,
    End = 0x07, Result = 0x08, Reboot = 0x0b, PageCrc = 0x0c, PageAck = 0x0d,
};

struct Reply {
    uint8_t sequence;
    uint16_t size;
    uint8_t payload[32];
};

uint16_t read16(const uint8_t *bytes)
{
    return bytes[0] | (uint16_t(bytes[1]) << 8);
}

uint32_t read32(const uint8_t *bytes)
{
    return read16(bytes) | (uint32_t(read16(bytes + 2)) << 16);
}

uint16_t crc16(const uint8_t *data, size_t size, uint16_t crc)
{
    while (size--) {
        crc ^= uint16_t(*data++) << 8;
        for (int bit = 0; bit < 8; ++bit) {
            const bool high = crc & 0x8000;
            crc <<= 1;
            if (high) crc ^= 0x1021;
        }
    }
    return crc;
}

void delay_ms(unsigned ms)
{
    vTaskDelay((ms + portTICK_PERIOD_MS - 1) / portTICK_PERIOD_MS + 1);
}

bool write_uart(const void *data, size_t size)
{
    return uart_write_bytes(port, data, size) == int(size) &&
        uart_wait_tx_done(port, pdMS_TO_TICKS(200)) == ESP_OK;
}

bool read_uart(uint8_t *data, size_t size, int64_t deadline)
{
    while (size) {
        const auto us = deadline - esp_timer_get_time();
        if (us <= 0) return false;
        const auto ticks = (us + portTICK_PERIOD_MS * 1000 - 1) / (portTICK_PERIOD_MS * 1000);
        const int count = uart_read_bytes(port, data, size, ticks);
        if (count < 0) return false;
        data += count;
        size -= count;
    }
    return true;
}

bool write_frame(Command command, uint8_t sequence, const uint8_t *payload = nullptr, size_t size = 0)
{
    uint8_t frame[8 + max_data] = {command, sequence, uint8_t(size), uint8_t(size >> 8)};
    if (size) memcpy(frame + 4, payload, size);
    return write_uart(frame, size + 4);
}

bool wait_reply(Command expected, Reply &reply, int timeout_ms)
{
    const auto deadline = esp_timer_get_time() + int64_t(timeout_ms) * 1000;
    uint8_t head[4];
    size_t have = 0;
    while (read_uart(head + have, sizeof(head) - have, deadline)) {
        const auto size = read16(head + 2);
        if (size <= sizeof(reply.payload) &&
            (head[0] == Info || head[0] == Accept || head[0] == PageCrc || head[0] == Result)) {
            if (!read_uart(reply.payload, size, deadline)) return false;
            if (head[0] == expected) {
                reply.sequence = head[1];
                reply.size = size;
                return true;
            }
            have = 0;
        } else {
            memmove(head, head + 1, sizeof(head) - 1);
            have = sizeof(head) - 1;
        }
    }
    return false;
}

esp_err_t request_ota_mode()
{
    constexpr char command[] = "AT+OTA=1\r\n";
    uart_flush_input(port);
    ESP_LOGI(tag, "UART TX: AT+OTA=1");
    if (!write_uart(command, sizeof(command) - 1)) return ESP_FAIL;
    const auto deadline = esp_timer_get_time() + 2000000;
    char received[96]{};
    size_t len = 0, total = 0;
    uint8_t byte;
    while (read_uart(&byte, 1, deadline)) {
        ++total;
        if (len == sizeof(received) - 1) {
            memmove(received, received + sizeof(received) / 2, len - sizeof(received) / 2);
            len -= sizeof(received) / 2;
        }
        received[len++] = byte >= 32 && byte <= 126 ? char(byte) : ' ';
        received[len] = 0;
        if (strstr(received, "AT+OTA=1")) {
            ESP_LOGI(tag, "OTA command echoed");
            return ESP_OK;
        }
        if (strstr(received, "ERROR")) {
            ESP_LOGW(tag, "OTA command rejected: %s", received);
            return ESP_ERR_NOT_SUPPORTED;
        }
    }
    ESP_LOGW(tag, "OTA command not echoed (RX %u bytes): %s", unsigned(total), received);
    return ESP_ERR_TIMEOUT;
}

bool query_ready(uint8_t &sequence, int attempts, bool &responded)
{
    Reply reply;
    for (int attempt = 0; attempt < attempts; ++attempt) {
        if (!write_frame(Query, sequence++)) return false;
        if (wait_reply(Info, reply, 3000) && reply.size >= 15) {
            responded = true;
            if (reply.payload[14]) {
                ESP_LOGI(tag, "OTA bootloader ready");
                return true;
            }
            ESP_LOGW(tag, "OTA bootloader replied but is not ready");
        }
        if (attempt + 1 < attempts) delay_ms(500);
    }
    return false;
}

esp_err_t validate(FILE *file, uint8_t *header, uint32_t &file_size)
{
    struct stat info {};
    if (fstat(fileno(file), &info) != 0 || !S_ISREG(info.st_mode) ||
        fread(header, 1, header_size, file) != header_size) return ESP_ERR_INVALID_SIZE;

    const auto body_size = read32(header + 12);
    if (read32(header) != 0x56781234 || read16(header + 4) != 1 || read16(header + 6) != 3)
        return ESP_ERR_INVALID_RESPONSE;
    if (!body_size || body_size > UINT32_MAX - header_size ||
        info.st_size != int64_t(body_size) + header_size) return ESP_ERR_INVALID_SIZE;

    uint8_t buffer[max_data];
    uint16_t crc = 0xffff;
    for (uint32_t left = body_size; left;) {
        const auto bytes = std::min<size_t>(left, sizeof(buffer));
        if (fread(buffer, 1, bytes, file) != bytes) return ESP_FAIL;
        crc = crc16(buffer, bytes, crc);
        left -= bytes;
    }
    if (crc != read16(header + 10)) return ESP_ERR_INVALID_CRC;
    file_size = body_size + header_size;
    return ESP_OK;
}

esp_err_t transfer(FILE *file, const uint8_t *header, uint32_t file_size,
                   uint8_t &sequence, std::atomic<int> &progress)
{
    // V1.11 accepts the partition field followed by the header. The module
    // selects the inactive application slot based on the currently booted slot.
    uint8_t request[partition_name_size + header_size] = {'a', 'p', 'p', '_', 'a'};
    memcpy(request + partition_name_size, header, header_size);
    Reply reply;
    bool accepted = false;
    for (int attempt = 0; attempt < 3 && !accepted; ++attempt) {
        if (!write_frame(Request, sequence++, request, sizeof(request))) return ESP_FAIL;
        accepted = wait_reply(Accept, reply, 10000) && reply.size >= 15;
    }
    if (!accepted) return ESP_ERR_TIMEOUT;
    if (reply.payload[0]) {
        ESP_LOGW(tag, "OTA bootloader rejected image (status 0x%02x)", unsigned(reply.payload[0]));
        return ESP_ERR_INVALID_RESPONSE;
    }
    const auto resume = read32(reply.payload + 1);
    const auto packet_size = read16(reply.payload + 9);
    const auto gap_ms = read16(reply.payload + 11);
    const auto page_packets = read16(reply.payload + 13);
    const auto chunk_size = packet_size ? std::min<size_t>(packet_size, max_data) : max_data;

    uint32_t offset = (resume >= header_size && resume <= file_size) ? resume : header_size;
    uint8_t packet[4 + max_data];
    while (offset < file_size) {
        const auto page_start = offset;
        int retry = 0;
        for (;;) {
            uint16_t crc = 0xffff;
            uint16_t packets = 0;
            do {
                const auto bytes = std::min<size_t>(file_size - offset, chunk_size);
                if (fseek(file, offset, SEEK_SET) != 0 || fread(packet + 4, 1, bytes, file) != bytes)
                    return ESP_FAIL;
                for (unsigned i = 0; i < 4; ++i) packet[i] = offset >> (8 * i);
                if (!write_frame(Data, sequence++, packet, bytes + 4)) return ESP_FAIL;
                delay_ms(gap_ms);
                crc = crc16(packet + 4, bytes, crc);
                offset += bytes;
                ++packets;
                progress.store(std::max(progress.load(), int(uint64_t(offset) * 99 / file_size)));
            } while (offset < file_size && (!page_packets || packets < page_packets));

            if (!page_packets) break;
            const bool tail = packets < page_packets;
            if (!wait_reply(PageCrc, reply, tail ? 1000 : 10000) || reply.size < 2) {
                if (tail) break;  // Some versions only send CRC for complete pages.
                return ESP_ERR_TIMEOUT;
            }
            const uint8_t mismatch = read16(reply.payload) != crc;
            if (!write_frame(PageAck, reply.sequence, &mismatch, 1)) return ESP_FAIL;
            delay_ms(gap_ms);
            if (!mismatch) break;
            if (++retry > 3) return ESP_ERR_INVALID_CRC;
            offset = page_start;
        }
    }

    progress.store(100);
    if (!write_frame(End, sequence++)) return ESP_FAIL;
    if (!wait_reply(Result, reply, 20000) || !reply.size) return ESP_ERR_TIMEOUT;
    if (reply.payload[0]) return ESP_ERR_INVALID_CRC;
    const uint8_t activate = 0;
    return write_frame(Reboot, sequence++, &activate, 1) ? ESP_OK : ESP_FAIL;
}

void abort_update(uint8_t &sequence)
{
    // Fill a potentially interrupted frame before the abort request. The
    // abort reboot preserves the active slot and clears the resume marker.
    const uint8_t zeros[64]{};
    for (size_t left = max_data + 8; left;) {
        const auto bytes = std::min(left, sizeof(zeros));
        if (!write_uart(zeros, bytes)) break;
        delay_ms(10);
        left -= bytes;
    }
    uart_flush_input(port);
    Reply reply;
    (void)(write_frame(Query, sequence++) && wait_reply(Info, reply, 1000));
    const uint8_t abort = 1;
    (void)write_frame(Reboot, sequence++, &abort, 1);
}
}

esp_err_t query_ota_state(UartProbe &report)
{
    // V1.14 kept answering INFO after abort reboot. A diagnostic must never
    // put a working module into OTA, send abort, or touch the shared 4G rail.
    uart_flush_input(port);
    Reply reply{};
    if (!write_frame(Query, 0)) return ESP_FAIL;
    if (!wait_reply(Info, reply, 1000)) return ESP_ERR_TIMEOUT;
    if (reply.sequence != 0 || reply.size != 15) return ESP_ERR_INVALID_RESPONSE;
    report.in_ota = true;
    report.ready = reply.payload[14];
    ESP_LOGW(tag, "UART state=OTA ready=%u; power cycle required", report.ready);
    return ESP_OK;
}

esp_err_t transfer_image(const char *path, std::atomic<int> &progress)
{
    const std::unique_ptr<FILE, decltype(&fclose)> file(fopen(path, "rb"), fclose);
    if (!file) return ESP_ERR_NOT_FOUND;
    uint8_t header[header_size];
    uint32_t size;
    const auto valid = validate(file.get(), header, size);
    if (valid != ESP_OK) return valid;
    ESP_LOGI(tag, "OTA image verified: %lu bytes", (unsigned long)size);

    uint8_t sequence = 0;
    bool responded = false;
    bool ready = false;
    for (int attempt = 0; attempt < 2 && !ready; ++attempt) {
        const auto enter = request_ota_mode();
        if (enter == ESP_ERR_NOT_SUPPORTED || enter == ESP_FAIL) return enter;
        // Some module states switch to binary OTA without returning the AT echo.
        ready = query_ready(sequence, enter == ESP_OK ? 5 : 2, responded);
        if (responded && !ready && enter == ESP_ERR_TIMEOUT) {
            ready = query_ready(sequence, 3, responded);
        }
        if (enter == ESP_OK || responded) break;
    }
    if (!ready) {
        ESP_LOGW(tag, "OTA bootloader %s", responded ? "did not become ready" : "did not respond");
        if (responded) abort_update(sequence);
        return ESP_ERR_TIMEOUT;
    }
    invalidate_version();
    progress.store(0);
    const auto result = transfer(file.get(), header, size, sequence, progress);
    if (result != ESP_OK) {
        ESP_LOGW(tag, "OTA failed at %d%%: %s", progress.load(), esp_err_to_name(result));
        abort_update(sequence);
    }
    return result;
}
}
