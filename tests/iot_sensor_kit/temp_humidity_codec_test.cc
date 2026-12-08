#include "test_framework.h"

#include "iot_kit/temp_humidity_codec.h"
#include "iot_kit/thing_capability.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <type_traits>

using namespace rodakos;

namespace {

std::array<uint8_t, 7> MakeAht20Frame(uint8_t status, uint32_t raw_rh, uint32_t raw_t) {
    std::array<uint8_t, 7> frame{};
    frame[0] = status;
    frame[1] = static_cast<uint8_t>((raw_rh >> 12u) & 0xFFu);
    frame[2] = static_cast<uint8_t>((raw_rh >> 4u) & 0xFFu);
    frame[3] = static_cast<uint8_t>(((raw_rh & 0x0Fu) << 4u) | ((raw_t >> 16u) & 0x0Fu));
    frame[4] = static_cast<uint8_t>((raw_t >> 8u) & 0xFFu);
    frame[5] = static_cast<uint8_t>(raw_t & 0xFFu);
    frame[6] = ComputeSensirionCrc8(frame.data(), 6);
    return frame;
}

std::array<uint8_t, 6> MakeSht3xFrame(uint16_t raw_t, uint16_t raw_rh) {
    std::array<uint8_t, 6> frame{};
    frame[0] = static_cast<uint8_t>((raw_t >> 8u) & 0xFFu);
    frame[1] = static_cast<uint8_t>(raw_t & 0xFFu);
    frame[2] = ComputeSensirionCrc8(&frame[0], 2);
    frame[3] = static_cast<uint8_t>((raw_rh >> 8u) & 0xFFu);
    frame[4] = static_cast<uint8_t>(raw_rh & 0xFFu);
    frame[5] = ComputeSensirionCrc8(&frame[3], 2);
    return frame;
}

}  // namespace

RODAK_TEST("ThingCapability primitives and TempHumiditySnapshot remain allocation-free PODs") {
    static_assert(std::is_trivially_copyable_v<TempHumiditySnapshot>);
    static_assert(std::is_trivially_copyable_v<ThingCapabilityValue>);

    const std::pair<ThingCapabilityKind, const char*> kPrimitives[] = {
        {ThingCapabilityKind::kMetric, "metric"},
        {ThingCapabilityKind::kToggle, "toggle"},
        {ThingCapabilityKind::kRange, "range"},
        {ThingCapabilityKind::kEnum, "enum"},
        {ThingCapabilityKind::kColorRgb, "color_rgb"},
        {ThingCapabilityKind::kAction, "action"},
    };
    for (const auto& [expected_kind, name] : kPrimitives) {
        RODAK_CHECK_EQ(std::string(ThingCapabilityKindName(expected_kind)), std::string(name));
        ThingCapabilityKind parsed = ThingCapabilityKind::kMetric;
        RODAK_CHECK(ParseThingCapabilityKind(name, parsed));
        RODAK_CHECK(parsed == expected_kind);
    }
    ThingCapabilityKind dummy = ThingCapabilityKind::kMetric;
    RODAK_CHECK_FALSE(ParseThingCapabilityKind(nullptr, dummy));
    RODAK_CHECK_FALSE(ParseThingCapabilityKind("unknown_primitive", dummy));

    RODAK_CHECK_EQ(std::string(SensorReadStatusName(SensorReadStatus::kUnprobed)), "unprobed");
    RODAK_CHECK_EQ(std::string(SensorReadStatusWireName(SensorReadStatus::kUnprobed)), "offline");
    RODAK_CHECK_EQ(std::string(SensorReadStatusWireName(SensorReadStatus::kOk)), "ok");
    RODAK_CHECK_EQ(std::string(SensorReadStatusWireName(SensorReadStatus::kOffline)), "offline");
    RODAK_CHECK_EQ(std::string(SensorReadStatusWireName(SensorReadStatus::kError)), "error");

    char hex[8] = {};
    FormatI2cAddressHex(0x38, hex);
    RODAK_CHECK_EQ(std::string(hex), "0x38");
    FormatI2cAddressHex(0x44, hex);
    RODAK_CHECK_EQ(std::string(hex), "0x44");
    FormatI2cAddressHex(0, hex);
    RODAK_CHECK_EQ(std::string(hex), "");

    RODAK_CHECK_EQ(std::string(CanonicalSensorAddressLiteral(0x38)), "0x38");
    RODAK_CHECK_EQ(std::string(CanonicalSensorAddressLiteral(0x44)), "0x44");
    RODAK_CHECK_EQ(std::string(CanonicalSensorAddressLiteral(0x45)), "0x45");
    RODAK_CHECK(CanonicalSensorAddressLiteral(0x77) == nullptr);
    RODAK_CHECK_EQ(std::string(CanonicalSensorModelLiteral("aht20")), "aht20");
    RODAK_CHECK_EQ(std::string(CanonicalSensorModelLiteral("sht3x")), "sht3x");
    RODAK_CHECK_EQ(std::string(CanonicalSensorModelLiteral("sht30")), "sht3x");
    RODAK_CHECK(CanonicalSensorModelLiteral("") == nullptr);
}

