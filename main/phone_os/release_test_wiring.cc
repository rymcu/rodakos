#include "phone_os/release_test_wiring.h"

#include "phone_os/audio_focus_service.h"
#include "phone_os/audio_service.h"
#include "phone_os/camera_service.h"
#include "phone_os/lan_onboarding_service.h"
#include "phone_os/lvgl_alloc_failure.h"
#include "phone_os/ota_update_service.h"
#include "phone_os/recording_service.h"
#include "phone_os/serial_provisioning_service.h"
#include "phone_os/unified_mqtt_service.h"
#include "phone_os/voice_assistant_service.h"
#include "phone_os/voice_lifecycle_diagnostic.h"
#include "phone_os/voice_prepare_priority_diagnostic.h"
#include "phone_os/voice_wake_service.h"
#include "phone_os/webrtc_camera_service.h"
#include "phone_os/webrtc_display_service.h"

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <cstdio>
#include <cstdlib>
#include <string>

namespace rodakos {
namespace {

constexpr const char* TAG = "ReleaseTests";

struct WiringState {
    OtaUpdateService* ota = nullptr;
    CameraService* camera = nullptr;
    WebRtcCameraService* webrtc_camera = nullptr;
    WebRtcDisplayService* webrtc_display = nullptr;
    RecordingService* recording = nullptr;
    AudioService* audio = nullptr;
    AudioFocusService* audio_focus = nullptr;
    VoiceAssistantService* voice_assistant = nullptr;
    VoiceWakeService* voice_wake = nullptr;
    UnifiedMqttService* mqtt = nullptr;
    LanOnboardingService* lan_onboarding = nullptr;
};

WiringState g_state;
VoiceLifecycleDiagnostic* g_voice_lifecycle_diagnostic = nullptr;

const char* BusyReason(void*) {
    if (g_state.ota->IsBusy()) return "ota_busy";
    if (g_state.camera->GetState().preview_running || g_state.webrtc_camera->IsRunning()) {
        return "camera_busy";
    }
    if (g_state.webrtc_display->IsRunning()) return "display_busy";
    const auto recording = g_state.recording->GetState().status;
    if (recording == RecordingStatus::kStarting || recording == RecordingStatus::kRecording ||
        recording == RecordingStatus::kStopping) {
        return "recording_busy";
    }
    if (g_state.audio->IsBusy()) return "music_busy";
    const auto focus = g_state.audio_focus->GetState();
    if (focus.active && focus.owner != "voice-assistant") return "audio_focus_busy";
    // An active assistant session is the intended three-task test target.
    return nullptr;
}

VoiceLifecycleSnapshot CollectSnapshot(void*) {
    VoiceLifecycleSnapshot snapshot;
    snapshot.tasks.assistant = xTaskGetHandle("assistant_io") != nullptr;
    snapshot.tasks.capture = xTaskGetHandle("voice_frontend") != nullptr;
    snapshot.tasks.supervisor = xTaskGetHandle("voice_wake") != nullptr;
    const auto assistant = g_state.voice_assistant->GetState();
    snapshot.assistant_stopping = assistant.stopping;
    using DiagnosticPhase = VoiceLifecycleAssistantPhase;
    switch (assistant.phase) {
        case VoiceAssistantPhase::kIdle:
            snapshot.assistant_phase = DiagnosticPhase::kIdle;
            break;
        case VoiceAssistantPhase::kConnecting:
            snapshot.assistant_phase = DiagnosticPhase::kConnecting;
            break;
        case VoiceAssistantPhase::kListening:
            snapshot.assistant_phase = DiagnosticPhase::kListening;
            break;
        case VoiceAssistantPhase::kSpeaking:
            snapshot.assistant_phase = DiagnosticPhase::kSpeaking;
            break;
        case VoiceAssistantPhase::kError:
            snapshot.assistant_phase = DiagnosticPhase::kError;
            break;
    }
    snapshot.uptime_ms = static_cast<uint64_t>(esp_timer_get_time() / 1000);
    snapshot.internal_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    snapshot.internal_min = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    snapshot.internal_largest =
        heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    snapshot.psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    snapshot.psram_largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return snapshot;
}

VoiceLifecycleWakeState ReadWakeState(void*) {
    const auto state = g_state.voice_wake->GetState();
    return VoiceLifecycleWakeState{state.enabled, state.listening};
}

void DeinitWake(void*) {
    g_state.voice_wake->Deinit();
}

bool RestartWake(void*) {
    return g_state.voice_wake->Start();
}

bool HandleLanOnboardingTestCommand(const std::string& command) {
    if (command == "discover") return g_state.lan_onboarding->StartDiscovery();
    if (command == "cancel") {
        g_state.lan_onboarding->Cancel();
        return true;
    }
    const auto snapshot = g_state.lan_onboarding->Snapshot();
    if (command == "status") {
        ESP_LOGI(TAG, "LAN onboarding status: phase=%d servers=%u code=%s message=%s",
                 static_cast<int>(snapshot.phase), static_cast<unsigned>(snapshot.servers.size()),
                 snapshot.code.c_str(), snapshot.message.c_str());
        return true;
    }
    if (command.rfind("connect ", 0) == 0) {
        const size_t index = std::strtoul(command.c_str() + 8, nullptr, 10);
        return index < snapshot.servers.size() &&
               g_state.lan_onboarding->Connect(snapshot.servers[index]);
    }
    if (command.rfind("manual ", 0) == 0) {
        char address[48] = {};
        unsigned port = 0;
        return std::sscanf(command.c_str() + 7, "%47s %u", address, &port) == 2 && port > 0 &&
               port < 65536 &&
               g_state.lan_onboarding->ConnectManual(address, static_cast<uint16_t>(port));
    }
    return false;
}

}  // namespace

void InstallReleaseTestDiagnostics(const ReleaseTestServices& services) {
    g_state.ota = &services.ota;
    g_state.camera = &services.camera;
    g_state.webrtc_camera = &services.webrtc_camera;
    g_state.webrtc_display = &services.webrtc_display;
    g_state.recording = &services.recording;
    g_state.audio = &services.audio;
    g_state.audio_focus = &services.audio_focus;
    g_state.voice_assistant = &services.voice_assistant;
    g_state.voice_wake = &services.voice_wake;
    g_state.mqtt = &services.mqtt;
    g_state.lan_onboarding = &services.lan_onboarding;

    static VoiceLifecycleDiagnostic voice_lifecycle_diagnostic({
        .busy_reason = BusyReason,
        .snapshot = CollectSnapshot,
        .wake_state = ReadWakeState,
        .deinit = DeinitWake,
        .restart = RestartWake,
        .emit = PrintVoiceLifecycleEvent,
    });
    g_voice_lifecycle_diagnostic = &voice_lifecycle_diagnostic;

    services.serial_provisioning.RegisterReleaseDiagnostic({
        .context = &voice_lifecycle_diagnostic,
        .handle_line = [](void* ctx, std::string_view line) {
            return static_cast<VoiceLifecycleDiagnostic*>(ctx)->HandleSerialLine(line);
        },
        .mutation_block_reason = [](void* ctx, std::string_view line) -> const char* {
            return static_cast<VoiceLifecycleDiagnostic*>(ctx)->BlocksSerialMutation(line)
                       ? "voice_cycle_busy"
                       : nullptr;
        },
    });
    services.serial_provisioning.RegisterReleaseDiagnostic({
        .handle_line = [](void*, std::string_view line) {
            constexpr std::string_view kLvglAllocFailPrefix =
                "RODAK_RELEASE_TEST_V1 lvgl_alloc_fail ";
            if (line.substr(0, kLvglAllocFailPrefix.size()) == kLvglAllocFailPrefix) {
                const std::string arguments(line.substr(kLvglAllocFailPrefix.size()));
                char* end = nullptr;
                const unsigned long skip = std::strtoul(arguments.c_str(), &end, 10);
                const unsigned long count =
                    end != nullptr && *end == ' ' ? std::strtoul(end + 1, nullptr, 10) : 1;
                ArmLvglAllocationFailure(static_cast<uint32_t>(skip), static_cast<uint32_t>(count));
                return true;
            }
            if (line == "RODAK_RELEASE_TEST_V1 voice_prepare_take") {
                PrintVoicePreparePrioritySnapshot();
                return true;
            }
            return false;
        },
    });
    services.serial_provisioning.SetMqttDropCallback(
        []() { return g_state.mqtt->DropTransportForTest(); });
    // 硬件验收：discover / connect <index> / manual <ipv4> <port> / cancel / status
    services.serial_provisioning.SetLanOnboardingTestCallback(HandleLanOnboardingTestCommand);
    ESP_LOGW(TAG, "RODAKOS_RELEASE_TESTS active: USB voice lifecycle diagnostic enabled");
}

void PumpReleaseTestDiagnostics() {
    if (g_voice_lifecycle_diagnostic != nullptr) {
        g_voice_lifecycle_diagnostic->Pump();
    }
}

}  // namespace rodakos
