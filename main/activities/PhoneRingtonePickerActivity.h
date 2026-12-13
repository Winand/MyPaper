#pragma once

#include <functional>
#include <string>

using PhoneRingtonePickCallback = std::function<void(const std::string &path)>;

enum class RingtoneKind { Phone, Sms, Alarm };
void launch_phone_ringtone_picker(PhoneRingtonePickCallback callback, RingtoneKind kind = RingtoneKind::Phone);
