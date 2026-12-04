#pragma once

#include <string>

namespace rodakos {

class AudioOutputService;
class VoiceAssistantService;
class VoiceAudioFrontend;
class VoiceWakeService;

struct VoiceSerialDiagnosticTargets {
    VoiceAudioFrontend& audio_frontend;
    AudioOutputService& audio_output;
    VoiceAssistantService& voice_assistant;
    VoiceWakeService& voice_wake;
};

bool HandleVoiceSerialDiagnosticCommand(const VoiceSerialDiagnosticTargets& targets,
                                        const std::string& command);

}  // namespace rodakos
