#include "iot_kit/actuator_hub.h"

#include <algorithm>
#include <cstring>

namespace rodakos {

void ActuatorHub::CopyBoundedString(char* dest, size_t capacity, const char* src) noexcept {
    if (dest == nullptr || capacity == 0) {
        return;
    }
    std::memset(dest, 0, capacity);
    if (src == nullptr) {
        return;
    }
    const size_t len = std::strlen(src);
    const size_t copy_len = std::min(len, capacity - 1);
    std::memcpy(dest, src, copy_len);
}

void ActuatorHub::SetStateChangedCallback(StateChangedCallback callback, void* context) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    on_changed_ = callback;
    on_changed_ctx_ = context;
}

int ActuatorHub::FindSlotLocked(std::string_view id) const noexcept {
    if (id.empty()) {
        return -1;
    }
    for (size_t i = 0; i < count_; ++i) {
        if (slots_[i].occupied && id == slots_[i].snapshot.id) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool ActuatorHub::RegisterRelay(const RelayChannelConfig& config,
                                IRelayDriver* driver,
                                int64_t now_ms) {
    if (config.id == nullptr || config.id[0] == '\0' || driver == nullptr) {
        return false;
    }

    const bool hw_ready = driver->Init(config.initial_on) && driver->IsAvailable();

    std::lock_guard<std::mutex> lock(mutex_);
    if (count_ >= slots_.size() || FindSlotLocked(config.id) >= 0) {
        return false;
    }

    ChannelSlot& slot = slots_[count_++];
    slot = {};
    slot.occupied = true;
    slot.driver = driver;
    slot.min_switch_interval_ms = config.min_switch_interval_ms;
    CopyBoundedString(slot.snapshot.id, sizeof(slot.snapshot.id), config.id);
    CopyBoundedString(slot.snapshot.title, sizeof(slot.snapshot.title),
                      (config.title != nullptr && config.title[0] != '\0') ? config.title
                                                                           : config.id);
    slot.snapshot.gpio_num = config.gpio_num;
    slot.snapshot.active_high = config.active_high;
    slot.snapshot.available = hw_ready;
    slot.snapshot.on = hw_ready ? config.initial_on : false;
    slot.snapshot.pulse_active = false;
    slot.snapshot.change_count = 0;
    slot.snapshot.last_change_ms = now_ms;
    slot.snapshot.auto_off_deadline_ms = 0;
    return hw_ready;
}

size_t ActuatorHub::channel_count() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return count_;
}

ActuatorWriteStatus ActuatorHub::SetRelayState(std::string_view id,
                                               bool on,
                                               int64_t now_ms,
                                               bool bypass_cooldown) {
    RelayChannelSnapshot notify_snapshot{};
    StateChangedCallback cb = nullptr;
    void* cb_ctx = nullptr;
    bool changed = false;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        const int idx = FindSlotLocked(id);
        if (idx < 0) {
            return ActuatorWriteStatus::kNotFound;
        }
        ChannelSlot& slot = slots_[static_cast<size_t>(idx)];
        if (!slot.snapshot.available || slot.driver == nullptr || !slot.driver->IsAvailable()) {
            slot.snapshot.available = false;
            return ActuatorWriteStatus::kUnavailable;
        }

        if (slot.snapshot.on == on) {
            // Turning off an already-off relay or setting an identical state clears any stale pulse
            // when turning off, without burning a mechanical switch cycle.
            if (!on && slot.snapshot.pulse_active) {
                slot.snapshot.pulse_active = false;
                slot.snapshot.auto_off_deadline_ms = 0;
            }
            return ActuatorWriteStatus::kOk;
        }

        if (!bypass_cooldown && slot.has_switched_once && slot.min_switch_interval_ms > 0) {
            const int64_t elapsed_ms = now_ms - slot.snapshot.last_change_ms;
            if (elapsed_ms >= 0 &&
                elapsed_ms < static_cast<int64_t>(slot.min_switch_interval_ms)) {
                return ActuatorWriteStatus::kCooldown;
            }
        }

        if (!slot.driver->WriteState(on)) {
            return ActuatorWriteStatus::kHardwareError;
        }

        slot.has_switched_once = true;
        slot.snapshot.on = on;
        slot.snapshot.pulse_active = false;
        slot.snapshot.auto_off_deadline_ms = 0;
        ++slot.snapshot.change_count;
        slot.snapshot.last_change_ms = now_ms;
        notify_snapshot = slot.snapshot;
        cb = on_changed_;
        cb_ctx = on_changed_ctx_;
        changed = true;
    }

    if (changed && cb != nullptr) {
        cb(cb_ctx, notify_snapshot);
    }
    return ActuatorWriteStatus::kOk;
}

