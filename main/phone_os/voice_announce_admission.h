#pragma once

#include "phone_os/voice_assistant_service.h"

#include <array>
#include <atomic>
#include <cinttypes>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>

#include <esp_log.h>
#include <freertos/FreeRTOS.h>

namespace rodakos {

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

// Admission and handoff for server-initiated announce. Firmware instantiates it with
// VoiceAssistantService; host tests link the same code against the real service or a fake.
//
// Every queued wake-task call carries only a ticket. A record runs only from the call that
// owns its ticket, so a call the wake task dropped (for example when it stopped) can neither
// run nor block a later admission, and a stale call never consumes a replacement record.
// The spinlock guards only the fixed tables below: it never allocates, and no callback,
// hook, log or wait runs while it is held.
template <typename Assistant>
class VoiceAnnounceAdmission {
public:
    struct Hooks {
        std::function<int64_t()> now_us;
        std::function<bool()> music_playing;
        // Current DeviceCloudConfigService binding stamp. May take the (recursive) cloud lock.
        std::function<uint32_t()> binding_epoch;
        // DeviceCloudConfigService::RunIfBindingCurrent: the final announce commit runs under
        // the cloud lock only while this binding is live.
        std::function<bool(uint32_t epoch, void (*commit)(void*), void* context)> commit_if_binding;
        // Queue RunImmediate(ticket) / RunDeferred(ticket) on the task that may block on the
        // network. The queued callable captures only the ticket, so queueing allocates nothing.
        std::function<bool(uint32_t ticket)> queue_immediate;
        std::function<bool(uint32_t ticket)> queue_deferred;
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
            // The wake task queue alone decides acceptance, as before this record existed.
            // The record is stored first because the queued call may run at once.
            if (++next_immediate_ticket_ == 0) ++next_immediate_ticket_;
            const uint32_t ticket = next_immediate_ticket_;
            StoreImmediate(ticket, record);
            const bool queued = hooks_.queue_immediate(ticket);
            ESP_LOGI(kTag, "voice.announce queue result: seq=%" PRIu32 " queued=%d",
                     seq, queued ? 1 : 0);
            if (!queued) {
                TakeImmediate(ticket, nullptr);
                return "busy";
            }
        }
        next_admission_ = admission;
        // Published after the record is stored: a run that starts before this store compares
        // against an older admission and still counts as the latest.
        latest_admission_.store(admission, std::memory_order_release);
        return {};
    }

    // Called by the task that completed Assistant cleanup, after it released the service
    // lock. Bookkeeping only. A handoff older than the stored one is ignored, so two cleanups
    // finishing out of order cannot restore a replaced record.
    void OnAssistantIdle(const VoiceAnnounceRecord& record) {
        if (record.seq == 0) return;
        bool stored = false;
        {
            CriticalSection section(lock_);
            if (handoff_.ticket == 0 ||
                static_cast<int32_t>(record.admission - handoff_.record.admission) >= 0) {
                if (++next_handoff_ticket_ == 0) ++next_handoff_ticket_;
                handoff_ = {next_handoff_ticket_, record, 0};
                stored = true;
            }
        }
        if (stored) hooks_.arm_timer(kVoiceAnnounceHandoffDelayMs);
    }

    // Handoff timer task. The wake notification task may be busy; retry for a bounded time.
    void OnTimer() {
        VoiceAnnounceRecord record;
        uint32_t ticket = 0;
        {
            CriticalSection section(lock_);
            ticket = handoff_.ticket;
            record = handoff_.record;
        }
        if (ticket == 0) return;
        // The shared timer task never waits for the cloud lock; Run checks the binding.
        const char* discard = DiscardReason(record, false);
        if (discard != nullptr) {
            if (TakeHandoff(ticket, nullptr)) {
                ESP_LOGW(kTag, "Deferred announce discarded before handoff: seq=%" PRIu32 " reason=%s",
                         record.seq, discard);
            }
            return;
        }
        if (hooks_.queue_deferred(ticket)) return;
        int attempts = -1;
        {
            CriticalSection section(lock_);
            if (handoff_.ticket == ticket) attempts = ++handoff_.attempts;
        }
        if (attempts < 0) return;
        if (attempts >= kVoiceAnnounceMaxQueueAttempts) {
            if (TakeHandoff(ticket, nullptr)) {
                ESP_LOGW(kTag, "Deferred announce dropped: seq=%" PRIu32, record.seq);
            }
            return;
        }
        hooks_.arm_timer(kVoiceAnnounceRetryDelayMs);
    }

