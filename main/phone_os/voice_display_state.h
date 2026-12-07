#pragma once

#include "phone_os/voice_assistant_state.h"
#include "phone_os/voice_caption_timeline.h"
#include "phone_os/voice_turn_progress.h"

#include <cstdint>
#include <string>
#include <utility>

namespace rodakos {

// What the Shell voice overlay shows for the assistant: the latest turn.progress of the accepted
// turn, the reply caption the speaker is playing now, and a revision that increases whenever
// either may have changed. A plain value with no lock, clock or task: the service keeps it under
// its one mutex_, because the playback task advances captions in the same critical section that
// checks the clear-generation fence.
class VoiceDisplayState {
public:
    VoiceDisplayState() = default;
    // The service keeps one value in place; a copy would fork the revision readers poll.
    VoiceDisplayState(const VoiceDisplayState&) = delete;
    VoiceDisplayState& operator=(const VoiceDisplayState&) = delete;

    uint32_t revision() const { return revision_; }
    const std::string& caption_text() const { return captions_.current_text(); }
    bool caption_active() const { return captions_.active(); }

    // Only a phase change moves the revision; outside speaking the reply caption is gone.
    void OnPhaseChanged(VoiceAssistantPhase phase) {
        if (phase != VoiceAssistantPhase::kSpeaking) captions_.Reset();
        Bump();
    }

    // The reply deadline can end inside the conversation policy without an event of its own, so
    // the revision also follows the awaiting-reply value whenever a reader polls it.
    uint32_t PollRevision(bool awaiting_reply) {
        if (awaiting_reply != last_reported_awaiting_reply_) {
            last_reported_awaiting_reply_ = awaiting_reply;
            Bump();
        }
        return revision_;
    }

    // turn.accepted: the previous turn's progress no longer applies.
    void AcceptTurn() {
        stage_ = VoiceTurnStage::kNone;
        label_.clear();
        Bump();
    }

    void SetTurnProgress(VoiceTurnStage stage, std::string label) {
        stage_ = stage;
        label_ = std::move(label);
        Bump();
    }

    // output.start: follow the new epoch. Its caption shows only once the first frame is written.
    void BeginReply(uint32_t playback_epoch, std::string fallback_text) {
        captions_.Begin(playback_epoch, std::move(fallback_text));
        Bump();
    }

    bool AddCaption(uint32_t playback_epoch, uint32_t first_audio_seq, uint32_t last_audio_seq,
                    std::string text) {
        return captions_.AddCue(playback_epoch, first_audio_seq, last_audio_seq, std::move(text));
    }

    // The playback task wrote this frame. Returns true when the shown caption changed.
    bool OnFrameWritten(uint32_t playback_epoch, uint32_t audio_seq) {
        if (!captions_.Advance(playback_epoch, audio_seq)) return false;
        Bump();
        return true;
    }

    // The reply's tail drained to the speaker.
    void EndReply() {
        if (!captions_.active()) return;
        captions_.Reset();
        Bump();
    }

    // An interrupted reply takes its caption with it at once (contract section 6.2), including a
    // caption still shown after its timeline went inactive.
    void ClearCaption() {
        if (!captions_.active() && captions_.current_text().empty()) return;
        captions_.Reset();
        Bump();
    }

    // Stage and label are copied only while a reply is awaited, so neither needs clearing when
    // the turn ends; the caption only while the reply is audibly playing.
    void FillTurn(VoiceAssistantState& state, bool awaiting_reply) const {
        if (!awaiting_reply) return;
        state.turn_stage = stage_;
        state.turn_label = label_;
    }

    void Fill(VoiceTurnProgressSnapshot& snapshot, bool awaiting_reply, bool caption_visible) const {
        snapshot.awaiting_reply = awaiting_reply;
        if (awaiting_reply) {
            snapshot.stage = stage_;
            snapshot.label = label_;
        }
        if (caption_visible) snapshot.caption = captions_.current_text();
        snapshot.revision = revision_;
    }

private:
    void Bump() { ++revision_; }

    VoiceTurnStage stage_ = VoiceTurnStage::kNone;
    std::string label_;
    VoiceCaptionTimeline captions_;
    bool last_reported_awaiting_reply_ = false;
    uint32_t revision_ = 0;
};

}  // namespace rodakos
