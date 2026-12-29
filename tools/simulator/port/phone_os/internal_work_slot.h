#pragma once
#include "freertos/task.h"

namespace rodakos {
// The ESP32 work slot has ABI checks for a 4-byte FreeRTOS mutex. A single-threaded
// simulator never hands provisioning or QR work to the internal-memory task.
class SingleSubmitterWorkSlot {
public:
    void Bind(TaskHandle_t) {}
    bool Pump() { return false; }
};
}  // namespace rodakos
