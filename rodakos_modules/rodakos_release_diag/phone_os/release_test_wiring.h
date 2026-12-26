#pragma once

#include <cstdint>

class PhoneUi;

namespace rodakos {

class AudioFocusService;
class AudioService;
class CameraService;
class DisplayService;
class LanOnboardingService;
class OtaUpdateService;
class RecordingService;
class SerialProvisioningService;
class UnifiedMqttService;
class VoiceAssistantService;
class VoiceWakeService;
class WebRtcCameraService;
class WebRtcDisplayService;

struct ReleaseTestServices {
    OtaUpdateService& ota;
    CameraService& camera;
    WebRtcCameraService& webrtc_camera;
    WebRtcDisplayService& webrtc_display;
    RecordingService* recording = nullptr;
    AudioService& audio;
    AudioFocusService& audio_focus;
    VoiceAssistantService& voice_assistant;
    VoiceWakeService* voice_wake = nullptr;
    UnifiedMqttService& mqtt;
    LanOnboardingService* lan_onboarding = nullptr;
    SerialProvisioningService* serial_provisioning = nullptr;
    DisplayService* display_service = nullptr;
    PhoneUi* ui = nullptr;
    void* lvgl_display = nullptr;
    void (*hide_private_content)(void* context) = nullptr;
    void* hide_private_content_context = nullptr;
    void (*wake_main_loop)(void* context) = nullptr;
    void* wake_main_loop_context = nullptr;
};

struct CompactReleaseScreenMirrorConfig {
    SerialProvisioningService* serial_provisioning = nullptr;
    PhoneUi* ui = nullptr;
    void* lvgl_display = nullptr;
    void (*hide_private_content)(void* context) = nullptr;
    void* hide_private_content_context = nullptr;
    void (*wake_main_loop)(void* context) = nullptr;
    void* wake_main_loop_context = nullptr;
};

void InstallReleaseTestDiagnostics(const ReleaseTestServices& services);
void InstallCompactReleaseScreenMirror(const CompactReleaseScreenMirrorConfig& config);
void PumpReleaseTestDiagnostics();
uint32_t ReleaseTestDiagnosticWaitMs();

}  // namespace rodakos
