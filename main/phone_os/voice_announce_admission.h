#pragma once

#include <atomic>
#include <cinttypes>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <type_traits>
#include <utility>

#include <esp_log.h>

namespace rodakos {

// One admitted voice.announce (realtime voice §8.2). Stamped once at local admission and copied
// whole through the immediate, deferred and retry paths, so no hop re-stamps its age, its order
// or the binding it was accepted under.
struct VoiceAnnounceRecord {
    uint32_t seq = 0;
    // DeviceCloudConfig::binding_epoch of the MQTT client whose authenticated command carried it.
    uint32_t binding_epoch = 0;
    // Local admission order; a later accepted announce supersedes an earlier one not yet started.
    uint32_t admission = 0;
    // Device monotonic clock. Only a local discard gate; it is never sent as a server deadline.
    int64_t admitted_us = 0;
};
static_assert(std::is_trivially_copyable_v<VoiceAnnounceRecord>);

inline constexpr int64_t kVoiceAnnounceLocalTtlUs = 30LL * 1000 * 1000;
inline constexpr uint32_t kVoiceAnnounceHandoffDelayMs = 100;
inline constexpr uint32_t kVoiceAnnounceRetryDelayMs = 250;
inline constexpr int kVoiceAnnounceMaxQueueAttempts = 40;

inline int64_t VoiceAnnounceClaimDeadline(const VoiceAnnounceRecord& record) {
    return record.admitted_us + kVoiceAnnounceLocalTtlUs;
}
inline bool IsVoiceAnnounceExpired(const VoiceAnnounceRecord& record, int64_t now_us) {
    return now_us >= VoiceAnnounceClaimDeadline(record);
}

enum class VoiceAnnounceDeferResult {
    kUnavailable,
    kDeferred,
    // Idle now: nothing was stored and the caller queues the record itself.
    kIdle,
};

// One record and a change token. The lock guards only this POD copy.
class VoiceAnnounceSlot {
public:
    void Offer(const VoiceAnnounceRecord& record) {
        std::lock_guard<std::mutex> lock(mutex_);
        record_ = record;
        attempts_ = 0;
        ++token_;
    }
    // An occupant past its claim window can never run, for example because the wake task
    // dropped its queued command when it stopped; it must not block later admissions.
    bool OfferUnlessLive(const VoiceAnnounceRecord& record, int64_t now_us, uint32_t& token) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (record_.seq != 0 && !IsVoiceAnnounceExpired(record_, now_us)) return false;
        record_ = record;
        attempts_ = 0;
        token = ++token_;
        return true;
    }
    bool Peek(VoiceAnnounceRecord& record, uint32_t& token) const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (record_.seq == 0) return false;
        record = record_;
        token = token_;
        return true;
    }
    bool Take(VoiceAnnounceRecord& record) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (record_.seq == 0) return false;
        record = record_;
        ResetLocked();
        return true;
    }
    // A later Offer changes the token, so a stale caller can neither drop nor count against it.
    bool ClearIf(uint32_t token) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (record_.seq == 0 || token_ != token) return false;
        ResetLocked();
        return true;
    }
    int RecordQueueFailure(uint32_t token) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (record_.seq == 0 || token_ != token) return -1;
        return ++attempts_;
    }

private:
    void ResetLocked() {
        record_ = {};
        ++token_;
        attempts_ = 0;
    }

    mutable std::mutex mutex_;
    VoiceAnnounceRecord record_{};
    uint32_t token_ = 0;
    int attempts_ = 0;
};

// Admission and handoff for server-initiated announce. Firmware instantiates it with
// VoiceAssistantService; host tests link the same code against the real service or a fake.
template <typename Assistant>
class VoiceAnnounceAdmission {
public:
    struct Hooks {
        std::function<int64_t()> now_us;
        std::function<bool()> music_playing;
        // Current DeviceCloudConfigService binding epoch. May take the (recursive) cloud lock.
        std::function<uint32_t()> binding_epoch;
        // Queue RunImmediate() / RunDeferred() on the task that may block on the network. The
        // queued callables capture only static objects, so queueing allocates nothing.
        std::function<bool()> queue_immediate;
        std::function<bool()> queue_deferred;
        // Restart the one-shot handoff timer that calls OnTimer().
        std::function<void(uint32_t delay_ms)> arm_timer;
    };

    explicit VoiceAnnounceAdmission(Assistant& assistant) : assistant_(assistant) {}

    // Configure once, before MQTT starts and before the Assistant can finish an interaction.
    void SetHooks(Hooks hooks) { hooks_ = std::move(hooks); }

