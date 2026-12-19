#pragma once

#include <string>

namespace rodakos {

class AudioOutputService;
class VoiceAssistantService;
class VoiceAudioFrontend;
class VoiceWakeService;

struct VoiceSerialDiagnosticTargets {
    VoiceSerialDiagnosticTargets(VoiceAudioFrontend& frontend, AudioOutputService& output,
                                 VoiceAssistantService& assistant, VoiceWakeService& wake)
        : audio_frontend(frontend),
          audio_output(output),
          voice_assistant(assistant),
          voice_wake(&wake) {}
    VoiceSerialDiagnosticTargets(VoiceAudioFrontend& frontend, AudioOutputService& output,
                                 VoiceAssistantService& assistant,
                                 VoiceWakeService* wake = nullptr)
        : audio_frontend(frontend),
          audio_output(output),
          voice_assistant(assistant),
          voice_wake(wake) {}

    VoiceAudioFrontend& audio_frontend;
    AudioOutputService& audio_output;
    VoiceAssistantService& voice_assistant;
    VoiceWakeService* voice_wake = nullptr;
};

bool HandleVoiceSerialDiagnosticCommand(const VoiceSerialDiagnosticTargets& targets,
                                        const std::string& command);

}  // namespace rodakos
