#pragma once

#include "esp_err.h"
#include "modem/ml307_sms.h"
#include <cstdint>
#include <string_view>

class UartEthModem;

namespace mypaper::board::s31::sms {
struct SendReply {
    bool prompt = false;
    bool ok = false;
    bool error = false;
    int reference = -1;
    int cms_error = -1;
};

SendReply parse_send_reply(std::string_view response, std::string_view reference_label = "+CMGS:");
bool matches_stored_draft(std::string_view response, std::string_view pdu);
void service(UartEthModem *modem, bool allow_commands);
bool observe_urc(std::string_view response);
enum class Snapshot { Waiting, Current, Partial, Scan };
Snapshot copy_inbox(ml307_sms_message_t *messages, size_t &count);
void service_alert();
bool alert_pending();
constexpr int64_t mailbox_check_interval_us = 60000000;
void request_mailbox_check();
bool mailbox_check_pending();
uint32_t received_revision();
bool receipt_pending();
bool has_pending_work();
esp_err_t delete_selected(int index, const char *address, const char *text, int64_t sort_key);
}
