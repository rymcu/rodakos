#pragma once

// Test TUs include this header under `#define private public` with only these
// standard headers pre-included; adding <algorithm> or <optional> here breaks them.
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <utility>

namespace rodakos {

struct MqttOutboundQueueLimits {
    static constexpr size_t kMaxPublications = 8;
    static constexpr size_t kMaxPublicationBytes = 128 * 1024;
    static constexpr size_t kMaxReceipts = 8;
};

// Bounded command-output and effect-receipt FIFOs plus the single SDK wakeup
// they share. It holds no lock: every call runs under the owner's MQTT state
// lock. Copying or moving would split the deque from its byte total.
template <typename Publication, typename Receipt>
class MqttOutboundQueue {
public:
    enum class Admission { kAccepted, kCountLimit, kByteLimit, kWakeupUnavailable };

    MqttOutboundQueue() = default;
    MqttOutboundQueue(const MqttOutboundQueue&) = delete;
    MqttOutboundQueue& operator=(const MqttOutboundQueue&) = delete;
    MqttOutboundQueue(MqttOutboundQueue&&) = delete;
    MqttOutboundQueue& operator=(MqttOutboundQueue&&) = delete;

    // The count limit is reported first so a queue full on both budgets keeps
    // one stable diagnostic reason.
    Admission CheckPublicationBudget(size_t payload_bytes) const {
        if (publications_.size() >= MqttOutboundQueueLimits::kMaxPublications) {
            return Admission::kCountLimit;
        }
        if (payload_bytes > MqttOutboundQueueLimits::kMaxPublicationBytes - publication_bytes_) {
            return Admission::kByteLimit;
        }
        return Admission::kAccepted;
    }

    // The byte total is raised only after push_back succeeds, and both are
    // rolled back when the wakeup cannot be posted.
    template <typename Dispatch>
    Admission PushPublication(Publication&& publication, Dispatch&& dispatch) {
        const Admission budget = CheckPublicationBudget(publication.payload.size());
        if (budget != Admission::kAccepted) return budget;
        publications_.push_back(std::move(publication));
        publication_bytes_ += publications_.back().payload.size();
        if (!ScheduleWakeup(std::forward<Dispatch>(dispatch))) {
            publication_bytes_ -= publications_.back().payload.size();
            publications_.pop_back();
            return Admission::kWakeupUnavailable;
        }
        return Admission::kAccepted;
    }

    bool PopPublication(Publication& publication) {
        if (publications_.empty()) return false;
        publication = std::move(publications_.front());
        publications_.pop_front();
        publication_bytes_ -= publication.payload.size();
        return true;
    }

    bool receipts_full() const {
        return receipts_.size() >= MqttOutboundQueueLimits::kMaxReceipts;
    }

    template <typename Dispatch>
    bool PushReceipt(Receipt&& receipt, Dispatch&& dispatch) {
        if (receipts_full()) return false;
        receipts_.push_back(std::move(receipt));
        if (!ScheduleWakeup(std::forward<Dispatch>(dispatch))) {
            receipts_.pop_back();
            return false;
        }
        return true;
    }

    bool PopReceipt(Receipt& receipt) {
        if (receipts_.empty()) return false;
        receipt = std::move(receipts_.front());
        receipts_.pop_front();
        return true;
    }

    // Producers share one in-flight SDK event; a later producer rides on it.
    template <typename Dispatch>
    bool ScheduleWakeup(Dispatch&& dispatch) {
        if (wakeup_pending_) return true;
        if (!dispatch()) return false;
        wakeup_pending_ = true;
        return true;
    }

    // The SDK consumed the wakeup; a producer racing the drain posts the next.
    void OnWakeupConsumed() { wakeup_pending_ = false; }
    // The wakeup belongs to one SDK client's lifetime, not to an epoch.
    void ResetWakeup() { wakeup_pending_ = false; }

    // Payloads are scoped to a connection epoch; the wakeup survives the epoch.
    void ClearPayloads() {
        receipts_.clear();
        publications_.clear();
        publication_bytes_ = 0;
    }

    bool wakeup_pending() const { return wakeup_pending_; }
    size_t publication_count() const { return publications_.size(); }
    size_t publication_bytes() const { return publication_bytes_; }
    size_t receipt_count() const { return receipts_.size(); }
    const std::deque<Publication>& publications() const { return publications_; }

private:
    std::deque<Receipt> receipts_;
    std::deque<Publication> publications_;
    size_t publication_bytes_ = 0;
    bool wakeup_pending_ = false;
};

// Reliable (QoS1) publish bookkeeping. PUBACK can arrive on the SDK task before
// the enqueueing thread records its message id, so recent PUBLISHED events are
// kept with a sequence that stays monotonic across client detach.
class MqttReliablePublishTracker {
public:
    static constexpr size_t kRecentEvents = 4;

    struct Pending {
        uint32_t client_generation = 0;
        int message_id = -1;
        bool acknowledged = false;
        std::string topic;
        std::string payload;
    };

    MqttReliablePublishTracker() = default;
    MqttReliablePublishTracker(const MqttReliablePublishTracker&) = delete;
    MqttReliablePublishTracker& operator=(const MqttReliablePublishTracker&) = delete;
    MqttReliablePublishTracker(MqttReliablePublishTracker&&) = delete;
    MqttReliablePublishTracker& operator=(MqttReliablePublishTracker&&) = delete;

    // Returns true when the tracked publish was acknowledged and its waiter must wake.
    bool OnPublished(uint32_t client_generation, int message_id) {
        const uint64_t sequence = ++sequence_;
        recent_[next_recent_] = {client_generation, sequence, message_id};
        next_recent_ = (next_recent_ + 1) % recent_.size();
        if (IsTracking(client_generation, message_id)) {
            pending_.acknowledged = true;
            return true;
        }
        return false;
    }

    // Returns true when the SDK expired the tracked publish and its waiter must wake.
    bool OnDeleted(uint32_t client_generation, int message_id) {
        if (!IsTracking(client_generation, message_id)) return false;
        ClearPending();
        return true;
    }

    uint64_t sequence() const { return sequence_; }

    bool AcknowledgedSince(uint32_t client_generation, int message_id,
                           uint64_t sequence_before) const {
        for (const Event& event : recent_) {
            if (event.client_generation == client_generation && event.message_id == message_id &&
                event.sequence > sequence_before) {
                return true;
            }
        }
        return false;
    }

    bool IsTracking(uint32_t client_generation, int message_id) const {
        return pending_.client_generation == client_generation &&
               pending_.message_id == message_id;
    }
    const Pending& pending() const { return pending_; }
    void Track(uint32_t client_generation, int message_id, bool acknowledged,
               const std::string& topic, const std::string& payload) {
        pending_ = {client_generation, message_id, acknowledged, topic, payload};
    }
    void ClearPending() { pending_ = {}; }

    // Message ids are only unique within one client. The sequence is kept so a
    // pre-detach snapshot can never match an event from the next client.
    void ResetOnDetach() {
        recent_ = {};
        pending_ = {};
    }

private:
    struct Event {
        uint32_t client_generation = 0;
        uint64_t sequence = 0;
        int message_id = -1;
    };

    uint64_t sequence_ = 0;
    std::array<Event, kRecentEvents> recent_ = {};
    size_t next_recent_ = 0;
    Pending pending_;
};

}  // namespace rodakos
