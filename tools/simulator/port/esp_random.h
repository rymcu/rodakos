#pragma once
#include <cstdint>
inline uint32_t esp_random() {
    static uint32_t state = 1;
    return state = 1664525u * state + 1013904223u;
}
