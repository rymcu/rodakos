#pragma once

#include <cstdint>

class BacklightAdapter {
public:
    void SetBrightness(uint8_t value, bool permanent = false) {
        brightness = value;
        last_permanent = permanent;
    }
    uint8_t GetBrightness() const { return brightness; }

    uint8_t brightness = 75;
    bool last_permanent = false;
};
