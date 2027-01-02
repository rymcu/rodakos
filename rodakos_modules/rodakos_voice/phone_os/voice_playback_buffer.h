#pragma once

#include "phone_os/pcm_level_meter.h"
#include "phone_os/voice_playback_queue.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace rodakos {

// Speaker hand-off between the assistant I/O and playback tasks: the decoded-frame queue, the
// clear-generation fence that keeps a write finishing after a barge-in from counting, and the
// drain deadline of the audio already in DMA. A plain value with no lock, clock or task: the
// service keeps it under its one mutex_ together with the interrupt, follow-up and caption
// state, because a barge-in clears all of them in one critical section.
class VoicePlaybackBuffer {
public:
    // Margin for the frames still in DMA after the last write returns.
    static constexpr int64_t kDrainMarginUs = 20 * 1000;
    // A reply's queued tail never holds the speaker longer than this after output.stop.
    static constexpr int64_t kMaxDrainUs = 2 * 1000 * 1000;

    // Per-reply diagnostics, reset at speaking start and logged at its end. Unlike the rest of
    // this object, only write_failures is read or written under mutex_: the I/O task, the only
    // other user, updates the decode counters and the O(960) level scan outside the lock.
    struct Stats {
        uint64_t decoded_pcm_bytes = 0;
        uint32_t audio_events = 0;
        uint32_t decoded_frames = 0;
        uint32_t write_failures = 0;
        PcmLevelMeter level;

        void Reset() {
            audio_events = 0;
            decoded_frames = 0;
            decoded_pcm_bytes = 0;
            write_failures = 0;
            level.Reset();
        }
    };

    // What the playback task takes in one locked step before writing outside the lock.
    struct Claim {
        bool running = false;
        bool has_frame = false;
        bool end_pending = false;
        int64_t deadline_us = 0;
        uint32_t clear_generation = 0;
    };

    explicit VoicePlaybackBuffer(size_t max_frames) : queue_(max_frames) {}
    // The service keeps one buffer in place; a copy would split the fence from the queue.
    VoicePlaybackBuffer(const VoicePlaybackBuffer&) = delete;
    VoicePlaybackBuffer& operator=(const VoicePlaybackBuffer&) = delete;

    // Time the speaker still needs before closing: a deadline already passed still waits the
    // margin, and a stale or runaway deadline is capped.
    static int64_t RemainingDrainUs(int64_t deadline_us, int64_t now_us) {
        return std::clamp(deadline_us - now_us + kDrainMarginUs, int64_t{0}, kMaxDrainUs);
    }

    bool running() const { return running_; }
    void set_running(bool running) { running_ = running; }
    bool writing() const { return writing_; }
    bool end_pending() const { return end_pending_; }
    bool failed() const { return failed_; }
    int64_t deadline_us() const { return deadline_us_; }
    uint32_t clear_generation() const { return clear_generation_; }
    size_t queued_frames() const { return queue_.size(); }
    bool queue_empty() const { return queue_.empty(); }
    void SwapQueue(VoicePlaybackQueue& other) noexcept { queue_.Swap(other); }

    void ClearDeadline() { deadline_us_ = 0; }
    void ClearFailure() { failed_ = false; }
    void MarkEndPending() { end_pending_ = true; }

    // output.start of a new reply: a stop still draining no longer ends this one.
    void BeginReply() {
        stats.Reset();
        end_pending_ = false;
    }

    // Drops queued audio and moves the fence, so the frame in flight no longer counts.
    void Clear() {
        queue_.Clear();
        end_pending_ = false;
        ++clear_generation_;
    }

    // A full queue keeps what it holds, because dropping it would skip words the listener is
    // about to hear; the new frame counts as a write failure instead.
    bool Enqueue(VoicePlaybackQueue::Frame&& frame) {
        if (queue_.Push(std::move(frame))) return true;
        ++stats.write_failures;
        return false;
    }

    Claim ClaimNext(VoicePlaybackQueue::Frame& frame) {
        Claim claim;
        claim.running = running_;
        if (running_) {
            claim.has_frame = queue_.Pop(frame);
            writing_ = claim.has_frame;
            claim.clear_generation = clear_generation_;
            claim.end_pending = end_pending_;
            claim.deadline_us = deadline_us_;
        }
        return claim;
    }

    // Ends the write of a claimed frame. Returns whether it counts: written, and no clear came
    // between the claim and now. A failed write flags the I/O task, because cleanup joins the
    // playback task and so it cannot end the interaction itself.
    bool FinishWrite(bool written, uint32_t claimed_generation) {
        writing_ = false;
        if (claimed_generation != clear_generation_) return false;
        if (!written) {
            ++stats.write_failures;
            failed_ = true;
        }
        return written;
    }

    // Abandons an unwritten claimed frame after a cancel or clear without
    // flagging a playback write failure.
    void AbandonWrite() { writing_ = false; }

    // The playback task is leaving; no frame of it is in flight any more.
    void ReleaseWriter() { writing_ = false; }

    void ExtendDeadline(int frame_duration_ms, int64_t now_us) {
        deadline_us_ = std::max(deadline_us_, now_us) + static_cast<int64_t>(frame_duration_ms) * 1000;
    }

    int64_t TakeDeadline() {
        const int64_t deadline_us = deadline_us_;
        deadline_us_ = 0;
        return deadline_us;
    }

    // The drained reply may close only when nothing was queued meanwhile and no barge-in is
    // waiting; the interrupt path then owns the clear.
    bool CompleteDrain(bool interrupt_waiting) {
        if (!running_ || !end_pending_ || !queue_.empty() || interrupt_waiting) {
            return false;
        }
        end_pending_ = false;
        deadline_us_ = 0;
        return true;
    }

    bool TakeFailure() {
        if (!failed_) return false;
        failed_ = false;
        return true;
    }

    bool Idle() const { return !running_ || (queue_.empty() && !writing_); }

    bool TailActive(int64_t now_us) const {
        return !queue_.empty() || writing_ || deadline_us_ > now_us;
    }

    Stats stats;

private:
    VoicePlaybackQueue queue_;
    int64_t deadline_us_ = 0;
    uint32_t clear_generation_ = 0;
    bool running_ = false;
    bool writing_ = false;
    bool end_pending_ = false;
    bool failed_ = false;
};

}  // namespace rodakos
