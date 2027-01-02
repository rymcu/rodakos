#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>

namespace rodakos_test {
inline std::atomic<int64_t> esp_timer_offset_us{0};
inline void ResetTimerOffset() { esp_timer_offset_us.store(0, std::memory_order_relaxed); }
inline void AdvanceTimerUs(int64_t delta_us) {
    esp_timer_offset_us.fetch_add(delta_us, std::memory_order_relaxed);
}
}  // namespace rodakos_test

inline int64_t esp_timer_get_time() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count() +
        rodakos_test::esp_timer_offset_us.load(std::memory_order_relaxed);
}
