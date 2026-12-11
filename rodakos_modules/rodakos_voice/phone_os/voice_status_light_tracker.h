#pragma once

#include "phone_os/voice_assistant_state.h"

#include <cstdint>
#include <type_traits>

namespace rodakos {

// Assistant-side inputs of the status light. A plain value with no lock, clock or allocation:
// the owner passes the time and keeps it under the lock that orders it with the phase. The
// level and speech marks expire so a stalled reply or capture does not leave the light bright.
class VoiceStatusLightTracker {
public:
    static constexpr int64_t kPlaybackHoldUs = 200 * 1000;
    static constexpr int64_t kSpeechHoldUs = 300 * 1000;

    void OnInteractionStarted() { ++interaction_starts_; }
    void OnBargeIn() { ++barge_ins_; }
    void OnPlaybackFrame(uint8_t level, int64_t now_us) {
        playback_level_ = level;
        playback_at_us_ = now_us;
    }
    void OnUserSpeech(int64_t now_us) { speech_at_us_ = now_us; }

    // Writes every field this tracker owns, so a reused snapshot never keeps a stale level; a
    // mark counts while now_us is strictly inside its hold.
    void Fill(VoiceStatusLightSnapshot& snapshot, VoiceAssistantPhase phase, int64_t now_us) const {
        snapshot.user_speech = phase == VoiceAssistantPhase::kListening && speech_at_us_ != 0 &&
                               now_us - speech_at_us_ < kSpeechHoldUs;
        const bool playing = phase == VoiceAssistantPhase::kSpeaking && playback_at_us_ != 0 &&
                             now_us - playback_at_us_ < kPlaybackHoldUs;
        snapshot.playback_level = playing ? playback_level_ : 0;
        snapshot.interaction_starts = interaction_starts_;
        snapshot.barge_ins = barge_ins_;
    }

private:
    int64_t playback_at_us_ = 0;
    int64_t speech_at_us_ = 0;
    uint32_t interaction_starts_ = 0;
    uint32_t barge_ins_ = 0;
    uint8_t playback_level_ = 0;
};
static_assert(std::is_trivially_copyable_v<VoiceStatusLightTracker>);
static_assert(std::is_trivially_destructible_v<VoiceStatusLightTracker>);

}  // namespace rodakos
