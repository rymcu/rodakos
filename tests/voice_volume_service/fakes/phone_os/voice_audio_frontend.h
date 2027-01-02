#pragma once

#include <functional>
#include <string>

namespace rodakos {
class VoiceAudioFrontend {
public:
    bool IsRunning() const { return false; }
    bool ReplayDiagnosticAudio() { return false; }
    void ClearDiagnosticAudio() {}
    bool QueueDiagnosticCommand(std::function<void()>) { return false; }
    void StartWakeEvaluation(const std::string&) {}
    bool LoadDiagnosticAudio(const std::string&) { return false; }
};
}  // namespace rodakos