RODAK_TEST("CRC-8 poly 0x31 init 0xFF matches Sensirion datasheet vector and catches bit flips") {
    const uint8_t kBeef[2] = {0xBE, 0xEF};
    RODAK_CHECK_EQ(ComputeSensirionCrc8(kBeef, sizeof(kBeef)), 0x92u);
    RODAK_CHECK(VerifySensirionCrc8(kBeef, sizeof(kBeef), 0x92u));
    RODAK_CHECK_FALSE(VerifySensirionCrc8(kBeef, sizeof(kBeef), 0x93u));
    RODAK_CHECK_FALSE(VerifySensirionCrc8(nullptr, 2, 0xFFu));
    RODAK_CHECK_FALSE(VerifySensirionCrc8(kBeef, 0, 0xFFu));

    for (size_t byte_idx = 0; byte_idx < sizeof(kBeef); ++byte_idx) {
        for (int bit = 0; bit < 8; ++bit) {
            uint8_t mutated[2] = {kBeef[0], kBeef[1]};
            mutated[byte_idx] ^= static_cast<uint8_t>(1u << bit);
            RODAK_CHECK_FALSE(VerifySensirionCrc8(mutated, sizeof(mutated), 0x92u));
        }
    }
}

RODAK_TEST("AHT20 command builders and 7-byte parser validate status bits, CRC-8, and bounds") {
    const auto init_cmd = BuildAht20InitCommand();
    RODAK_CHECK_EQ(init_cmd[0], 0xBEu);
    RODAK_CHECK_EQ(init_cmd[1], 0x08u);
    RODAK_CHECK_EQ(init_cmd[2], 0x00u);

    const auto trig_cmd = BuildAht20TriggerCommand();
    RODAK_CHECK_EQ(trig_cmd[0], 0xACu);
    RODAK_CHECK_EQ(trig_cmd[1], 0x33u);
    RODAK_CHECK_EQ(trig_cmd[2], 0x00u);

    const auto reset_cmd = BuildAht20SoftResetCommand();
    RODAK_CHECK_EQ(reset_cmd[0], 0xBAu);

    // 50% RH -> raw_rh = 2^19 = 524288; 25 C -> (25 + 50) / 200 * 2^20 = 393216.
    const auto valid_frame = MakeAht20Frame(0x18, 524288u, 393216u);
    DecodedTempHumidity decoded;
    RODAK_CHECK(ParseAht20Frame(valid_frame.data(), valid_frame.size(), decoded) ==
                TempHumidityParseStatus::kOk);
    RODAK_CHECK(std::fabs(decoded.temperature_c - 25.0f) < 0.01f);
    RODAK_CHECK(std::fabs(decoded.humidity_rh - 50.0f) < 0.01f);

    RODAK_CHECK(ParseAht20Frame(nullptr, 7, decoded) == TempHumidityParseStatus::kInvalidLength);
    RODAK_CHECK(ParseAht20Frame(valid_frame.data(), 6, decoded) ==
                TempHumidityParseStatus::kInvalidLength);
    RODAK_CHECK(ParseAht20Frame(valid_frame.data(), 8, decoded) ==
                TempHumidityParseStatus::kInvalidLength);

    const auto busy_frame = MakeAht20Frame(0x98, 524288u, 393216u);
    RODAK_CHECK(ParseAht20Frame(busy_frame.data(), busy_frame.size(), decoded) ==
                TempHumidityParseStatus::kBusy);

    const auto uncalibrated_frame = MakeAht20Frame(0x10, 524288u, 393216u);
    RODAK_CHECK(ParseAht20Frame(uncalibrated_frame.data(), uncalibrated_frame.size(), decoded) ==
                TempHumidityParseStatus::kUncalibrated);

    auto bad_crc = valid_frame;
    bad_crc[6] ^= 0x01u;
    RODAK_CHECK(ParseAht20Frame(bad_crc.data(), bad_crc.size(), decoded) ==
                TempHumidityParseStatus::kCrcMismatch);

    // raw_t = 0 -> -50 C (< -40 C), raw_t = 0xFFFFF -> ~150 C (> 85 C).
    const auto below_min = MakeAht20Frame(0x08, 524288u, 0u);
    RODAK_CHECK(ParseAht20Frame(below_min.data(), below_min.size(), decoded) ==
                TempHumidityParseStatus::kOutOfRange);
    const auto above_max = MakeAht20Frame(0x08, 524288u, 0xFFFFFu);
    RODAK_CHECK(ParseAht20Frame(above_max.data(), above_max.size(), decoded) ==
                TempHumidityParseStatus::kOutOfRange);
}

