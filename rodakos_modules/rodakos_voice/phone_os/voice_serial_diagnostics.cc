#include "phone_os/voice_serial_diagnostics.h"

#include "phone_os/audio_output_service.h"
#include "phone_os/voice_aec_diagnostic_console.h"
#include "phone_os/voice_assistant_service.h"
#include "phone_os/voice_audio_frontend.h"
#include "phone_os/voice_features.h"
#include "phone_os/voice_wake_echo_diagnostic.h"
#if RODAKOS_VOICE_HAS_LOCAL_WAKE
#include "phone_os/voice_wake_service.h"
#endif

#include <esp_log.h>

namespace rodakos {
namespace {
constexpr const char* TAG = "VoiceSerialDiag";
}  // namespace

bool HandleVoiceSerialDiagnosticCommand(const VoiceSerialDiagnosticTargets& targets,
                                        const std::string& command) {
    VoiceAudioFrontend* audio_frontend = &targets.audio_frontend;
    AudioOutputService* audio_output = &targets.audio_output;
    VoiceAssistantService* voice_assistant = &targets.voice_assistant;
    VoiceWakeService* voice_wake = targets.voice_wake;

    if (command.rfind("aec_", 0) == 0) {
        return HandleVoiceAecDiagnosticCommand(*audio_frontend, command);
    }
    if (command == "audio_replay") {
        return audio_frontend->ReplayDiagnosticAudio();
    }
    if (command == "audio_live") {
        audio_frontend->ClearDiagnosticAudio();
        ESP_LOGI(TAG, "USB diagnostic injection disabled; using physical microphones");
        return true;
    }
    if (command.rfind("wake_eval ", 0) == 0) {
        // A command override rebuilds the MultiNet graph; keep that off the serial task.
        return audio_frontend->QueueDiagnosticCommand(
            [audio_frontend, arguments = command.substr(10)]() {
                audio_frontend->StartWakeEvaluation(arguments);
            });
    }
    if (command.rfind("wake_echo ", 0) == 0) {
        return StartWakeEchoDiagnostic(*audio_output, command.substr(10), audio_frontend);
    }
#if RODAKOS_VOICE_HAS_DIAGNOSTICS && RODAKOS_VOICE_HAS_LOCAL_WAKE && RODAKOS_VOICE_HAS_WAKE_AEC
    if (command.rfind("wake_policy ", 0) == 0) {
        const std::string arg = command.substr(12);
        using Policy = VoiceWakeFrontend::DualMicPolicy;
        if (arg == "adaptive") return audio_frontend->SetWakeDualMicPolicy(Policy::kAdaptiveStrongEcho);
        if (arg == "always") return audio_frontend->SetWakeDualMicPolicy(Policy::kAlwaysOnHeadroom);
        if (arg == "espsr") return audio_frontend->SetWakeDualMicPolicy(Policy::kEspSrOnly);
        return false;
    }
    if (command.rfind("wake_filter ", 0) == 0) {
        const std::string arg = command.substr(12);
        using Mode = WakeEchoFilter::Mode;
        if (arg == "dual") return audio_frontend->SetWakeFilterMode(Mode::kDualBandComplementary);
        if (arg == "low") return audio_frontend->SetWakeFilterMode(Mode::kLowBandMaskOnly);
        return false;
    }
#endif
    if (command == "wake") {
#if RODAKOS_VOICE_HAS_LOCAL_WAKE
        if (voice_wake == nullptr) return false;
        return audio_frontend->QueueDiagnosticCommand(
            [audio_frontend, voice_assistant, voice_wake]() {
                if (voice_assistant->GetPhaseSnapshot() == VoiceAssistantPhase::kSpeaking ||
                    audio_frontend->ArmDiagnosticAudio()) {
                    voice_wake->NotifyWakeWordDetected("USB simulated wake");
                }
            });
#else
        (void)voice_wake;
        return false;
#endif
    }
    if (command == "stop") {
        return audio_frontend->QueueDiagnosticCommand([audio_frontend, voice_assistant]() {
            voice_assistant->StopInteraction();
            audio_frontend->ClearDiagnosticAudio();
        });
    }
    return audio_frontend->LoadDiagnosticAudio(command);
}

}  // namespace rodakos
