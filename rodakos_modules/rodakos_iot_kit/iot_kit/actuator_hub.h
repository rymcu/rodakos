#pragma once

#include "iot_kit/thing_capability.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <string_view>
#include <type_traits>

namespace rodakos {

class IRelayDriver {
public:
    virtual ~IRelayDriver() = default;
    virtual bool Init(bool initial_on) = 0;
    virtual bool WriteState(bool on) = 0;
    virtual bool IsAvailable() const noexcept = 0;
};

enum class ActuatorWriteStatus : uint8_t {
    kOk = 0,
    kNotFound,
    kUnavailable,
    kCooldown,
    kHardwareError,
    kInvalidArgument,
};

constexpr const char* ActuatorWriteStatusName(ActuatorWriteStatus status) noexcept {
    switch (status) {
        case ActuatorWriteStatus::kOk:
            return "ok";
        case ActuatorWriteStatus::kNotFound:
            return "not_found";
        case ActuatorWriteStatus::kUnavailable:
            return "unavailable";
        case ActuatorWriteStatus::kCooldown:
            return "cooldown";
        case ActuatorWriteStatus::kHardwareError:
            return "hardware_error";
        case ActuatorWriteStatus::kInvalidArgument:
            return "invalid_argument";
    }
    return "hardware_error";
}

struct RelayChannelConfig {
    const char* id = nullptr;
    const char* title = nullptr;
    int16_t gpio_num = -1;
    bool active_high = true;
    bool initial_on = false;
    uint32_t min_switch_interval_ms = 0;
};

// Fixed-size POD snapshot so actuator state crosses service/actor boundaries with zero heap churn.
struct RelayChannelSnapshot {
    char id[24] = {};
    char title[32] = {};
    int16_t gpio_num = -1;
    bool active_high = true;
    bool available = false;
    bool on = false;
    bool pulse_active = false;
    uint32_t change_count = 0;
    int64_t last_change_ms = 0;
    int64_t auto_off_deadline_ms = 0;
};

static_assert(std::is_trivially_copyable_v<RelayChannelSnapshot>,
              "RelayChannelSnapshot must remain trivially copyable");

// Pure C++20 zero-heap actuator registry for binary/relay channels with mechanical-chatter
// cooldown protection, timed auto-off pulses, emergency de-energize, and ThingCapability views.
class ActuatorHub {
public:
    static constexpr size_t kMaxChannels = 8;
    using StateChangedCallback = void (*)(void* context, const RelayChannelSnapshot& snapshot);

    ActuatorHub() = default;
    ActuatorHub(const ActuatorHub&) = delete;
    ActuatorHub& operator=(const ActuatorHub&) = delete;

    void SetStateChangedCallback(StateChangedCallback callback, void* context = nullptr) noexcept;

    bool RegisterRelay(const RelayChannelConfig& config, IRelayDriver* driver, int64_t now_ms = 0);

    size_t channel_count() const noexcept;

    ActuatorWriteStatus SetRelayState(std::string_view id, bool on, int64_t now_ms,
                                      bool bypass_cooldown = false);
    ActuatorWriteStatus ToggleRelay(std::string_view id, int64_t now_ms);
    ActuatorWriteStatus PulseRelay(std::string_view id, uint32_t duration_ms, int64_t now_ms);

    // Sweeps active pulse deadlines and turns off expired channels; returns number of channels
    // automatically de-energized on this tick.
    size_t Tick(int64_t now_ms);

    // Immediately de-energizes all registered channels, bypassing cooldown guards.
    size_t EmergencyAllOff(int64_t now_ms);

    bool GetChannelSnapshot(std::string_view id, RelayChannelSnapshot& out) const noexcept;
    size_t CopySnapshots(std::span<RelayChannelSnapshot> out) const noexcept;

    bool BuildCapabilityDescriptor(std::string_view id,
                                   ThingCapabilityDescriptor& out) const noexcept;
    bool ReadCapabilityValue(std::string_view id, ThingCapabilityValue& out) const noexcept;
    ActuatorWriteStatus ApplyCapabilityValue(std::string_view id,
                                             const ThingCapabilityValue& value,
                                             int64_t now_ms);

private:
    struct ChannelSlot {
        bool occupied = false;
        IRelayDriver* driver = nullptr;
        uint32_t min_switch_interval_ms = 0;
        bool has_switched_once = false;
        RelayChannelSnapshot snapshot{};
    };

    int FindSlotLocked(std::string_view id) const noexcept;
    static void CopyBoundedString(char* dest, size_t capacity, const char* src) noexcept;

    mutable std::mutex mutex_;
    std::array<ChannelSlot, kMaxChannels> slots_{};
    size_t count_ = 0;
    StateChangedCallback on_changed_ = nullptr;
    void* on_changed_ctx_ = nullptr;
};

}  // namespace rodakos
