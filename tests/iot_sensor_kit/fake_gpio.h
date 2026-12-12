#pragma once

#include <driver/gpio.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace fake_gpio {

enum class OpKind : uint8_t {
    kSetLevel = 0,
    kConfig,
    kResetPin,
};

struct GpioEvent {
    OpKind kind = OpKind::kSetLevel;
    int pin = -1;
    uint32_t level = 0;
    gpio_mode_t mode = GPIO_MODE_DISABLE;
};

struct PinState {
    bool configured_output = false;
    uint32_t level = 0;
    uint32_t set_calls = 0;
    uint32_t config_calls = 0;
    uint32_t reset_calls = 0;
};

void Reset();
void SetFailConfig(bool fail);
void SetFailSetLevel(bool fail);
PinState GetPinState(int pin);
std::vector<GpioEvent> Events();

}  // namespace fake_gpio
