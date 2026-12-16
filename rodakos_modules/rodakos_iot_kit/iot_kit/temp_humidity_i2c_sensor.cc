#include "iot_kit/temp_humidity_i2c_sensor.h"

#include "iot_kit/iot_kit_config.h"
#include "rodakos_adapters/i2c_bus_guard.h"

#include <esp_board_manager.h>
#include <esp_board_manager_defs.h>
#include <esp_board_periph.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <cstring>

#if !RODAKOS_IOT_ENABLE_TEMP_HUMIDITY_SENSOR
#error "TempHumidityI2cSensor needs CONFIG_RODAKOS_IOT_DRIVER_AHT20 or CONFIG_RODAKOS_IOT_DRIVER_SHT3X"
#endif

namespace rodakos {
namespace {

constexpr const char* TAG = "TempHumidityI2c";
constexpr uint32_t kI2cClockHz = 100000;
constexpr int kI2cTimeoutMs = 100;
constexpr int kI2cRemoveMaxAttempts = 5;
constexpr int kI2cRemoveRetryDelayMs = 5;
#if RODAKOS_IOT_ENABLE_DRIVER_SHT3X
constexpr uint32_t kSht3xResetDelayMs = 5;
constexpr uint32_t kSht3xMeasureDelayMs = 20;
#endif
#if RODAKOS_IOT_ENABLE_DRIVER_AHT20
constexpr uint32_t kAht20InitDelayMs = 10;
constexpr uint32_t kAht20MeasureDelayMs = 80;
constexpr uint32_t kAht20BusyRetryDelayMs = 20;
constexpr int kAht20MaxBusyRetries = 2;
#endif
constexpr uint8_t kMaxConsecutiveFailuresBeforeReinit = 3;

}  // namespace

TempHumidityI2cSensor::~TempHumidityI2cSensor() {
    ReleaseHardware();
}

void TempHumidityI2cSensor::ReleaseHardware() {
    DetachDevice();
    if (i2c_bus_ != nullptr) {
        if (holds_periph_ref_) {
            const esp_err_t ret = esp_board_periph_unref_handle(ESP_BOARD_PERIPH_NAME_I2C_MASTER);
            if (ret != ESP_OK) {
                ESP_LOGW(TAG, "Failed to unref I2C master peripheral: %s", esp_err_to_name(ret));
            }
            holds_periph_ref_ = false;
        }
        i2c_bus_ = nullptr;
    }
}

bool TempHumidityI2cSensor::EnsureBus() {
    if (i2c_bus_ != nullptr) {
        return true;
    }
    if (!esp_board_manager_check_name(ESP_BOARD_PERIPH_NAME_I2C_MASTER)) {
        return false;
    }

    void* periph_handle = nullptr;
    esp_err_t ret = esp_board_periph_ref_handle(ESP_BOARD_PERIPH_NAME_I2C_MASTER, &periph_handle);
    if (ret == ESP_OK && periph_handle != nullptr) {
        i2c_bus_ = static_cast<i2c_master_bus_handle_t>(periph_handle);
        holds_periph_ref_ = true;
        return true;
    }

    periph_handle = nullptr;
    ret = esp_board_manager_get_periph_handle(ESP_BOARD_PERIPH_NAME_I2C_MASTER, &periph_handle);
    if (ret == ESP_OK && periph_handle != nullptr) {
        i2c_bus_ = static_cast<i2c_master_bus_handle_t>(periph_handle);
        holds_periph_ref_ = false;
        return true;
    }
    return false;
}

bool TempHumidityI2cSensor::AttachDevice(uint8_t address) {
    if (i2c_bus_ == nullptr) {
        return false;
    }
    if (i2c_dev_ != nullptr) {
        DetachDevice();
        if (i2c_dev_ != nullptr) {
            return false;
        }
    }

    const i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = address,
        .scl_speed_hz = kI2cClockHz,
        .scl_wait_us = 0,
        .flags = {
            .disable_ack_check = false,
        },
    };
    const esp_err_t ret = i2c_master_bus_add_device(i2c_bus_, &dev_cfg, &i2c_dev_);
    if (ret != ESP_OK || i2c_dev_ == nullptr) {
        i2c_dev_ = nullptr;
        return false;
    }
    return true;
}

