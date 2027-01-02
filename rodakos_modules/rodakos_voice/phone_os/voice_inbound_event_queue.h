#pragma once

#include "phone_os/voice_assistant_transport.h"

#include <algorithm>
#include <cstddef>
#include <deque>
#include <utility>

namespace rodakos {

// Bounded FIFO of transport events waiting for the assistant I/O task. A plain value: it takes
// no lock and calls nothing outside itself, so the owner keeps it under the lock that also
// guards the transport generation the events were admitted against. bytes() always equals the
// payload size of the events held, including after an allocation failure in Admit.
class VoiceInboundEventQueue {
public:
    static constexpr size_t kMaxEvents = 64;
    static constexpr size_t kMaxBytes = 128 * 1024;

    static size_t EventBytes(const VoiceInboundEvent& event) {
        return event.audio.payload.size() + event.payload.size() +
               event.failure.code.size() + event.failure.message.size();
    }

    // Audio and MCP can be lost without breaking the turn; control events cannot.
    static bool IsDroppable(const VoiceInboundEvent& event) {
        return event.type == VoiceInboundEventType::kAudio ||
               event.type == VoiceInboundEventType::kMcp;
    }

    // The owner keeps one queue in place for its lifetime; a moved-from deque would leave its
    // bytes_ behind, so neither copies nor moves are offered.
    VoiceInboundEventQueue() = default;
    VoiceInboundEventQueue(const VoiceInboundEventQueue&) = delete;
    VoiceInboundEventQueue& operator=(const VoiceInboundEventQueue&) = delete;

    // Makes room by evicting the oldest droppable event, or the oldest event when none is
    // droppable and the new one is a control event. Returns false when the new event is
    // dropped instead; droppable events evicted before that decision stay evicted. If the
    // deque cannot grow, std::bad_alloc propagates after any eviction and the event is lost.
    bool Admit(VoiceInboundEvent&& event) {
        const size_t event_bytes = EventBytes(event);
        if (event_bytes > kMaxBytes && IsDroppable(event)) {
            return false;
        }
        while (!events_.empty() &&
               (events_.size() >= kMaxEvents || bytes_ + event_bytes > kMaxBytes)) {
            auto drop = std::find_if(events_.begin(), events_.end(), IsDroppable);
            if (drop == events_.end()) {
                if (IsDroppable(event)) {
                    return false;
                }
                drop = events_.begin();
            }
            bytes_ -= std::min(bytes_, EventBytes(*drop));
            events_.erase(drop);
        }
        // Count the bytes only once the deque owns the event, so a failed block allocation
        // leaves the ledger matching the contents.
        events_.push_back(std::move(event));
        bytes_ += event_bytes;
        return true;
    }

    bool Pop(VoiceInboundEvent& event) {
        if (events_.empty()) {
            return false;
        }
        event = std::move(events_.front());
        bytes_ -= std::min(bytes_, EventBytes(event));
        events_.pop_front();
        return true;
    }

    void Clear() {
        events_.clear();
        bytes_ = 0;
    }

    template <typename Predicate>
    bool Any(Predicate predicate) const {
        return std::any_of(events_.begin(), events_.end(), predicate);
    }

    bool HasTerminal() const {
        return Any([](const VoiceInboundEvent& event) {
            return event.type == VoiceInboundEventType::kSessionFinished ||
                   event.type == VoiceInboundEventType::kError;
        });
    }

    bool CanDeferAudio() const {
        return !events_.empty() && events_.front().type == VoiceInboundEventType::kAudio &&
               events_.size() < kMaxEvents && bytes_ < kMaxBytes && !HasTerminal();
    }

    bool empty() const { return events_.empty(); }
    size_t size() const { return events_.size(); }
    size_t bytes() const { return bytes_; }

private:
    std::deque<VoiceInboundEvent> events_;
    size_t bytes_ = 0;
};

}  // namespace rodakos