RODAK_TEST("SHT3x command builders and 6-byte parser verify both CRC-8 bytes and bounds") {
    const auto measure_cmd = BuildSht3xSingleShotHighRepCommand();
    RODAK_CHECK_EQ(measure_cmd[0], 0x24u);
    RODAK_CHECK_EQ(measure_cmd[1], 0x00u);

    const auto reset_cmd = BuildSht3xSoftResetCommand();
    RODAK_CHECK_EQ(reset_cmd[0], 0x30u);
    RODAK_CHECK_EQ(reset_cmd[1], 0xA2u);

    // 25 C -> (25 + 45) / 175 * 65535 = 26214; 40% RH -> 0.4 * 65535 = 26214.
    const auto valid_frame = MakeSht3xFrame(26214u, 26214u);
    DecodedTempHumidity decoded;
    RODAK_CHECK(ParseSht3xFrame(valid_frame.data(), valid_frame.size(), decoded) ==
                TempHumidityParseStatus::kOk);
    RODAK_CHECK(std::fabs(decoded.temperature_c - 25.0f) < 0.01f);
    RODAK_CHECK(std::fabs(decoded.humidity_rh - 40.0f) < 0.01f);

    RODAK_CHECK(ParseSht3xFrame(nullptr, 6, decoded) == TempHumidityParseStatus::kInvalidLength);
    RODAK_CHECK(ParseSht3xFrame(valid_frame.data(), 5, decoded) ==
                TempHumidityParseStatus::kInvalidLength);

    auto bad_temp_crc = valid_frame;
    bad_temp_crc[2] ^= 0x10u;
    RODAK_CHECK(ParseSht3xFrame(bad_temp_crc.data(), bad_temp_crc.size(), decoded) ==
                TempHumidityParseStatus::kCrcMismatch);

    auto bad_hum_crc = valid_frame;
    bad_hum_crc[5] ^= 0x20u;
    RODAK_CHECK(ParseSht3xFrame(bad_hum_crc.data(), bad_hum_crc.size(), decoded) ==
                TempHumidityParseStatus::kCrcMismatch);

    // raw_t = 0 -> -45 C (< -40 C), raw_t = 0xFFFF -> 130 C (> 125 C).
    const auto below_min = MakeSht3xFrame(0u, 26214u);
    RODAK_CHECK(ParseSht3xFrame(below_min.data(), below_min.size(), decoded) ==
                TempHumidityParseStatus::kOutOfRange);
    const auto above_max = MakeSht3xFrame(0xFFFFu, 26214u);
    RODAK_CHECK(ParseSht3xFrame(above_max.data(), above_max.size(), decoded) ==
                TempHumidityParseStatus::kOutOfRange);

    RODAK_CHECK_EQ(RoundTempHumidityTenths(25.34), 25.3);
    RODAK_CHECK_EQ(RoundTempHumidityTenths(-0.02), 0.0);
    RODAK_CHECK_EQ(RoundTempHumidityTenths(std::numeric_limits<double>::quiet_NaN()), 0.0);
}
