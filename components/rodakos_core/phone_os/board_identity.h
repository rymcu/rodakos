#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#if __has_include("sdkconfig.h")
#include "sdkconfig.h"
#endif

#ifndef RODAKOS_OTA_DIRECT_AB
#if (defined(CONFIG_ESP_BOARD_RYMCU_ESP32_DEVKITC) && CONFIG_ESP_BOARD_RYMCU_ESP32_DEVKITC) || \
    (defined(CONFIG_ESP_BOARD_RYMCU_ESP32C3_DEVKITM_1) && CONFIG_ESP_BOARD_RYMCU_ESP32C3_DEVKITM_1) || \
    (defined(CONFIG_ESP_BOARD_RYMCU_ESP32S3_DEVKITC_1) && CONFIG_ESP_BOARD_RYMCU_ESP32S3_DEVKITC_1)
#define RODAKOS_OTA_DIRECT_AB 1
#else
#define RODAKOS_OTA_DIRECT_AB 0
#endif
#endif

#ifndef RODAKOS_OTA_TARGET_SLOT
#if defined(RODAKOS_OTA_DIRECT_AB) && RODAKOS_OTA_DIRECT_AB
#define RODAKOS_OTA_TARGET_SLOT "ota_ab"
#else
#define RODAKOS_OTA_TARGET_SLOT "ota_0"
#endif
#endif

#ifndef RODAKOS_BOARD_NAME
#if defined(CONFIG_ESP_BOARD_RYMCU_ESP32_DEVKITC) && CONFIG_ESP_BOARD_RYMCU_ESP32_DEVKITC
#define RODAKOS_BOARD_NAME "rymcu_esp32_devkitc"
#elif defined(CONFIG_ESP_BOARD_RYMCU_ESP32C3_DEVKITM_1) && CONFIG_ESP_BOARD_RYMCU_ESP32C3_DEVKITM_1
#define RODAKOS_BOARD_NAME "rymcu_esp32c3_devkitm_1"
#elif defined(CONFIG_ESP_BOARD_RYMCU_ESP32S3_DEVKITC_1) && CONFIG_ESP_BOARD_RYMCU_ESP32S3_DEVKITC_1
#define RODAKOS_BOARD_NAME "rymcu_esp32s3_devkitc_1"
#elif defined(CONFIG_ESP_BOARD_NAME)
#define RODAKOS_BOARD_NAME CONFIG_ESP_BOARD_NAME
#else
#define RODAKOS_BOARD_NAME "rymcu_bigsmart"
#endif
#endif

#ifdef RODAKOS_PRODUCT_KEY
#define RODAKOS_HAS_EXPLICIT_PRODUCT_KEY 1
#else
#define RODAKOS_HAS_EXPLICIT_PRODUCT_KEY 0
#if defined(CONFIG_ESP_BOARD_RYMCU_ESP32_DEVKITC) && CONFIG_ESP_BOARD_RYMCU_ESP32_DEVKITC
#define RODAKOS_PRODUCT_KEY "rymcu-esp32-devkitc"
#elif defined(CONFIG_ESP_BOARD_RYMCU_ESP32C3_DEVKITM_1) && CONFIG_ESP_BOARD_RYMCU_ESP32C3_DEVKITM_1
#define RODAKOS_PRODUCT_KEY "rymcu-esp32c3-devkitm-1"
#elif defined(CONFIG_ESP_BOARD_RYMCU_ESP32S3_DEVKITC_1) && CONFIG_ESP_BOARD_RYMCU_ESP32S3_DEVKITC_1
#define RODAKOS_PRODUCT_KEY "rymcu-esp32s3-devkitc-1"
#else
#define RODAKOS_PRODUCT_KEY "rymcu-bigsmart"
#endif
#endif

#ifdef RODAKOS_BOARD_TYPE
#define RODAKOS_HAS_EXPLICIT_BOARD_TYPE 1
#else
#define RODAKOS_HAS_EXPLICIT_BOARD_TYPE 0
#define RODAKOS_BOARD_TYPE RODAKOS_BOARD_NAME
#endif

#ifdef RODAKOS_DEVICE_DISPLAY_NAME
#define RODAKOS_HAS_EXPLICIT_DEVICE_DISPLAY_NAME 1
#else
#define RODAKOS_HAS_EXPLICIT_DEVICE_DISPLAY_NAME 0
#if defined(CONFIG_ESP_BOARD_RYMCU_ESP32_DEVKITC) && CONFIG_ESP_BOARD_RYMCU_ESP32_DEVKITC
#define RODAKOS_DEVICE_DISPLAY_NAME "RodakOS RYMCU ESP32-DevKitC"
#elif defined(CONFIG_ESP_BOARD_RYMCU_ESP32C3_DEVKITM_1) && CONFIG_ESP_BOARD_RYMCU_ESP32C3_DEVKITM_1
#define RODAKOS_DEVICE_DISPLAY_NAME "RodakOS RYMCU ESP32-C3-DevKitM-1"
#elif defined(CONFIG_ESP_BOARD_RYMCU_ESP32S3_DEVKITC_1) && CONFIG_ESP_BOARD_RYMCU_ESP32S3_DEVKITC_1
#define RODAKOS_DEVICE_DISPLAY_NAME "RodakOS RYMCU ESP32-S3-DevKitC-1"
#else
#define RODAKOS_DEVICE_DISPLAY_NAME "RodakOS RYMCU BigSmart"
#endif
#endif

