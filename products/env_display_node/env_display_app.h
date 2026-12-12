#pragma once

#include "phone_os/user_app.h"

#include <atomic>
#include <cstdint>
#include <mutex>

namespace rodak::env_display {

struct EnvDisplayViewSnapshot {
    uint32_t revision = 0;
    bool has_sample = false;
    bool sensor_error = false;
    bool cloud_connected = false;
    bool high_temp_alarm = false;
    bool fahrenheit = false;
    uint8_t backlight_percent = 85;
    double temperature_c = 0.0;
    double humidity_rh = 0.0;
    double alert_threshold_c = 30.0;
    uint32_t sample_sequence = 0;
};

// Lock-light snapshot mailbox written by app_main and read by the compact LVGL display hook.
class EnvDisplayViewMailbox {
public:
    void Publish(const EnvDisplayViewSnapshot& next);
    bool ReadIfChanged(uint32_t& last_seen_revision, EnvDisplayViewSnapshot& out) const;
    EnvDisplayViewSnapshot Latest() const;

private:
    mutable std::mutex mutex_;
    EnvDisplayViewSnapshot current_{};
    std::atomic<uint32_t> revision_{0};
};

// Pure C++20 UserApp state owned exclusively by the single-threaded app_main actor loop.
struct EnvDisplayAppState : UserApp {
    bool ready = false;
    bool has_sample = false;
    bool sensor_error = false;
    bool cloud_connected = false;
    bool high_temp_alarm = false;
    bool use_fahrenheit = false;
    uint8_t backlight_percent = 85;
    double temperature_c = 0.0;
    double humidity_rh = 0.0;
    double alert_threshold_c = 30.0;
    uint32_t sample_sequence = 0;

    // Optional injectable immediate-sample trigger (bound to SensorHubService on device, or fake in
    // host tests).
    void* sample_trigger_ctx = nullptr;
    bool (*trigger_immediate_sample)(void* ctx) = nullptr;

    DeferredReply pending_sample_reply;
    EnvDisplayViewMailbox view_mailbox;
};

double CelsiusToDisplayValue(double temp_c, bool fahrenheit);

extern const UserAppDescriptor kEnvDisplayAppDescriptor;

}  // namespace rodak::env_display