    // Wake notification task.
    void RunImmediate(uint32_t ticket) {
        VoiceAnnounceRecord record;
        if (!TakeImmediate(ticket, &record)) return;
        ESP_LOGI(kTag, "voice.announce command dequeued: seq=%" PRIu32, record.seq);
        Run(record);
    }

    // Wake notification task. A call whose ticket was replaced by a newer handoff runs nothing.
    void RunDeferred(uint32_t ticket) {
        VoiceAnnounceRecord record;
        if (!TakeHandoff(ticket, &record)) return;
        ESP_LOGI(kTag, "Deferred announce dequeued: seq=%" PRIu32, record.seq);
        Run(record);
    }

private:
    class CriticalSection {
    public:
        explicit CriticalSection(portMUX_TYPE& mux) : mux_(mux) { portENTER_CRITICAL(&mux_); }
        ~CriticalSection() { portEXIT_CRITICAL(&mux_); }
        CriticalSection(const CriticalSection&) = delete;
        CriticalSection& operator=(const CriticalSection&) = delete;

    private:
        portMUX_TYPE& mux_;
    };

    struct Entry {
        uint32_t ticket = 0;
        VoiceAnnounceRecord record{};
    };
    struct Handoff {
        uint32_t ticket = 0;
        VoiceAnnounceRecord record{};
        int attempts = 0;
    };

    // The wake task accepts a call only while it has none queued or running, and a refused
    // ticket is withdrawn at once, so at most one queued call can still be waiting to take its
    // record and it holds the newest ticket. Older entries belong to calls the task dropped;
    // replacing the oldest of three entries therefore never discards a record that can still run.
    void StoreImmediate(uint32_t ticket, const VoiceAnnounceRecord& record) {
        CriticalSection section(lock_);
        Entry* oldest = &immediate_[0];
        for (auto& entry : immediate_) {
            if (entry.ticket == 0) {
                oldest = &entry;
                break;
            }
            if (ticket - entry.ticket > ticket - oldest->ticket) oldest = &entry;
        }
        *oldest = {ticket, record};
    }

    bool TakeImmediate(uint32_t ticket, VoiceAnnounceRecord* record) {
        CriticalSection section(lock_);
        for (auto& entry : immediate_) {
            if (ticket == 0 || entry.ticket != ticket) continue;
            if (record != nullptr) *record = entry.record;
            entry = {};
            return true;
        }
        return false;
    }

    bool TakeHandoff(uint32_t ticket, VoiceAnnounceRecord* record) {
        CriticalSection section(lock_);
        if (ticket == 0 || handoff_.ticket != ticket) return false;
        if (record != nullptr) *record = handoff_.record;
        handoff_ = {};
        return true;
    }

    const char* DiscardReason(const VoiceAnnounceRecord& record, bool check_binding) {
        const uint32_t latest = latest_admission_.load(std::memory_order_acquire);
        if (static_cast<int32_t>(record.admission - latest) < 0) return "superseded";
        if (IsVoiceAnnounceExpired(record, hooks_.now_us())) return "expired";
        if (check_binding &&
            (record.binding_epoch == 0 || hooks_.binding_epoch() != record.binding_epoch)) {
            return "binding_changed";
        }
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
        // The stamp only advances. A match after credential preparation has loaded its
        // snapshot proves that snapshot belongs to this binding; open rechecks it, and the
        // final commit runs inside the binding fence.
        VoiceAnnounceCommitFence fence;
        if (hooks_.commit_if_binding) {
            fence = [this, epoch](void (*commit)(void*), void* context) {
                return hooks_.commit_if_binding(epoch, commit, context);
            };
        }
        if (!assistant_.StartAnnounce(record.seq, VoiceAnnounceClaimDeadline(record),
                [this, epoch]() { return hooks_.binding_epoch() == epoch; }, std::move(fence))) {
            ESP_LOGW(kTag, "Announce session did not start: seq=%" PRIu32, record.seq);
        }
    }

    static constexpr const char* kTag = "VoiceAnnounce";

    Assistant& assistant_;
    Hooks hooks_;
    // Written only by Admit on the MQTT worker.
    uint32_t next_admission_ = 0;
    uint32_t next_immediate_ticket_ = 0;
    std::atomic<uint32_t> latest_admission_{0};
    portMUX_TYPE lock_ = portMUX_INITIALIZER_UNLOCKED;
    std::array<Entry, 3> immediate_{};
    Handoff handoff_{};
    uint32_t next_handoff_ticket_ = 0;
};

}  // namespace rodakos
