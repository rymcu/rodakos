#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>

namespace rodakos {

enum class CloudBindingTransitionKind : uint8_t {
    kNone = 0,
    // A newly confirmed binding or a replacement of one identity by another (A -> B).
    // Invalidates old Inbox actions/records and starts or reconnects MQTT.
    kBoundNewIdentity,
    // Same-identity token refresh or route move. Preserves Inbox records/todos and
    // triggers an explicit MQTT reconnect when initiated by a user refresh.
    kBoundSameIdentityRefresh,
    // Authoritative unbind (including server-acknowledged unbind whose local cleanup
    // still requires recovery). Runs the ordered system teardown off the UI thread.
    kUnbound,
};

struct CloudBindingTransition {
    CloudBindingTransitionKind kind = CloudBindingTransitionKind::kNone;
    uint32_t binding_epoch = 0;
    uint32_t binding_revision = 0;
};

// Owns system-level cloud binding transitions and single-flight admission for
// user-initiated cloud refresh/unbind tasks. Must be invoked from a background task
// AFTER DeviceCloudConfigService locks are released, never from LVGL UI callbacks.
class CloudBindingCoordinator {
public:
    struct Hooks {
        std::function<void()> on_inbox_unbound;
        std::function<void()> on_inbox_bound;
        std::function<void()> on_appearance_forget;
        std::function<void()> on_stop_camera_stream;
        std::function<void()> on_stop_display_stream;
        std::function<void()> on_stop_voice;
        std::function<void()> on_stop_mqtt;
        std::function<void()> on_mqtt_reconnect;
    };

    void SetHooks(Hooks hooks);

    // Single-flight admission for background Settings cloud refresh/unbind tasks.
    // Outlives SettingsApp instances so leaving and re-entering Settings cannot spawn
    // overlapping 6 KiB tasks.
    bool TryBeginOperation();
    void EndOperation();
    bool IsOperationInProgress() const;

    // Serializes and applies an authoritative transition by binding epoch.
    // Returns true when system hooks executed, false for kNone, stale epochs, or
    // duplicate delivery of the same transition.
    bool ApplyTransition(const CloudBindingTransition& transition);

private:
    Hooks hooks_;
    std::mutex transition_mutex_;
    uint32_t last_applied_epoch_ = 0;
    uint32_t last_bound_epoch_ = 0;
    CloudBindingTransitionKind last_kind_ = CloudBindingTransitionKind::kNone;
    std::atomic<bool> operation_in_progress_{false};
};

}  // namespace rodakos
