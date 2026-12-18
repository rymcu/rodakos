#pragma once

namespace rodakos {

class AudioFocusService;
class AudioService;
class CameraService;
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
    RecordingService& recording;
    AudioService& audio;
    AudioFocusService& audio_focus;
    VoiceAssistantService& voice_assistant;
    VoiceWakeService& voice_wake;
    UnifiedMqttService& mqtt;
    LanOnboardingService* lan_onboarding = nullptr;
    SerialProvisioningService* serial_provisioning = nullptr;
};

void InstallReleaseTestDiagnostics(const ReleaseTestServices& services);
void PumpReleaseTestDiagnostics();

}  // namespace rodakos