void TempHumidityI2cSensor::DetachDevice() {
    if (i2c_dev_ != nullptr) {
        esp_err_t ret = ESP_OK;
        {
            I2cBusAccessLock i2c_lock;
            for (int attempt = 0; attempt < kI2cRemoveMaxAttempts; ++attempt) {
                ret = i2c_master_bus_rm_device(i2c_dev_);
                if (ret != ESP_ERR_INVALID_STATE) {
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(kI2cRemoveRetryDelayMs));
            }
        }
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "Failed to remove sensor I2C device 0x%02x: %s",
                     static_cast<unsigned>(active_address_), esp_err_to_name(ret));
            return;
        }
        i2c_dev_ = nullptr;
    }
    active_kind_ = ActiveKind::kNone;
    active_address_ = 0;
    consecutive_failures_ = 0;
}

const char* TempHumidityI2cSensor::ModelForKind(ActiveKind kind) noexcept {
    switch (kind) {
        case ActiveKind::kSht3x:
            return kSht3xModelName;
        case ActiveKind::kAht20:
            return kAht20ModelName;
        case ActiveKind::kNone:
            return "";
    }
    return "";
}

void TempHumidityI2cSensor::CopyModel(char (&dest)[16], const char* model) noexcept {
    std::memset(dest, 0, sizeof(dest));
    if (model == nullptr) {
        return;
    }
    const size_t len = std::strlen(model);
    const size_t copy_len = len < (sizeof(dest) - 1) ? len : (sizeof(dest) - 1);
    std::memcpy(dest, model, copy_len);
}

TempHumidityI2cSensor::ReadOutcome TempHumidityI2cSensor::ReadSht3x(DecodedTempHumidity& decoded) {
#if RODAKOS_IOT_ENABLE_DRIVER_SHT3X
    if (i2c_dev_ == nullptr) {
        return ReadOutcome::kBusError;
    }
    const auto cmd = BuildSht3xSingleShotHighRepCommand();
    if (i2c_master_transmit(i2c_dev_, cmd.data(), cmd.size(), kI2cTimeoutMs) != ESP_OK) {
        return ReadOutcome::kBusError;
    }
    vTaskDelay(pdMS_TO_TICKS(kSht3xMeasureDelayMs));

    uint8_t frame[kSht3xFrameBytes] = {};
    if (i2c_master_receive(i2c_dev_, frame, sizeof(frame), kI2cTimeoutMs) != ESP_OK) {
        return ReadOutcome::kBusError;
    }
    return ParseSht3xFrame(frame, sizeof(frame), decoded) == TempHumidityParseStatus::kOk
               ? ReadOutcome::kOk
               : ReadOutcome::kDataError;
#else
    (void)decoded;
    return ReadOutcome::kBusError;
#endif
}

TempHumidityI2cSensor::ReadOutcome TempHumidityI2cSensor::ReadAht20(DecodedTempHumidity& decoded) {
#if RODAKOS_IOT_ENABLE_DRIVER_AHT20
    if (i2c_dev_ == nullptr) {
        return ReadOutcome::kBusError;
    }

    for (int init_attempt = 0; init_attempt < 2; ++init_attempt) {
        const auto trigger = BuildAht20TriggerCommand();
        if (i2c_master_transmit(i2c_dev_, trigger.data(), trigger.size(), kI2cTimeoutMs) != ESP_OK) {
            return ReadOutcome::kBusError;
        }
        vTaskDelay(pdMS_TO_TICKS(kAht20MeasureDelayMs));

        uint8_t frame[kAht20FrameBytes] = {};
        if (i2c_master_receive(i2c_dev_, frame, sizeof(frame), kI2cTimeoutMs) != ESP_OK) {
            return ReadOutcome::kBusError;
        }
        TempHumidityParseStatus parse_status = ParseAht20Frame(frame, sizeof(frame), decoded);
        for (int busy_retry = 0;
             parse_status == TempHumidityParseStatus::kBusy && busy_retry < kAht20MaxBusyRetries;
             ++busy_retry) {
            vTaskDelay(pdMS_TO_TICKS(kAht20BusyRetryDelayMs));
            if (i2c_master_receive(i2c_dev_, frame, sizeof(frame), kI2cTimeoutMs) != ESP_OK) {
                return ReadOutcome::kBusError;
            }
            parse_status = ParseAht20Frame(frame, sizeof(frame), decoded);
        }

        if (parse_status == TempHumidityParseStatus::kOk) {
            return ReadOutcome::kOk;
        }
        if (parse_status == TempHumidityParseStatus::kUncalibrated && init_attempt == 0) {
            const auto init_cmd = BuildAht20InitCommand();
            if (i2c_master_transmit(i2c_dev_, init_cmd.data(), init_cmd.size(), kI2cTimeoutMs) !=
                ESP_OK) {
                return ReadOutcome::kBusError;
            }
            vTaskDelay(pdMS_TO_TICKS(kAht20InitDelayMs));
            continue;
        }
        return ReadOutcome::kDataError;
    }
    return ReadOutcome::kDataError;
#else
    (void)decoded;
    return ReadOutcome::kBusError;
#endif
}

