#pragma once

#include "iot_kit/temp_humidity_codec.h"
#include "iot_kit/thing_capability.h"

#include <driver/i2c_master.h>
#include <esp_err.h>

#include <cstdint>

namespace rodakos {

class TempHumidityI2cSensor final : public ITempHumiditySensor {
public:
    TempHumidityI2cSensor() = default;
    ~TempHumidityI2cSensor() override;

    TempHumidityI2cSensor(const TempHumidityI2cSensor&) = delete;
    TempHumidityI2cSensor& operator=(const TempHumidityI2cSensor&) = delete;

    SensorReadStatus Sample(TempHumiditySnapshot& out, int64_t now_ms) override;
    void ReleaseHardware();

    uint8_t active_address() const noexcept { return active_address_; }

private:
    enum class ActiveKind : uint8_t {
        kNone = 0,
        kSht3x,
        kAht20,
    };

    enum class ReadOutcome : uint8_t {
        kOk = 0,
        kBusError,
        kDataError,
    };

    bool EnsureBus();
    bool AttachDevice(uint8_t address);
    void DetachDevice();

    SensorReadStatus ProbeAndSample(TempHumiditySnapshot& out, int64_t now_ms);
    bool TryProbeSht3x(uint8_t address, DecodedTempHumidity& decoded, bool& acked);
    bool TryProbeAht20(DecodedTempHumidity& decoded, bool& acked);

    ReadOutcome ReadSht3x(DecodedTempHumidity& decoded);
    ReadOutcome ReadAht20(DecodedTempHumidity& decoded);

    static const char* ModelForKind(ActiveKind kind) noexcept;
    static void CopyModel(char (&dest)[16], const char* model) noexcept;
    void LogTransition(const TempHumiditySnapshot& snapshot);

    i2c_master_bus_handle_t i2c_bus_ = nullptr;
    i2c_master_dev_handle_t i2c_dev_ = nullptr;
    bool holds_periph_ref_ = false;
    ActiveKind active_kind_ = ActiveKind::kNone;
    uint8_t active_address_ = 0;
    uint8_t consecutive_failures_ = 0;

    SensorReadStatus logged_status_ = SensorReadStatus::kUnprobed;
    uint8_t logged_address_ = 0;
};

}  // namespace rodakos
