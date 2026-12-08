#include "iot_kit/temp_humidity_codec.h"

#include <cmath>

namespace rodakos {
namespace {

constexpr double kAht20RawScale = 1048576.0;
constexpr double kSht3xRawScale = 65535.0;

float NormalizeNegativeZero(float value) noexcept {
    return value == 0.0f ? 0.0f : value;
}

}  // namespace

uint8_t ComputeSensirionCrc8(const uint8_t* data, size_t len) noexcept {
    uint8_t crc = 0xFFu;
    if (data == nullptr) {
        return crc;
    }
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            if ((crc & 0x80u) != 0u) {
                crc = static_cast<uint8_t>((static_cast<uint16_t>(crc) << 1u) ^ 0x31u);
            } else {
                crc = static_cast<uint8_t>(static_cast<uint16_t>(crc) << 1u);
            }
        }
    }
    return crc;
}

bool VerifySensirionCrc8(const uint8_t* data, size_t len, uint8_t expected_crc) noexcept {
    if (data == nullptr || len == 0) {
        return false;
    }
    return ComputeSensirionCrc8(data, len) == expected_crc;
}

double RoundTempHumidityTenths(double value) noexcept {
    if (!std::isfinite(value)) {
        return 0.0;
    }
    const double rounded = std::round(value * 10.0) / 10.0;
    return rounded == 0.0 ? 0.0 : rounded;
}

TempHumidityParseStatus ParseAht20Frame(const uint8_t* data,
                                        size_t len,
                                        DecodedTempHumidity& out) noexcept {
    out = {};
    if (data == nullptr || len != kAht20FrameBytes) {
        return TempHumidityParseStatus::kInvalidLength;
    }
    const uint8_t status = data[0];
    if (IsAht20Busy(status)) {
        return TempHumidityParseStatus::kBusy;
    }
    if (!IsAht20Calibrated(status)) {
        return TempHumidityParseStatus::kUncalibrated;
    }
    if (!VerifySensirionCrc8(data, 6, data[6])) {
        return TempHumidityParseStatus::kCrcMismatch;
    }

    const uint32_t raw_humidity =
        (static_cast<uint32_t>(data[1]) << 12u) |
        (static_cast<uint32_t>(data[2]) << 4u) |
        (static_cast<uint32_t>(data[3]) >> 4u);
    const uint32_t raw_temperature =
        ((static_cast<uint32_t>(data[3]) & 0x0Fu) << 16u) |
        (static_cast<uint32_t>(data[4]) << 8u) |
        static_cast<uint32_t>(data[5]);

    const double humidity_rh = (static_cast<double>(raw_humidity) * 100.0) / kAht20RawScale;
    const double temperature_c =
        (static_cast<double>(raw_temperature) * 200.0) / kAht20RawScale - 50.0;

    if (!std::isfinite(temperature_c) || !std::isfinite(humidity_rh) ||
        temperature_c < static_cast<double>(kAht20MinTempC) ||
        temperature_c > static_cast<double>(kAht20MaxTempC) ||
        humidity_rh < static_cast<double>(kSensorMinHumidityRh) ||
        humidity_rh > static_cast<double>(kSensorMaxHumidityRh)) {
        return TempHumidityParseStatus::kOutOfRange;
    }

    out.temperature_c = NormalizeNegativeZero(static_cast<float>(temperature_c));
    out.humidity_rh = NormalizeNegativeZero(static_cast<float>(humidity_rh));
    return TempHumidityParseStatus::kOk;
}

TempHumidityParseStatus ParseSht3xFrame(const uint8_t* data,
                                        size_t len,
                                        DecodedTempHumidity& out) noexcept {
    out = {};
    if (data == nullptr || len != kSht3xFrameBytes) {
        return TempHumidityParseStatus::kInvalidLength;
    }
    if (!VerifySensirionCrc8(&data[0], 2, data[2]) ||
        !VerifySensirionCrc8(&data[3], 2, data[5])) {
        return TempHumidityParseStatus::kCrcMismatch;
    }

    const uint16_t raw_temperature =
        static_cast<uint16_t>((static_cast<uint16_t>(data[0]) << 8u) | data[1]);
    const uint16_t raw_humidity =
        static_cast<uint16_t>((static_cast<uint16_t>(data[3]) << 8u) | data[4]);

    const double temperature_c =
        -45.0 + (175.0 * static_cast<double>(raw_temperature)) / kSht3xRawScale;
    const double humidity_rh =
        (100.0 * static_cast<double>(raw_humidity)) / kSht3xRawScale;

    if (!std::isfinite(temperature_c) || !std::isfinite(humidity_rh) ||
        temperature_c < static_cast<double>(kSht3xMinTempC) ||
        temperature_c > static_cast<double>(kSht3xMaxTempC) ||
        humidity_rh < static_cast<double>(kSensorMinHumidityRh) ||
        humidity_rh > static_cast<double>(kSensorMaxHumidityRh)) {
        return TempHumidityParseStatus::kOutOfRange;
    }

    out.temperature_c = NormalizeNegativeZero(static_cast<float>(temperature_c));
    out.humidity_rh = NormalizeNegativeZero(static_cast<float>(humidity_rh));
    return TempHumidityParseStatus::kOk;
}

}  // namespace rodakos
