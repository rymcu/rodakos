#include "phone_os/board_identity.h"
#include "phone_os/rodakos_platform.h"

#include "test_framework.h"

#include <cstdint>
#include <cstring>
#include <limits>
#include <string>

RODAK_TEST("CurrentBoardIdentity defaults to RYMCU BigSmart and ota_0") {
    constexpr auto identity = rodakos::CurrentBoardIdentity();
    RODAK_CHECK_EQ(std::string(identity.product_key), "rymcu-bigsmart");
    RODAK_CHECK_EQ(std::string(identity.board_type), "rymcu_bigsmart");
    RODAK_CHECK_EQ(std::string(identity.device_name), "RodakOS RYMCU BigSmart");
    RODAK_CHECK_EQ(std::string(identity.hardware_version), "rymcu_bigsmart");
    RODAK_CHECK_EQ(std::string(identity.ota_target_slot), "ota_0");
}

RODAK_TEST("ResolveBoardIdentityForBoardName maps all four supported RYMCU boards") {
    constexpr auto bigsmart =
        rodakos::ResolveBoardIdentityForBoardName("rymcu_bigsmart", "ota_0");
    RODAK_CHECK_EQ(std::string(bigsmart.product_key), "rymcu-bigsmart");
    RODAK_CHECK_EQ(std::string(bigsmart.board_type), "rymcu_bigsmart");
    RODAK_CHECK_EQ(std::string(bigsmart.device_name), "RodakOS RYMCU BigSmart");
    RODAK_CHECK_EQ(std::string(bigsmart.ota_target_slot), "ota_0");

    constexpr auto esp32 =
        rodakos::ResolveBoardIdentityForBoardName("rymcu_esp32_devkitc", "ota_ab");
    RODAK_CHECK_EQ(std::string(esp32.product_key), "rymcu-esp32-devkitc");
    RODAK_CHECK_EQ(std::string(esp32.board_type), "rymcu_esp32_devkitc");
    RODAK_CHECK_EQ(std::string(esp32.device_name), "RodakOS RYMCU ESP32-DevKitC");
    RODAK_CHECK_EQ(std::string(esp32.hardware_version), "rymcu_esp32_devkitc");
    RODAK_CHECK_EQ(std::string(esp32.ota_target_slot), "ota_ab");

    constexpr auto esp32c3 =
        rodakos::ResolveBoardIdentityForBoardName("rymcu_esp32c3_devkitm_1", "ota_ab");
    RODAK_CHECK_EQ(std::string(esp32c3.product_key), "rymcu-esp32c3-devkitm-1");
    RODAK_CHECK_EQ(std::string(esp32c3.board_type), "rymcu_esp32c3_devkitm_1");
    RODAK_CHECK_EQ(std::string(esp32c3.device_name), "RodakOS RYMCU ESP32-C3-DevKitM-1");
    RODAK_CHECK_EQ(std::string(esp32c3.hardware_version), "rymcu_esp32c3_devkitm_1");
    RODAK_CHECK_EQ(std::string(esp32c3.ota_target_slot), "ota_ab");

    constexpr auto esp32s3 =
        rodakos::ResolveBoardIdentityForBoardName("rymcu_esp32s3_devkitc_1", "ota_ab");
    RODAK_CHECK_EQ(std::string(esp32s3.product_key), "rymcu-esp32s3-devkitc-1");
    RODAK_CHECK_EQ(std::string(esp32s3.board_type), "rymcu_esp32s3_devkitc_1");
    RODAK_CHECK_EQ(std::string(esp32s3.device_name), "RodakOS RYMCU ESP32-S3-DevKitC-1");
    RODAK_CHECK_EQ(std::string(esp32s3.hardware_version), "rymcu_esp32s3_devkitc_1");
    RODAK_CHECK_EQ(std::string(esp32s3.ota_target_slot), "ota_ab");
}

