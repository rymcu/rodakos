#include "phone_os/cloud_binding_coordinator.h"

#include <utility>

namespace rodakos {

namespace {

bool IsOlderEpoch(uint32_t candidate, uint32_t latest) {
    if (candidate == 0 || latest == 0) return false;
    return static_cast<int32_t>(candidate - latest) < 0;
}

void Invoke(const std::function<void()>& hook) {
    if (hook) hook();
}

}  // namespace

void CloudBindingCoordinator::SetHooks(Hooks hooks) {
    std::lock_guard<std::mutex> lock(transition_mutex_);
    hooks_ = std::move(hooks);
}

bool CloudBindingCoordinator::TryBeginOperation() {
    bool expected = false;
    return operation_in_progress_.compare_exchange_strong(
        expected, true, std::memory_order_acq_rel);
}

void CloudBindingCoordinator::EndOperation() {
    operation_in_progress_.store(false, std::memory_order_release);
}

bool CloudBindingCoordinator::IsOperationInProgress() const {
    return operation_in_progress_.load(std::memory_order_acquire);
}

bool CloudBindingCoordinator::ApplyTransition(const CloudBindingTransition& transition) {
    if (transition.kind == CloudBindingTransitionKind::kNone) {
        return false;
    }

    std::lock_guard<std::mutex> lock(transition_mutex_);
    if (IsOlderEpoch(transition.binding_epoch, last_applied_epoch_)) {
        return false;
    }

    switch (transition.kind) {
        case CloudBindingTransitionKind::kUnbound: {
            if (transition.binding_epoch != 0 &&
                transition.binding_epoch == last_applied_epoch_ &&
                last_kind_ == CloudBindingTransitionKind::kUnbound) {
                return false;
            }
            if (transition.binding_epoch != 0) {
                last_applied_epoch_ = transition.binding_epoch;
            }
            last_kind_ = CloudBindingTransitionKind::kUnbound;
            // Preserve the existing six-step teardown order outside UI and cloud locks.
            Invoke(hooks_.on_inbox_unbound);
            Invoke(hooks_.on_appearance_forget);
            Invoke(hooks_.on_stop_camera_stream);
            Invoke(hooks_.on_stop_display_stream);
            Invoke(hooks_.on_stop_voice);
            Invoke(hooks_.on_stop_mqtt);
            return true;
        }
        case CloudBindingTransitionKind::kBoundNewIdentity: {
            if (transition.binding_epoch != 0 &&
                transition.binding_epoch == last_bound_epoch_) {
                return false;
            }
            if (transition.binding_epoch != 0) {
                last_applied_epoch_ = transition.binding_epoch;
                last_bound_epoch_ = transition.binding_epoch;
            }
            last_kind_ = CloudBindingTransitionKind::kBoundNewIdentity;
            Invoke(hooks_.on_inbox_bound);
            Invoke(hooks_.on_mqtt_reconnect);
            return true;
        }
        case CloudBindingTransitionKind::kBoundSameIdentityRefresh: {
            if (transition.binding_epoch != 0) {
                last_applied_epoch_ = transition.binding_epoch;
                if (last_bound_epoch_ == 0) {
                    last_bound_epoch_ = transition.binding_epoch;
                }
            }
            last_kind_ = CloudBindingTransitionKind::kBoundSameIdentityRefresh;
            // Same-identity refresh keeps existing Inbox todos/actions intact.
            Invoke(hooks_.on_mqtt_reconnect);
            return true;
        }
        case CloudBindingTransitionKind::kNone:
            return false;
    }
    return false;
}

}  // namespace rodakos