ActuatorWriteStatus ActuatorHub::ToggleRelay(std::string_view id, int64_t now_ms) {
    bool current_on = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const int idx = FindSlotLocked(id);
        if (idx < 0) {
            return ActuatorWriteStatus::kNotFound;
        }
        current_on = slots_[static_cast<size_t>(idx)].snapshot.on;
    }
    return SetRelayState(id, !current_on, now_ms, false);
}

ActuatorWriteStatus ActuatorHub::PulseRelay(std::string_view id,
                                            uint32_t duration_ms,
                                            int64_t now_ms) {
    if (duration_ms == 0) {
        return ActuatorWriteStatus::kInvalidArgument;
    }

    RelayChannelSnapshot notify_snapshot{};
    StateChangedCallback cb = nullptr;
    void* cb_ctx = nullptr;
    bool changed = false;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        const int idx = FindSlotLocked(id);
        if (idx < 0) {
            return ActuatorWriteStatus::kNotFound;
        }
        ChannelSlot& slot = slots_[static_cast<size_t>(idx)];
        if (!slot.snapshot.available || slot.driver == nullptr || !slot.driver->IsAvailable()) {
            slot.snapshot.available = false;
            return ActuatorWriteStatus::kUnavailable;
        }

        if (!slot.snapshot.on) {
            if (slot.has_switched_once && slot.min_switch_interval_ms > 0) {
                const int64_t elapsed_ms = now_ms - slot.snapshot.last_change_ms;
                if (elapsed_ms >= 0 &&
                    elapsed_ms < static_cast<int64_t>(slot.min_switch_interval_ms)) {
                    return ActuatorWriteStatus::kCooldown;
                }
            }
            if (!slot.driver->WriteState(true)) {
                return ActuatorWriteStatus::kHardwareError;
            }
            slot.has_switched_once = true;
            slot.snapshot.on = true;
            ++slot.snapshot.change_count;
            slot.snapshot.last_change_ms = now_ms;
            changed = true;
        }
        slot.snapshot.pulse_active = true;
        slot.snapshot.auto_off_deadline_ms = now_ms + static_cast<int64_t>(duration_ms);
        notify_snapshot = slot.snapshot;
        cb = on_changed_;
        cb_ctx = on_changed_ctx_;
    }

    if (changed && cb != nullptr) {
        cb(cb_ctx, notify_snapshot);
    }
    return ActuatorWriteStatus::kOk;
}

