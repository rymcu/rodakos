#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace rodakos {

inline constexpr uint8_t kAht20I2cAddress = 0x38;
inline constexpr uint8_t kSht3xPrimaryI2cAddress = 0x44;
inline constexpr uint8_t kSht3xSecondaryI2cAddress = 0x45;

inline constexpr char kAht20ModelName[] = "aht20";
inline constexpr char kSht3xModelName[] = "sht3x";

inline constexpr uint8_t kAht20StatusBusyMask = 0x80;
inline constexpr uint8_t kAht20StatusCalibratedMask = 0x08;

inline constexpr size_t kAht20FrameBytes = 7;
inline constexpr size_t kSht3xFrameBytes = 6;

inline constexpr float kAht20MinTempC = -40.0f;
inline constexpr float kAht20MaxTempC = 85.0f;
inline constexpr float kSht3xMinTempC = -40.0f;
inline constexpr float kSht3xMaxTempC = 125.0f;
inline constexpr float kSensorMinHumidityRh = 0.0f;
inline constexpr float kSensorMaxHumidityRh = 100.0f;

enum class TempHumidityParseStatus : uint8_t {
    kOk = 0,
    kInvalidLength,
    kBusy,
    kUncalibrated,
    kCrcMismatch,
    kOutOfRange,
};

struct DecodedTempHumidity {
    float temperature_c = 0.0f;
    float humidity_rh = 0.0f;
};

// CRC-8 with polynomial 0x31 (x^8 + x^5 + x^4 + 1), init 0xFF, no reflection, final XOR 0x00.
// Shared by AHT20 (6-byte payload + 1 CRC byte) and SHT3x (two 2-byte words, each + 1 CRC byte).
uint8_t ComputeSensirionCrc8(const uint8_t* data, size_t len) noexcept;
bool VerifySensirionCrc8(const uint8_t* data, size_t len, uint8_t expected_crc) noexcept;

double RoundTempHumidityTenths(double value) noexcept;

constexpr std::array<uint8_t, 3> BuildAht20InitCommand() noexcept {
    return {0xBE, 0x08, 0x00};
}

constexpr std::array<uint8_t, 3> BuildAht20TriggerCommand() noexcept {
    return {0xAC, 0x33, 0x00};
}

constexpr std::array<uint8_t, 1> BuildAht20SoftResetCommand() noexcept {
    return {0xBA};
}

constexpr bool IsAht20Busy(uint8_t status_byte) noexcept {
    return (status_byte & kAht20StatusBusyMask) != 0;
}

constexpr bool IsAht20Calibrated(uint8_t status_byte) noexcept {
    return (status_byte & kAht20StatusCalibratedMask) != 0;
}

constexpr std::array<uint8_t, 2> BuildSht3xSingleShotHighRepCommand() noexcept {
    return {0x24, 0x00};
}

constexpr std::array<uint8_t, 2> BuildSht3xSoftResetCommand() noexcept {
    return {0x30, 0xA2};
}

TempHumidityParseStatus ParseAht20Frame(const uint8_t* data,
                                        size_t len,
                                        DecodedTempHumidity& out) noexcept;

TempHumidityParseStatus ParseSht3xFrame(const uint8_t* data,
                                        size_t len,
                                        DecodedTempHumidity& out) noexcept;

}  // namespace rodakos