RODAK_TEST("IsValidRodakProductKey validates kebab-case product keys up to 64 bytes") {
    RODAK_CHECK(rodakos::IsValidRodakProductKey("rymcu-bigsmart"));
    RODAK_CHECK(rodakos::IsValidRodakProductKey("rymcu-esp32-devkitc"));
    RODAK_CHECK(rodakos::IsValidRodakProductKey("rymcu-esp32c3-devkitm-1"));
    RODAK_CHECK(rodakos::IsValidRodakProductKey("rymcu-esp32s3-devkitc-1"));
    RODAK_CHECK(rodakos::IsValidRodakProductKey("a1-b2-c3"));

    RODAK_CHECK_FALSE(rodakos::IsValidRodakProductKey(""));
    RODAK_CHECK_FALSE(rodakos::IsValidRodakProductKey("singleword"));
    RODAK_CHECK_FALSE(rodakos::IsValidRodakProductKey("-rymcu-bigsmart"));
    RODAK_CHECK_FALSE(rodakos::IsValidRodakProductKey("rymcu-bigsmart-"));
    RODAK_CHECK_FALSE(rodakos::IsValidRodakProductKey("rymcu--bigsmart"));
    RODAK_CHECK_FALSE(rodakos::IsValidRodakProductKey("rymcu_bigsmart"));
    RODAK_CHECK_FALSE(rodakos::IsValidRodakProductKey("RYMCU-bigsmart"));
    const std::string max_len = "a-" + std::string(62, 'b');
    RODAK_CHECK_EQ(max_len.size(), 64U);
    RODAK_CHECK(rodakos::IsValidRodakProductKey(max_len));
    RODAK_CHECK_FALSE(rodakos::IsValidRodakProductKey(max_len + "c"));
}

RODAK_TEST("FormatBoardBootstrapUrl preserves BigSmart wire URL byte-for-byte and tags other boards") {
    const std::string base = "http://192.168.137.1:9080/api/v1/aiot/devices/bootstrap";
    constexpr auto bigsmart = rodakos::ResolveBoardIdentityForBoardName("rymcu_bigsmart");
    RODAK_CHECK_EQ(rodakos::FormatBoardBootstrapUrl(base, bigsmart), base);

    constexpr auto c3 = rodakos::ResolveBoardIdentityForBoardName("rymcu_esp32c3_devkitm_1");
    RODAK_CHECK_EQ(
        rodakos::FormatBoardBootstrapUrl(base, c3),
        "http://192.168.137.1:9080/api/v1/aiot/devices/bootstrap?productKey=rymcu-esp32c3-devkitm-1");

    RODAK_CHECK_EQ(
        rodakos::FormatBoardBootstrapUrl(base + "?foo=1", c3),
        "http://192.168.137.1:9080/api/v1/aiot/devices/bootstrap?foo=1&productKey=rymcu-esp32c3-devkitm-1");

    // Idempotent when productKey is already present.
    const std::string already_tagged = rodakos::FormatBoardBootstrapUrl(base, c3);
    RODAK_CHECK_EQ(rodakos::FormatBoardBootstrapUrl(already_tagged, c3), already_tagged);
}

RODAK_TEST("Platform helpers handle PSRAM capability fallback and overflow safely") {
    RODAK_CHECK_EQ(rodakos::SelectRodakPreferPsramCaps(true, 0x11U, 0x22U), 0x11U);
    RODAK_CHECK_EQ(rodakos::SelectRodakPreferPsramCaps(false, 0x11U, 0x22U), 0x22U);
    RODAK_CHECK(RODAK_APP_CORE_ID == 0 || RODAK_APP_CORE_ID == 1);

    RODAK_CHECK(rodakos::RodakMallocPreferPsram(0) == nullptr);
    RODAK_CHECK(rodakos::RodakCallocPreferPsram(0, 16) == nullptr);
    RODAK_CHECK(rodakos::RodakCallocPreferPsram(16, 0) == nullptr);
    RODAK_CHECK(rodakos::RodakCallocPreferPsram(std::numeric_limits<size_t>::max(), 2) == nullptr);

    auto* raw = static_cast<uint8_t*>(rodakos::RodakMallocPreferPsram(64));
    RODAK_CHECK(raw != nullptr);
    std::memset(raw, 0x5a, 64);
    RODAK_CHECK_EQ(raw[63], 0x5a);
    rodakos::RodakFree(raw);

    auto* zeroed = static_cast<uint32_t*>(rodakos::RodakCallocPreferPsram(16, sizeof(uint32_t)));
    RODAK_CHECK(zeroed != nullptr);
    for (size_t i = 0; i < 16; ++i) {
        RODAK_CHECK_EQ(zeroed[i], 0U);
    }
    rodakos::RodakFree(zeroed);
}
