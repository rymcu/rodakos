#include "phone_os/voice_serial_diagnostics.h"

#include "phone_os/audio_output_service.h"
#include "phone_os/voice_aec_diagnostic_console.h"
#include "phone_os/voice_assistant_service.h"
#include "phone_os/voice_audio_frontend.h"
#include "phone_os/voice_features.h"
#if defined(ESP_PLATFORM) && RODAKOS_VOICE_HAS_DIAGNOSTICS && RODAKOS_VOICE_HAS_DUAL_MIC_DUCK
#include "phone_os/voice_dual_mic_sidechannel.h"
#endif
#include "phone_os/voice_wake_echo_diagnostic.h"
#if RODAKOS_VOICE_HAS_LOCAL_WAKE
#include "phone_os/voice_wake_service.h"
#endif

#include <cstdio>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <inttypes.h>

namespace rodakos {
namespace {
constexpr const char* TAG = "VoiceSerialDiag";

const char* ReplayStatus(VoiceReplayStatus status) {
    switch (status) {
        case VoiceReplayStatus::kComplete: return "complete";
        case VoiceReplayStatus::kCancelled: return "cancelled";
        case VoiceReplayStatus::kBusy: return "busy";
        case VoiceReplayStatus::kFocusBusy: return "focus_busy";
        case VoiceReplayStatus::kNoMemory: return "no_memory";
        case VoiceReplayStatus::kEncodeError: return "encode_error";
        case VoiceReplayStatus::kDecodeError: return "decode_error";
        case VoiceReplayStatus::kOutputError: return "output_error";
        case VoiceReplayStatus::kTaskError: return "task_error";
        case VoiceReplayStatus::kRunning: return "running";
        default: return "idle";
    }
}

void PrintVoiceReplayResult(const VoiceReplayStats& s) {
    std::fprintf(stdout,
        "RODAK_VOICE_DIAG_RESULT {\"mode\":\"%s\",\"status\":\"%s\",\"submitted\":%" PRIu32
        ",\"written\":%" PRIu32 ",\"rx_drops\":%" PRIu32 ",\"playback_drops\":%" PRIu32
        ",\"underruns\":%" PRIu32 ",\"reprimes\":%" PRIu32
        ",\"rx_queue_age_max_us\":%" PRIu32 ",\"decode_max_us\":%" PRIu32
        ",\"speaker_write_max_us\":%" PRIu32 "}\n",
        s.mode == VoiceReplayMode::kBurst ? "burst" : "jitter", ReplayStatus(s.status),
        s.submitted, s.written, s.rx_drops, s.playback_drops, s.underruns, s.reprimes,
        s.rx_queue_age_max_us, s.decode_max_us, s.speaker_write_max_us);
    std::fflush(stdout);
}

void PrintVoiceStartup(const VoiceStartupMilestones& s) {
    using M = VoiceStartupMilestones;
    const char* path = "unknown";
    switch (s.credential_path) {
        case VoiceCredentialPath::kCached: path = "cached"; break;
        case VoiceCredentialPath::kWaitedForRefresh: path = "waited"; break;
        case VoiceCredentialPath::kRefreshed: path = "refreshed"; break;
        default: break;
    }
    std::fprintf(stdout,
        "RODAK_VOICE_STARTUP {\"generation\":%" PRIu32 ",\"transport_generation\":%" PRIu32
        ",\"credential_path\":\"%s\",\"accepted_ms\":%" PRIu32 ",\"capture_ready_ms\":%" PRIu32
        ",\"credential_ready_ms\":%" PRIu32 ",\"transport_connected_ms\":%" PRIu32
        ",\"session_ready_ms\":%" PRIu32 ",\"first_audio_rx_ms\":%" PRIu32
        ",\"first_codec_write_ms\":%" PRIu32
        ",\"internal_free_bytes\":%zu,\"psram_free_bytes\":%zu}\n",
        s.generation, s.transport_generation, path, s.ms[M::kAccepted], s.ms[M::kCaptureReady],
        s.ms[M::kCredentialReady], s.ms[M::kTransportConnected], s.ms[M::kSessionReady],
        s.ms[M::kFirstAudioRx], s.ms[M::kFirstCodecWrite],
        static_cast<size_t>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
        static_cast<size_t>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
    std::fflush(stdout);
}
}  // namespace

bool HandleVoiceSerialDiagnosticCommand(const VoiceSerialDiagnosticTargets& targets,
                                        const std::string& command) {
    VoiceAudioFrontend* audio_frontend = &targets.audio_frontend;
    AudioOutputService* audio_output = &targets.audio_output;
    VoiceAssistantService* voice_assistant = &targets.voice_assistant;
    VoiceWakeService* voice_wake = targets.voice_wake;

    if (command == "voice_diag startup") {
        PrintVoiceStartup(voice_assistant->GetStartupMilestones());
        return true;
    }
#if defined(ESP_PLATFORM) && RODAKOS_VOICE_HAS_DIAGNOSTICS && RODAKOS_VOICE_HAS_DUAL_MIC_DUCK
    if (command == "voice_diag dual_mic_bench") {
        if (audio_frontend->IsRunning() ||
            voice_assistant->GetPhaseSnapshot() != VoiceAssistantPhase::kIdle) {
            return false;
        }
        VoiceDualMicSidechannel::BenchmarkResult result{};
        if (!VoiceDualMicSidechannel::RunSilentBenchmark(result)) return false;
        std::fprintf(stdout,
            "RODAK_DUAL_MIC_BENCH {\"state_bytes\":%" PRIu32
            ",\"in_dram\":%s,\"hot_in_dram\":%s"
            ",\"warm_blocks\":%" PRIu32 ",\"warm_cpu_blocks\":%" PRIu32
            ",\"warm_mean_cpu_us\":%" PRIu32 ",\"warm_max_cpu_us\":%" PRIu32
            ",\"warm_cpu_ge_350us\":%" PRIu32
            ",\"warm_evidence_hops\":%" PRIu32 ",\"warm_candidates\":%" PRIu32
            ",\"cold_blocks\":%" PRIu32 ",\"cold_cpu_blocks\":%" PRIu32
            ",\"cold_mean_cpu_us\":%" PRIu32 ",\"cold_max_cpu_us\":%" PRIu32
            ",\"cold_cpu_ge_350us\":%" PRIu32
            ",\"cold_evidence_hops\":%" PRIu32 ",\"cold_candidates\":%" PRIu32 "}\n",
            result.state_bytes,
            result.in_dram ? "true" : "false",
            result.hot_in_dram ? "true" : "false",
            result.warm_blocks, result.warm_cpu_blocks, result.warm_mean_cpu_us,
            result.warm_max_cpu_us, result.warm_cpu_ge_350us,
            result.warm_evidence_hops, result.warm_candidates,
            result.cold_blocks, result.cold_cpu_blocks, result.cold_mean_cpu_us,
            result.cold_max_cpu_us, result.cold_cpu_ge_350us,
            result.cold_evidence_hops, result.cold_candidates);
        std::fflush(stdout);
        return true;
    }
#endif
    if (command == "voice_diag jitter" || command == "voice_diag burst") {
        const auto mode = command == "voice_diag burst" ? VoiceReplayMode::kBurst : VoiceReplayMode::kJitter;
        return voice_assistant->StartPlaybackDiagnostic(mode, PrintVoiceReplayResult) ==
               VoiceReplayStatus::kRunning;
    }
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
        if (voice_assistant->RequestPlaybackDiagnosticStop()) return true;
        return audio_frontend->QueueDiagnosticCommand([audio_frontend, voice_assistant]() {
            voice_assistant->StopInteraction();
            audio_frontend->ClearDiagnosticAudio();
        });
    }
    return audio_frontend->LoadDiagnosticAudio(command);
}

}  // namespace rodakos