#ifdef RODAKOS_HARDWARE_VERSION
#define RODAKOS_HAS_EXPLICIT_HARDWARE_VERSION 1
#else
#define RODAKOS_HAS_EXPLICIT_HARDWARE_VERSION 0
#define RODAKOS_HARDWARE_VERSION RODAKOS_BOARD_TYPE
#endif

namespace rodakos {

inline constexpr size_t kRodakMaxProductKeyBytes = 64;

struct BoardIdentity {
    const char* product_key = "rymcu-bigsmart";
    const char* board_type = "rymcu_bigsmart";
    const char* device_name = "RodakOS RYMCU BigSmart";
    const char* hardware_version = "rymcu_bigsmart";
    const char* ota_target_slot = "ota_0";
};

constexpr bool IsValidRodakProductKey(std::string_view key) {
    if (key.empty() || key.size() > kRodakMaxProductKeyBytes) {
        return false;
    }
    if (key.front() == '-' || key.back() == '-') {
        return false;
    }
    bool saw_hyphen = false;
    bool prev_hyphen = false;
    for (char ch : key) {
        const bool lower_alnum = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9');
        if (ch == '-') {
            if (prev_hyphen) {
                return false;
            }
            saw_hyphen = true;
            prev_hyphen = true;
        } else if (lower_alnum) {
            prev_hyphen = false;
        } else {
            return false;
        }
    }
    return saw_hyphen;
}

constexpr BoardIdentity ResolveBoardIdentityForBoardName(
    std::string_view board_name,
    const char* ota_target_slot = RODAKOS_OTA_TARGET_SLOT) {
    if (board_name == "rymcu_esp32_devkitc") {
        return {"rymcu-esp32-devkitc", "rymcu_esp32_devkitc",
                "RodakOS RYMCU ESP32-DevKitC", "rymcu_esp32_devkitc",
                ota_target_slot};
    }
    if (board_name == "rymcu_esp32c3_devkitm_1") {
        return {"rymcu-esp32c3-devkitm-1", "rymcu_esp32c3_devkitm_1",
                "RodakOS RYMCU ESP32-C3-DevKitM-1", "rymcu_esp32c3_devkitm_1",
                ota_target_slot};
    }
    if (board_name == "rymcu_esp32s3_devkitc_1") {
        return {"rymcu-esp32s3-devkitc-1", "rymcu_esp32s3_devkitc_1",
                "RodakOS RYMCU ESP32-S3-DevKitC-1", "rymcu_esp32s3_devkitc_1",
                ota_target_slot};
    }
    if (board_name == "rymcu_bigsmart") {
        return {"rymcu-bigsmart", "rymcu_bigsmart",
                "RodakOS RYMCU BigSmart", "rymcu_bigsmart",
                ota_target_slot};
    }
    return {RODAKOS_PRODUCT_KEY, RODAKOS_BOARD_TYPE,
            RODAKOS_DEVICE_DISPLAY_NAME, RODAKOS_HARDWARE_VERSION,
            ota_target_slot};
}

constexpr BoardIdentity CurrentBoardIdentity() {
    BoardIdentity identity =
        ResolveBoardIdentityForBoardName(RODAKOS_BOARD_NAME, RODAKOS_OTA_TARGET_SLOT);
#if RODAKOS_HAS_EXPLICIT_PRODUCT_KEY
    identity.product_key = RODAKOS_PRODUCT_KEY;
#endif
#if RODAKOS_HAS_EXPLICIT_BOARD_TYPE
    identity.board_type = RODAKOS_BOARD_TYPE;
#if !RODAKOS_HAS_EXPLICIT_HARDWARE_VERSION
    identity.hardware_version = RODAKOS_BOARD_TYPE;
#endif
#endif
#if RODAKOS_HAS_EXPLICIT_DEVICE_DISPLAY_NAME
    identity.device_name = RODAKOS_DEVICE_DISPLAY_NAME;
#endif
#if RODAKOS_HAS_EXPLICIT_HARDWARE_VERSION
    identity.hardware_version = RODAKOS_HARDWARE_VERSION;
#endif
    return identity;
}

inline std::string FormatBoardBootstrapUrl(const std::string& resolved_bootstrap_url,
                                           const BoardIdentity& identity) {
    if (resolved_bootstrap_url.empty() || identity.product_key == nullptr ||
        identity.product_key[0] == '\0' ||
        std::string_view(identity.product_key) == "rymcu-bigsmart") {
        return resolved_bootstrap_url;
    }
    const size_t query_pos = resolved_bootstrap_url.find('?');
    if (query_pos != std::string::npos &&
        resolved_bootstrap_url.find("productKey=", query_pos) != std::string::npos) {
        return resolved_bootstrap_url;
    }
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string encoded_key;
    for (const char raw : std::string_view(identity.product_key)) {
        const auto ch = static_cast<unsigned char>(raw);
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
            encoded_key.push_back(static_cast<char>(ch));
        } else {
            encoded_key.push_back('%');
            encoded_key.push_back(kHex[ch >> 4]);
            encoded_key.push_back(kHex[ch & 0x0f]);
        }
    }
    const char separator = query_pos == std::string::npos ? '?' : '&';
    return resolved_bootstrap_url + separator + "productKey=" + encoded_key;
}

}  // namespace rodakos
