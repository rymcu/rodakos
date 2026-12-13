#pragma once

#include "iot_kit/actuator_hub.h"
#include "iot_kit/iot_kit_config.h"

#include <cstdint>

namespace rodakos {

// ESP-IDF GPIO-backed binary relay driver with pre-latched output level so active-low optocoupler
// relay boards never glitch during boot-time pin configuration.
class GpioRelayDriver final : public IRelayDriver {
public:
    explicit GpioRelayDriver(int16_t gpio_num, bool active_high = true) noexcept;
    ~GpioRelayDriver() override;

    GpioRelayDriver(const GpioRelayDriver&) = delete;
    GpioRelayDriver& operator=(const GpioRelayDriver&) = delete;

    bool Init(bool initial_on) override;
    bool WriteState(bool on) override;
    bool IsAvailable() const noexcept override { return available_; }

    void ReleaseHardware() noexcept;

    int16_t gpio_num() const noexcept { return gpio_num_; }
    bool active_high() const noexcept { return active_high_; }
    uint32_t last_level() const noexcept { return last_level_; }

private:
    int16_t gpio_num_ = -1;
    bool active_high_ = true;
    bool available_ = false;
    uint32_t last_level_ = 0;
};

}  // namespace rodakos
