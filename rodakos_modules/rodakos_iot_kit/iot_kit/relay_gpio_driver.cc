#include "iot_kit/relay_gpio_driver.h"

#if RODAKOS_IOT_ENABLE_DRIVER_RELAY
#include <driver/gpio.h>
#include <esp_err.h>
#include <esp_log.h>
#endif

namespace rodakos {
namespace {

#if RODAKOS_IOT_ENABLE_DRIVER_RELAY
constexpr const char* TAG = "GpioRelayDriver";
#endif

constexpr uint32_t LevelForState(bool on, bool active_high) noexcept {
    return (on == active_high) ? 1u : 0u;
}

}  // namespace

GpioRelayDriver::GpioRelayDriver(int16_t gpio_num, bool active_high) noexcept
    : gpio_num_(gpio_num),
      active_high_(active_high),
      available_(false),
      last_level_(LevelForState(false, active_high)) {}

GpioRelayDriver::~GpioRelayDriver() {
    ReleaseHardware();
}

bool GpioRelayDriver::Init(bool initial_on) {
#if RODAKOS_IOT_ENABLE_DRIVER_RELAY
    if (available_) {
        ReleaseHardware();
    }
    if (gpio_num_ < 0 || gpio_num_ >= 64) {
        return false;
    }
    const auto pin = static_cast<gpio_num_t>(gpio_num_);
    if (!GPIO_IS_VALID_OUTPUT_GPIO(pin)) {
        ESP_LOGW(TAG, "GPIO %d is not a valid output pin for relay driver",
                 static_cast<int>(gpio_num_));
        return false;
    }

    const uint32_t level = LevelForState(initial_on, active_high_);
    // Pre-latch the output data register before enabling the output driver so active-low
    // optocoupler relays do not briefly energize at boot.
    if (gpio_set_level(pin, level) != ESP_OK) {
        return false;
    }

    const gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << static_cast<unsigned>(gpio_num_)),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    const esp_err_t ret = gpio_config(&io_conf);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Failed to configure relay GPIO %d: %s",
                 static_cast<int>(gpio_num_), esp_err_to_name(ret));
        return false;
    }
    if (gpio_set_level(pin, level) != ESP_OK) {
        return false;
    }

    last_level_ = level;
    available_ = true;
    return true;
#else
    (void)initial_on;
    available_ = false;
    return false;
#endif
}

bool GpioRelayDriver::WriteState(bool on) {
#if RODAKOS_IOT_ENABLE_DRIVER_RELAY
    if (!available_ || gpio_num_ < 0) {
        return false;
    }
    const uint32_t level = LevelForState(on, active_high_);
    if (gpio_set_level(static_cast<gpio_num_t>(gpio_num_), level) != ESP_OK) {
        return false;
    }
    last_level_ = level;
    return true;
#else
    (void)on;
    return false;
#endif
}

void GpioRelayDriver::ReleaseHardware() noexcept {
#if RODAKOS_IOT_ENABLE_DRIVER_RELAY
    if (!available_) {
        return;
    }
    const auto pin = static_cast<gpio_num_t>(gpio_num_);
    const uint32_t safe_off_level = LevelForState(false, active_high_);
    (void)gpio_set_level(pin, safe_off_level);
    (void)gpio_reset_pin(pin);
    last_level_ = safe_off_level;
    available_ = false;
#else
    available_ = false;
#endif
}

}  // namespace rodakos
