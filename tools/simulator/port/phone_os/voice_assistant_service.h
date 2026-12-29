#pragma once

#include "phone_os/voice_assistant_state.h"

namespace rodakos {
// The firmware transport owns a microphone, a network session and several workers.
// The simulator supplies the same state and shell overlay interface on a virtual timeline.
class VoiceAssistantService final : public VoiceTurnProgressProvider {
public:
    bool Init() { return true; }
    void StartDemo();
    VoiceAssistantState GetState();
    VoiceTurnProgressSnapshot GetTurnProgressSnapshot() override;
    uint32_t GetVoiceDisplayRevision() override;
    VoiceStatusLightSnapshot Light();

private:
    unsigned Stage() const;
    uint32_t start_ = 0;
    uint32_t count_ = 0;
};
}  // namespace rodakos