    // MQTT worker only. Returns the ACK errorCode, empty for ok. Never waits for the session.
    std::string Admit(uint32_t seq, bool urgent, uint32_t binding_epoch) {
        uint32_t admission = next_admission_ + 1;
        if (admission == 0) admission = 1;
        const VoiceAnnounceRecord record{seq, binding_epoch, admission, hooks_.now_us()};
        ESP_LOGI(kTag, "voice.announce accepted by MQTT handler: seq=%" PRIu32 " urgent=%d",
                 seq, urgent ? 1 : 0);
        if (!urgent && hooks_.music_playing()) {
            ESP_LOGW(kTag, "voice.announce rejected: music is playing seq=%" PRIu32, seq);
            return "busy";
        }
        // A reply that is still playing (for example after a voice song request) must not make
        // the push fail: the newest record waits in the Assistant until the interaction ends.
        const auto deferred = assistant_.DeferAnnounceUnlessIdle(record);
        if (deferred == VoiceAnnounceDeferResult::kUnavailable) {
            ESP_LOGW(kTag, "voice.announce rejected: assistant is busy seq=%" PRIu32, seq);
            return "busy";
        }
        if (deferred == VoiceAnnounceDeferResult::kIdle) {
            uint32_t token = 0;
            // A live occupant means an earlier record has not reached its task yet; the single
            // wake task queue would refuse this one as well.
            const bool queued = immediate_.OfferUnlessLive(record, record.admitted_us, token) &&
                                hooks_.queue_immediate();
            ESP_LOGI(kTag, "voice.announce queue result: seq=%" PRIu32 " queued=%d",
                     seq, queued ? 1 : 0);
            if (!queued) {
                if (token != 0) immediate_.ClearIf(token);
                return "busy";
            }
        }
        next_admission_ = admission;
        // Published after the record is stored: a run that starts before this store compares
        // against an older admission and still counts as the latest.
        latest_admission_.store(admission, std::memory_order_release);
        return {};
    }

    // Assistant deferred callback; runs under the Assistant service lock. Bookkeeping only.
    void OnAssistantIdle(const VoiceAnnounceRecord& record) {
        handoff_.Offer(record);
        hooks_.arm_timer(kVoiceAnnounceHandoffDelayMs);
    }

    // Handoff timer task. The wake notification task may be busy; retry for a bounded time.
    void OnTimer() {
        VoiceAnnounceRecord record;
        uint32_t token = 0;
        if (!handoff_.Peek(record, token)) return;
        // The shared timer task never waits for the cloud lock; Run checks the binding.
        const char* discard = DiscardReason(record, false);
        if (discard != nullptr) {
            if (handoff_.ClearIf(token)) {
                ESP_LOGW(kTag, "Deferred announce discarded before handoff: seq=%" PRIu32 " reason=%s",
                         record.seq, discard);
            }
            return;
        }
        if (hooks_.queue_deferred()) return;
        const int attempts = handoff_.RecordQueueFailure(token);
        if (attempts < 0) return;
        if (attempts >= kVoiceAnnounceMaxQueueAttempts) {
            if (handoff_.ClearIf(token)) {
                ESP_LOGW(kTag, "Deferred announce dropped: seq=%" PRIu32, record.seq);
            }
            return;
        }
        hooks_.arm_timer(kVoiceAnnounceRetryDelayMs);
    }

    // Wake notification task.
    void RunImmediate() {
        VoiceAnnounceRecord record;
        if (!immediate_.Take(record)) return;
        ESP_LOGI(kTag, "voice.announce command dequeued: seq=%" PRIu32, record.seq);
        Run(record);
    }

    // Wake notification task. Runs whichever handed-off record is newest when dequeued.
    void RunDeferred() {
        VoiceAnnounceRecord record;
        if (!handoff_.Take(record)) return;
        ESP_LOGI(kTag, "Deferred announce dequeued: seq=%" PRIu32, record.seq);
        Run(record);
    }

private:
    const char* DiscardReason(const VoiceAnnounceRecord& record, bool check_binding) {
        const uint32_t latest = latest_admission_.load(std::memory_order_acquire);
        if (static_cast<int32_t>(record.admission - latest) < 0) return "superseded";
        if (IsVoiceAnnounceExpired(record, hooks_.now_us())) return "expired";
        if (check_binding && hooks_.binding_epoch() != record.binding_epoch) return "binding_changed";
        return nullptr;
    }

    // Start failures only log: the command ACK was already sent for the local admission.
    void Run(const VoiceAnnounceRecord& record) {
        const char* discard = DiscardReason(record, true);
        if (discard != nullptr) {
            ESP_LOGW(kTag, "Announce discarded: seq=%" PRIu32 " reason=%s", record.seq, discard);
            return;
        }
        const uint32_t epoch = record.binding_epoch;
        // The epoch only increases. A match after credential preparation has loaded its snapshot
        // proves that snapshot belongs to this binding; the WebSocket open rechecks it.
        if (!assistant_.StartAnnounce(record.seq, VoiceAnnounceClaimDeadline(record),
                [this, epoch]() { return hooks_.binding_epoch() == epoch; })) {
            ESP_LOGW(kTag, "Announce session did not start: seq=%" PRIu32, record.seq);
        }
    }

    static constexpr const char* kTag = "VoiceAnnounce";

    Assistant& assistant_;
    Hooks hooks_;
    // Written only by Admit on the MQTT worker.
    uint32_t next_admission_ = 0;
    std::atomic<uint32_t> latest_admission_{0};
    VoiceAnnounceSlot immediate_;
    VoiceAnnounceSlot handoff_;
};

}  // namespace rodakos