bool TempHumidityI2cSensor::TryProbeSht3x(uint8_t address,
                                          DecodedTempHumidity& decoded,
                                          bool& acked) {
    acked = false;
#if RODAKOS_IOT_ENABLE_DRIVER_SHT3X
    if (i2c_master_probe(i2c_bus_, address, kI2cTimeoutMs) != ESP_OK) {
        return false;
    }
    acked = true;
    if (!AttachDevice(address)) {
        return false;
    }

    const auto reset_cmd = BuildSht3xSoftResetCommand();
    if (i2c_master_transmit(i2c_dev_, reset_cmd.data(), reset_cmd.size(), kI2cTimeoutMs) == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(kSht3xResetDelayMs));
    }

    if (ReadSht3x(decoded) != ReadOutcome::kOk) {
        DetachDevice();
        return false;
    }
    active_kind_ = ActiveKind::kSht3x;
    active_address_ = address;
    consecutive_failures_ = 0;
    return true;
#else
    (void)address;
    (void)decoded;
    return false;
#endif
}

bool TempHumidityI2cSensor::TryProbeAht20(DecodedTempHumidity& decoded, bool& acked) {
    acked = false;
#if RODAKOS_IOT_ENABLE_DRIVER_AHT20
    if (i2c_master_probe(i2c_bus_, kAht20I2cAddress, kI2cTimeoutMs) != ESP_OK) {
        return false;
    }
    acked = true;
    if (!AttachDevice(kAht20I2cAddress)) {
        return false;
    }

    uint8_t status_byte = 0;
    const bool has_status =
        i2c_master_receive(i2c_dev_, &status_byte, 1, kI2cTimeoutMs) == ESP_OK;
    if (!has_status || !IsAht20Calibrated(status_byte)) {
        const auto init_cmd = BuildAht20InitCommand();
        if (i2c_master_transmit(i2c_dev_, init_cmd.data(), init_cmd.size(), kI2cTimeoutMs) !=
            ESP_OK) {
            DetachDevice();
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(kAht20InitDelayMs));
    }

    if (ReadAht20(decoded) != ReadOutcome::kOk) {
        DetachDevice();
        return false;
    }
    active_kind_ = ActiveKind::kAht20;
    active_address_ = kAht20I2cAddress;
    consecutive_failures_ = 0;
    return true;
#else
    (void)decoded;
    return false;
#endif
}

SensorReadStatus TempHumidityI2cSensor::ProbeAndSample(TempHumiditySnapshot& out, int64_t now_ms) {
    out = {};
    out.sample_time_ms = now_ms;

    if (!EnsureBus()) {
        out.status = SensorReadStatus::kOffline;
        LogTransition(out);
        return out.status;
    }

    DecodedTempHumidity decoded;
    uint8_t fault_address = 0;
    const char* fault_model = nullptr;

    for (uint8_t sht_addr : {kSht3xPrimaryI2cAddress, kSht3xSecondaryI2cAddress}) {
        bool acked = false;
        if (TryProbeSht3x(sht_addr, decoded, acked)) {
            out.status = SensorReadStatus::kOk;
            CopyModel(out.model, kSht3xModelName);
            out.i2c_address = sht_addr;
            out.temperature_c = decoded.temperature_c;
            out.humidity_rh = decoded.humidity_rh;
            LogTransition(out);
            return out.status;
        }
        if (acked && fault_address == 0) {
            fault_address = sht_addr;
            fault_model = kSht3xModelName;
        }
    }

    bool aht_acked = false;
    if (TryProbeAht20(decoded, aht_acked)) {
        out.status = SensorReadStatus::kOk;
        CopyModel(out.model, kAht20ModelName);
        out.i2c_address = kAht20I2cAddress;
        out.temperature_c = decoded.temperature_c;
        out.humidity_rh = decoded.humidity_rh;
        LogTransition(out);
        return out.status;
    }
    if (aht_acked && fault_address == 0) {
        fault_address = kAht20I2cAddress;
        fault_model = kAht20ModelName;
    }

    if (fault_address != 0) {
        out.status = SensorReadStatus::kError;
        CopyModel(out.model, fault_model);
        out.i2c_address = fault_address;
    } else {
        out.status = SensorReadStatus::kOffline;
    }
    LogTransition(out);
    return out.status;
}

