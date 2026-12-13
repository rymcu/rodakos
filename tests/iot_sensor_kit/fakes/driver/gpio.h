#pragma once

#include <esp_err.h>
#include <cstdint>

enum gpio_num_t : int {
    GPIO_NUM_NC = -1,
    GPIO_NUM_0 = 0,
    GPIO_NUM_2 = 2,
    GPIO_NUM_4 = 4,
    GPIO_NUM_5 = 5,
    GPIO_NUM_12 = 12,
    GPIO_NUM_34 = 34,  // Input-only pin simulated by host fake
    GPIO_NUM_MAX = 49,
};

enum gpio_mode_t : int {
    GPIO_MODE_DISABLE = 0,
    GPIO_MODE_INPUT = 1,
    GPIO_MODE_OUTPUT = 2,
    GPIO_MODE_OUTPUT_OD = 6,
    GPIO_MODE_INPUT_OUTPUT = 3,
};

enum gpio_pullup_t : int {
    GPIO_PULLUP_DISABLE = 0,
    GPIO_PULLUP_ENABLE = 1,
};

enum gpio_pulldown_t : int {
    GPIO_PULLDOWN_DISABLE = 0,
    GPIO_PULLDOWN_ENABLE = 1,
};

enum gpio_int_type_t : int {
    GPIO_INTR_DISABLE = 0,
};

struct gpio_config_t {
    uint64_t pin_bit_mask = 0;
    gpio_mode_t mode = GPIO_MODE_DISABLE;
    gpio_pullup_t pull_up_en = GPIO_PULLUP_DISABLE;
    gpio_pulldown_t pull_down_en = GPIO_PULLDOWN_DISABLE;
    gpio_int_type_t intr_type = GPIO_INTR_DISABLE;
};

bool rodak_fake_gpio_is_valid_output(int gpio_num);
#define GPIO_IS_VALID_OUTPUT_GPIO(gpio_num) rodak_fake_gpio_is_valid_output(static_cast<int>(gpio_num))

esp_err_t gpio_config(const gpio_config_t* pGPIOConfig);
esp_err_t gpio_set_level(gpio_num_t gpio_num, uint32_t level);
int gpio_get_level(gpio_num_t gpio_num);
esp_err_t gpio_reset_pin(gpio_num_t gpio_num);
