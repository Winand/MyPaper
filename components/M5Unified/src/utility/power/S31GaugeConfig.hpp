#pragma once
// Adapted from CloudZao/Metalio-E-INK4-Plus 8c3359f, bq27220_soc.cc.
/*
MIT License

Copyright (c) 2025 Shenzhen Xinzhi Future Technology Co., Ltd.
Copyright (c) 2025 Project Contributors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/
#include "BQ27220_Class.hpp"
#include "S31Battery.hpp"
#include <nvs.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace m5::s31_config {
static constexpr char TAG[] = "S31_BATTERY";
static constexpr uint8_t kRegOperationStatus = 0x3A;
static constexpr uint8_t kRegFullChargeCapacity = 0x12;
static constexpr uint8_t kRegDesignCapacity = 0x3C;
class GaugeConfig {
    BQ27220_Class &device;
    bool TransferRegister(uint8_t reg, uint8_t *data, size_t len, bool write=false) {
        return write ? device.writeRegister(reg,data,len) : device.readRegister(reg,data,len);
    }
    bool ReadU16(uint8_t reg, uint16_t *out) {
        uint8_t b[2];
        if (!device.readRegister(reg,b,2)) return false;
        *out = b[0] | (uint16_t(b[1]) << 8);
        return true;
    }
    bool WriteWord(uint8_t, uint16_t);
    bool WaitOperationStatus(uint16_t, uint16_t, uint16_t&);
    bool ReadDataWord(uint16_t, uint16_t&);
    bool UpdateDataWord(uint16_t, uint16_t);
public:
    explicit GaugeConfig(BQ27220_Class &d) : device(d) {}
    bool configure();
    bool verify_pending=false, seeded=false;
    static constexpr int configVersion = 2;
    static void saveVerified();
};
static constexpr uint16_t kConfigUpdate = 1u << 10;
static constexpr uint16_t kSecurityMask = 3u << 1;
static constexpr uint16_t kBatteryPresent = 1u << 3; // BatteryStatus.BATTPRES
static constexpr uint16_t kInitializationComplete = 1u << 5; // OperationStatus.INITCOMP
static constexpr uint16_t kGaugingSuspended = kConfigUpdate | 1u; // CFGUPDATE 或 CALMD
static_assert(s31_battery::design_mah > 0 && s31_battery::design_mah <= 32767,
              "Battery design capacity must be within 1..32767 mAh");

bool GaugeConfig::WriteWord(uint8_t reg, uint16_t value) {
    // 两板电源总线均为 100kHz，命令字及校验提交使用一次连续写事务。
    uint8_t data[] = {static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8)};
    if (!TransferRegister(reg, data, sizeof(data), true)) {
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(10));
    return true;
}

bool GaugeConfig::WaitOperationStatus(uint16_t mask, uint16_t expected, uint16_t& status) {
    for (int i = 0; i <= 10; ++i) {
        if (i > 0) {
            vTaskDelay(pdMS_TO_TICKS(500));
        }
        if (!ReadU16(kRegOperationStatus, &status)) {
            return false;
        }
        if ((status & mask) == expected) {
            return true;
        }
    }
    ESP_LOGW(TAG, "operation=wait_status result=timeout mask=0x%04x expected=0x%04x actual=0x%04x",
             mask, expected, status);
    return false;
}

bool GaugeConfig::ReadDataWord(uint16_t address, uint16_t &value) {
    // The termination window also lies six bytes into the design-capacity block.
    // Prefer that known working start, and accept only a fully checked response.
    for (int attempt=0; attempt<3; ++attempt) {
        const uint16_t base = address==0x92A5 && attempt!=1 ? 0x929F : address;
        const unsigned offset = address-base;
        if (attempt) vTaskDelay(pdMS_TO_TICKS(50*attempt));
        uint8_t block[36]{};
        if (!WriteWord(0x3E,base) || !TransferRegister(0x3E,block,sizeof(block))) {
            ESP_LOGW(TAG,"data_word I2C failed address=0x%04x base=0x%04x attempt=%d",address,base,attempt+1);
            continue;
        }
        const unsigned echo=block[0] | (unsigned(block[1])<<8);
        const unsigned length=block[35];
        if (echo!=base || length<6+offset || length>sizeof(block)) {
            ESP_LOGW(TAG,"data_word invalid_block address=0x%04x base=0x%04x echo=0x%04x length=%u attempt=%d",
                     address,base,echo,length,attempt+1);
            continue;
        }
        uint8_t sum=block[34];
        for (unsigned i=0;i<length-2;++i) sum+=block[i];
        if (sum!=0xff) {
            ESP_LOGW(TAG,"data_word checksum failed address=0x%04x base=0x%04x attempt=%d",address,base,attempt+1);
            continue;
        }
        value=(uint16_t(block[2+offset])<<8) | block[3+offset];
        return true;
    }
    return false;
}

bool GaugeConfig::UpdateDataWord(uint16_t address, uint16_t value) {
    uint16_t current;
    if (!ReadDataWord(address,current)) return false;
    if (current==value) return true;
    uint8_t block[] = {uint8_t(address),uint8_t(address>>8),uint8_t(value>>8),uint8_t(value)};
    if (!TransferRegister(0x3E, block, 4, true)) {
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(10));
    const uint8_t checksum = 0xff - (block[0] + block[1] + block[2] + block[3]);
    if (!WriteWord(0x60, checksum | (6u << 8))) {
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(100));
    if (!ReadDataWord(address,current) || current!=value) {
        ESP_LOGW(TAG, "operation=data_word stage=verify result=failed address=0x%04x", address);
        return false;
    }
    return true;
}

bool GaugeConfig::configure() {
    constexpr uint16_t factoryCapacity = s31_battery::factory_mah;
    constexpr uint16_t designCapacity = s31_battery::design_mah;
    uint16_t status = 0;
    uint16_t fcc = 0;
    uint16_t design = 0;
    // 主控可能在上次配置期间复位；先退出残留配置模式，再读取计量参数。
    if (!ReadU16(kRegOperationStatus, &status)) {
        return false;
    }
    if ((status & kConfigUpdate) &&
        (!WriteWord(0x00, 0x0092) || !WaitOperationStatus(kConfigUpdate, 0, status))) {
        return false;
    }
    if (!(status & kInitializationComplete) &&
        !WaitOperationStatus(kInitializationComplete, kInitializationComplete, status)) {
        return false;
    }
    if (!ReadU16(kRegFullChargeCapacity, &fcc) || !ReadU16(kRegDesignCapacity, &design)) {
        return false;
    }
    // Dedicated namespace. A reset of application preferences must never
    // overwrite a learned FCC just because the version key was lost.
    nvs_handle_t handle;
    if (nvs_open("s31_gauge", NVS_READWRITE, &handle) != ESP_OK) return false;
    struct Close { nvs_handle_t h; ~Close() { nvs_close(h); } } close{handle};
    int32_t version = 0;
    auto err = nvs_get_i32(handle, "config_ver", &version);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) return false;
    uint8_t initialized = 0;
    err = nvs_get_u8(handle, "fcc_init", &initialized);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) return false;
    if ((design != factoryCapacity && design != designCapacity) || !fcc ||
        fcc > factoryCapacity || (status & kGaugingSuspended)) return false;
    // 普通配置位于易失 RAM，必须同时核对芯片状态和设计容量。FCC 可随学习变化。
    if (version == configVersion && initialized && design == designCapacity && s31_battery::usable_fcc(fcc) &&
        (status & (kSecurityMask | kGaugingSuspended)) == kSecurityMask) {
        ESP_LOGI(TAG, "operation=gauge_config result=retained design_mah=%u fcc_mah=%u", design, fcc);
        return true;
    }
    if (version && (nvs_erase_key(handle, "config_ver") != ESP_OK || nvs_commit(handle) != ESP_OK)) {
        ESP_LOGW(TAG, "operation=gauge_config stage=invalidate result=failed");
        return false;
    }
    const bool seed_fcc = s31_battery::seed_factory_fcc(design, fcc, initialized && version != 1);
    if (!seed_fcc && !s31_battery::usable_fcc(fcc)) return false;
    ESP_LOGI(TAG, "operation=capacity action=%s design_mah=%u fcc_mah=%u",
             seed_fcc ? "initialize" : "preserve", design, fcc);
    bool access = true;
    // 采用 Espressif BQ27220 驱动的解封顺序，与 SLUUBD4A 第 3.3 节不同。
    if ((status & kSecurityMask) == kSecurityMask) {
        access = false;
        // 短暂锁定期间需要重新发送序列，仅等待状态无法完成解封。
        for (int i = 0; i < 17; ++i) {
            if (!WriteWord(0x00, 0x0414) || !WriteWord(0x00, 0x3672)) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(500));
            if (!ReadU16(kRegOperationStatus, &status)) {
                break;
            }
            const uint16_t security = status & kSecurityMask;
            if (security == (2u << 1) || security == (1u << 1)) {
                access = true;
                break;
            }
        }
        if (!access) {
            ESP_LOGW(TAG, "operation=gauge_config stage=unseal result=failed status=0x%04x",
                     status);
        } else {
            ESP_LOGI(TAG, "operation=gauge_config stage=unseal result=ok status=0x%04x",
                     status);
        }
    }
    if (access && (status & kSecurityMask) != (1u << 1)) {
        access = WriteWord(0x00, 0xffff) && WriteWord(0x00, 0xffff) &&
                 WaitOperationStatus(kSecurityMask, 1u << 1, status);
        if (!access) {
            ESP_LOGW(TAG, "operation=gauge_config stage=full_access result=failed");
        }
    }
    const bool entered = access && WriteWord(0x00, 0x0090);
    // 手册要求进入配置模式后至少等待两秒再读取状态。
    if (access) {
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
    const bool updated = entered && WaitOperationStatus(kConfigUpdate, kConfigUpdate, status) &&
                         UpdateDataWord(0x92A5, 100) && UpdateDataWord(0x91FD, 4400) &&
                         UpdateDataWord(0x929F, designCapacity) &&
                         (!seed_fcc || UpdateDataWord(0x929D, designCapacity));
    // 首次载入 FCC 需要重新初始化计量，普通启动保留 SOC 和累计容量。
    const bool reinit = updated && seed_fcc;
    const bool exited = !access || (WriteWord(0x00, reinit ? 0x0091 : 0x0092) &&
                                    WaitOperationStatus(kConfigUpdate, 0, status) &&
                                    (!reinit || WaitOperationStatus(kInitializationComplete, kInitializationComplete, status)));
    const bool sealed = WriteWord(0x00, 0x0030) && WaitOperationStatus(kSecurityMask, kSecurityMask, status);
    if (!exited || !sealed) {
        ESP_LOGE(TAG, "operation=gauge_config stage=cleanup exited=%d sealed=%d", exited, sealed);
        return false;
    }
    if (!updated) {
        return false;
    }
    // The RAM block was verified, but the live FCC may still be from the
    // previous profile. Let normal samples confirm it without holding up sleep.
    verify_pending=true;
    seeded=seed_fcc;
    return true;
}

void GaugeConfig::saveVerified() {
    nvs_handle_t handle;
    if (nvs_open("s31_gauge", NVS_READWRITE, &handle) != ESP_OK) {
        ESP_LOGW(TAG, "cannot open NVS to save gauge configuration");
        return;
    }
    if (nvs_set_u8(handle, "fcc_init", 1) != ESP_OK ||
        nvs_set_i32(handle, "config_ver", configVersion) != ESP_OK || nvs_commit(handle) != ESP_OK) {
        ESP_LOGW(TAG, "configuration verified but NVS marker not saved");
    }
    nvs_close(handle);
}

} // namespace m5::s31_config