SensorReadStatus TempHumidityI2cSensor::Sample(TempHumiditySnapshot& out, int64_t now_ms) {
    if (active_kind_ == ActiveKind::kNone || i2c_dev_ == nullptr || i2c_bus_ == nullptr) {
        return ProbeAndSample(out, now_ms);
    }

    out = {};
    out.sample_time_ms = now_ms;
    const ActiveKind current_kind = active_kind_;
    const uint8_t current_address = active_address_;

    DecodedTempHumidity decoded;
    const ReadOutcome outcome =
        current_kind == ActiveKind::kSht3x ? ReadSht3x(decoded) : ReadAht20(decoded);
    if (outcome == ReadOutcome::kOk) {
        consecutive_failures_ = 0;
        out.status = SensorReadStatus::kOk;
        CopyModel(out.model, ModelForKind(current_kind));
        out.i2c_address = current_address;
        out.temperature_c = decoded.temperature_c;
        out.humidity_rh = decoded.humidity_rh;
        LogTransition(out);
        return out.status;
    }

    if (outcome == ReadOutcome::kBusError &&
        i2c_master_probe(i2c_bus_, current_address, kI2cTimeoutMs) != ESP_OK) {
        DetachDevice();
        out.status = SensorReadStatus::kOffline;
        LogTransition(out);
        return out.status;
    }

    ++consecutive_failures_;
    out.status = SensorReadStatus::kError;
    CopyModel(out.model, ModelForKind(current_kind));
    out.i2c_address = current_address;
    if (consecutive_failures_ >= kMaxConsecutiveFailuresBeforeReinit) {
#if RODAKOS_IOT_ENABLE_DRIVER_AHT20
        if (current_kind == ActiveKind::kAht20 && i2c_dev_ != nullptr) {
            const auto reset_cmd = BuildAht20SoftResetCommand();
            i2c_master_transmit(i2c_dev_, reset_cmd.data(), reset_cmd.size(), kI2cTimeoutMs);
        }
#endif
        DetachDevice();
    }
    LogTransition(out);
    return out.status;
}

void TempHumidityI2cSensor::LogTransition(const TempHumiditySnapshot& snapshot) {
    const bool same_state =
        snapshot.status == logged_status_ &&
        (snapshot.status != SensorReadStatus::kOk || snapshot.i2c_address == logged_address_);
    if (same_state) {
        return;
    }

    const SensorReadStatus previous = logged_status_;
    logged_status_ = snapshot.status;
    logged_address_ = snapshot.i2c_address;

    switch (snapshot.status) {
        case SensorReadStatus::kOk:
            ESP_LOGI(TAG, "Sensor %s online at 0x%02x (%.1f C, %.1f %%RH)",
                     snapshot.model,
                     static_cast<unsigned>(snapshot.i2c_address),
                     static_cast<double>(snapshot.temperature_c),
                     static_cast<double>(snapshot.humidity_rh));
            break;
        case SensorReadStatus::kOffline:
            if (previous == SensorReadStatus::kUnprobed) {
                ESP_LOGI(TAG, "No I2C temperature/humidity sensor detected (0x44, 0x45, 0x38); "
                              "entering offline re-probe mode");
            } else {
                ESP_LOGW(TAG, "Temperature/humidity sensor disconnected; entering offline mode");
            }
            break;
        case SensorReadStatus::kError:
            ESP_LOGW(TAG, "Temperature/humidity sensor %s at 0x%02x reported a read error",
                     snapshot.model[0] != '\0' ? snapshot.model : "unknown",
                     static_cast<unsigned>(snapshot.i2c_address));
            break;
        case SensorReadStatus::kUnprobed:
            break;
    }
}

}  // namespace rodakos
