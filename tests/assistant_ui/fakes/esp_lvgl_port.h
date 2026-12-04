#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
namespace cloud_ui_test {
inline std::atomic<bool> ui_lock_available{true};
// A real lock, so worker threads and the test's LVGL thread are ordered as on the device.
inline std::recursive_timed_mutex ui_mutex;
}
extern "C" {
inline bool lvgl_port_lock(uint32_t timeout_ms) {
    if (!cloud_ui_test::ui_lock_available.load()) return false;
    if (timeout_ms == 0) {
        cloud_ui_test::ui_mutex.lock();
        return true;
    }
    return cloud_ui_test::ui_mutex.try_lock_for(std::chrono::milliseconds(timeout_ms));
}
inline void lvgl_port_unlock() { cloud_ui_test::ui_mutex.unlock(); }
constexpr int LVGL_PORT_EVENT_DISPLAY = 0;
inline void lvgl_port_task_wake(int, void*) {}
}
