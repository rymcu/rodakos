#include "fake_gpio.h"

#include <array>
#include <mutex>

namespace {

std::mutex g_mutex;
std::array<fake_gpio::PinState, 64> g_pins{};
std::vector<fake_gpio::GpioEvent> g_events;
bool g_fail_config = false;
bool g_fail_set_level = false;

}  // namespace

namespace fake_gpio {

void Reset() {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_pins = {};
    g_events.clear();
    g_fail_config = false;
    g_fail_set_level = false;
}

void SetFailConfig(bool fail) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_fail_config = fail;
}

void SetFailSetLevel(bool fail) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_fail_set_level = fail;
}

PinState GetPinState(int pin) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (pin < 0 || pin >= static_cast<int>(g_pins.size())) {
        return {};
    }
    return g_pins[static_cast<size_t>(pin)];
}

std::vector<GpioEvent> Events() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_events;
}

}  // namespace fake_gpio

bool rodak_fake_gpio_is_valid_output(int gpio_num) {
    // Simulate ESP32 input-only pins 34..39 as invalid output GPIOs.
    if (gpio_num < 0 || gpio_num >= GPIO_NUM_MAX) {
        return false;
    }
    if (gpio_num >= 34 && gpio_num <= 39) {
        return false;
    }
    return true;
}

esp_err_t gpio_config(const gpio_config_t* cfg) {
    if (cfg == nullptr || cfg->pin_bit_mask == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_fail_config) {
        return ESP_FAIL;
    }
    for (int pin = 0; pin < 64; ++pin) {
        if ((cfg->pin_bit_mask & (1ULL << static_cast<unsigned>(pin))) == 0) {
            continue;
        }
        if (!rodak_fake_gpio_is_valid_output(pin) &&
            (cfg->mode == GPIO_MODE_OUTPUT || cfg->mode == GPIO_MODE_INPUT_OUTPUT)) {
            return ESP_ERR_INVALID_ARG;
        }
        auto& state = g_pins[static_cast<size_t>(pin)];
        state.configured_output =
            (cfg->mode == GPIO_MODE_OUTPUT || cfg->mode == GPIO_MODE_INPUT_OUTPUT);
        ++state.config_calls;
        g_events.push_back(fake_gpio::GpioEvent{
            .kind = fake_gpio::OpKind::kConfig,
            .pin = pin,
            .level = state.level,
            .mode = cfg->mode,
        });
    }
    return ESP_OK;
}

esp_err_t gpio_set_level(gpio_num_t gpio_num, uint32_t level) {
    const int pin = static_cast<int>(gpio_num);
    if (!rodak_fake_gpio_is_valid_output(pin)) {
        return ESP_ERR_INVALID_ARG;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_fail_set_level) {
        return ESP_FAIL;
    }
    auto& state = g_pins[static_cast<size_t>(pin)];
    state.level = level != 0 ? 1u : 0u;
    ++state.set_calls;
    g_events.push_back(fake_gpio::GpioEvent{
        .kind = fake_gpio::OpKind::kSetLevel,
        .pin = pin,
        .level = state.level,
        .mode = state.configured_output ? GPIO_MODE_OUTPUT : GPIO_MODE_DISABLE,
    });
    return ESP_OK;
}

int gpio_get_level(gpio_num_t gpio_num) {
    const int pin = static_cast<int>(gpio_num);
    std::lock_guard<std::mutex> lock(g_mutex);
    if (pin < 0 || pin >= static_cast<int>(g_pins.size())) {
        return 0;
    }
    return static_cast<int>(g_pins[static_cast<size_t>(pin)].level);
}

esp_err_t gpio_reset_pin(gpio_num_t gpio_num) {
    const int pin = static_cast<int>(gpio_num);
    if (pin < 0 || pin >= static_cast<int>(g_pins.size())) {
        return ESP_ERR_INVALID_ARG;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    auto& state = g_pins[static_cast<size_t>(pin)];
    state.configured_output = false;
    ++state.reset_calls;
    g_events.push_back(fake_gpio::GpioEvent{
        .kind = fake_gpio::OpKind::kResetPin,
        .pin = pin,
        .level = state.level,
        .mode = GPIO_MODE_DISABLE,
    });
    return ESP_OK;
}