size_t ActuatorHub::Tick(int64_t now_ms) {
    std::array<RelayChannelSnapshot, kMaxChannels> expired_notifications{};
    size_t expired_count = 0;
    StateChangedCallback cb = nullptr;
    void* cb_ctx = nullptr;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        cb = on_changed_;
        cb_ctx = on_changed_ctx_;
        for (size_t i = 0; i < count_; ++i) {
            ChannelSlot& slot = slots_[i];
            if (!slot.occupied || !slot.snapshot.pulse_active || !slot.snapshot.on) {
                continue;
            }
            if (now_ms < slot.snapshot.auto_off_deadline_ms) {
                continue;
            }
            if (slot.driver != nullptr && slot.driver->WriteState(false)) {
                slot.has_switched_once = true;
                slot.snapshot.on = false;
                slot.snapshot.pulse_active = false;
                slot.snapshot.auto_off_deadline_ms = 0;
                ++slot.snapshot.change_count;
                slot.snapshot.last_change_ms = now_ms;
                expired_notifications[expired_count++] = slot.snapshot;
            }
        }
    }

    if (cb != nullptr) {
        for (size_t i = 0; i < expired_count; ++i) {
            cb(cb_ctx, expired_notifications[i]);
        }
    }
    return expired_count;
}

size_t ActuatorHub::EmergencyAllOff(int64_t now_ms) {
    std::array<RelayChannelSnapshot, kMaxChannels> notifications{};
    size_t turned_off = 0;
    StateChangedCallback cb = nullptr;
    void* cb_ctx = nullptr;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        cb = on_changed_;
        cb_ctx = on_changed_ctx_;
        for (size_t i = 0; i < count_; ++i) {
            ChannelSlot& slot = slots_[i];
            if (!slot.occupied || slot.driver == nullptr) {
                continue;
            }
            slot.snapshot.pulse_active = false;
            slot.snapshot.auto_off_deadline_ms = 0;
            if (!slot.snapshot.on) {
                continue;
            }
            if (slot.driver->WriteState(false)) {
                slot.has_switched_once = true;
                slot.snapshot.on = false;
                ++slot.snapshot.change_count;
                slot.snapshot.last_change_ms = now_ms;
                notifications[turned_off++] = slot.snapshot;
            }
        }
    }

    if (cb != nullptr) {
        for (size_t i = 0; i < turned_off; ++i) {
            cb(cb_ctx, notifications[i]);
        }
    }
    return turned_off;
}

bool ActuatorHub::GetChannelSnapshot(std::string_view id, RelayChannelSnapshot& out) const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    const int idx = FindSlotLocked(id);
    if (idx < 0) {
        return false;
    }
    out = slots_[static_cast<size_t>(idx)].snapshot;
    return true;
}

size_t ActuatorHub::CopySnapshots(std::span<RelayChannelSnapshot> out) const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    const size_t n = std::min(count_, out.size());
    for (size_t i = 0; i < n; ++i) {
        out[i] = slots_[i].snapshot;
    }
    return n;
}

bool ActuatorHub::BuildCapabilityDescriptor(std::string_view id,
                                            ThingCapabilityDescriptor& out) const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    const int idx = FindSlotLocked(id);
    if (idx < 0) {
        return false;
    }
    const RelayChannelSnapshot& snap = slots_[static_cast<size_t>(idx)].snapshot;
    out = ThingCapabilityDescriptor{
        .id = snap.id,
        .title = snap.title,
        .unit = nullptr,
        .kind = ThingCapabilityKind::kToggle,
        .writable = snap.available,
        .confirm_required = false,
        .range = {},
    };
    return true;
}

bool ActuatorHub::ReadCapabilityValue(std::string_view id, ThingCapabilityValue& out) const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    const int idx = FindSlotLocked(id);
    if (idx < 0) {
        return false;
    }
    const RelayChannelSnapshot& snap = slots_[static_cast<size_t>(idx)].snapshot;
    out = {};
    out.kind = ThingCapabilityKind::kToggle;
    out.valid = snap.available;
    out.boolean = snap.on;
    return true;
}

ActuatorWriteStatus ActuatorHub::ApplyCapabilityValue(std::string_view id,
                                                      const ThingCapabilityValue& value,
                                                      int64_t now_ms) {
    if (!value.valid || value.kind != ThingCapabilityKind::kToggle) {
        return ActuatorWriteStatus::kInvalidArgument;
    }
    return SetRelayState(id, value.boolean, now_ms, false);
}

}  // namespace rodakos
