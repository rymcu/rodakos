#include "sim_board.h"
#include "phone_os/phone_services.h"
#include "phone_os/voice_assistant_service.h"
#include "phone_os/voice_status_light_service.h"
#include "phone_os/voice_wake_service.h"

#include <lvgl.h>

namespace {
using namespace rodakos;
VoiceAssistantService assistant;
VoiceStatusLightService* status_light = nullptr;

class Wake final : public VoiceWakeRuntime {
public:
    bool Init() override { return true; }
    void Deinit() override {}
    bool StartListening(std::function<void(const std::string&)>) override { listening_ = true; return true; }
    void StopListening() override { listening_ = false; }
    bool IsListening() const override { return listening_; }
    bool IsAvailable() const override { return true; }
    bool ConfigureWakeWord(const VoiceIdentityConfig&) override { return true; }
    const char* name() const override { return "SIM"; }
    const char* last_error() const override { return ""; }
private:
    bool listening_ = false;
};
}  // namespace

namespace rodakos {
VoiceWakeService::VoiceWakeService(VoiceAssistantService& service, VoiceWakeRuntime& runtime,
                                   VoiceIdentityClock clock)
    : assistant_(service), runtime_(runtime), identity_clock_(std::move(clock)) {}
VoiceWakeService::~VoiceWakeService() = default;
bool VoiceWakeService::Init() { return true; }
bool VoiceWakeService::SetEnabled(bool value) {
    enabled_ = value;
    if (value) runtime_.StartListening({});
    else runtime_.StopListening();
    return true;
}
VoiceWakeState VoiceWakeService::GetState() {
    VoiceWakeState state;
    state.runtime_available = true;
    state.enabled = enabled_;
    state.runtime_name = runtime_.name();
    state.listening = runtime_.IsListening();
    state.status = enabled_ ? VoiceWakeStatus::kListening : VoiceWakeStatus::kDisabled;
    state.voice_identity = runtime_identity_;
    return state;
}

void VoiceAssistantService::StartDemo() { start_ = lv_tick_get(); ++count_; }
unsigned VoiceAssistantService::Stage() const {
    const uint32_t elapsed = lv_tick_get() - start_;
    if (!count_ || elapsed >= 7400) return 0;
    if (elapsed < 800) return 1;
    if (elapsed < 2500) return 2;
    if (elapsed < 4200) return 3;
    return 4;
}
VoiceAssistantState VoiceAssistantService::GetState() {
    VoiceAssistantState state;
    state.initialized = true;
    state.phase = Stage() == 0 ? VoiceAssistantPhase::kIdle :
                  Stage() == 1 ? VoiceAssistantPhase::kConnecting :
                  Stage() == 4 ? VoiceAssistantPhase::kSpeaking : VoiceAssistantPhase::kListening;
    state.awaiting_reply = Stage() == 3;
    if (state.awaiting_reply) state.turn_stage = VoiceTurnStage::kThinking;
    state.transport_name = state.recorder_name = "SIM";
    return state;
}
uint32_t VoiceAssistantService::GetVoiceDisplayRevision() { return count_ * 5 + Stage(); }
VoiceTurnProgressSnapshot VoiceAssistantService::GetTurnProgressSnapshot() {
    VoiceTurnProgressSnapshot view;
    view.awaiting_reply = Stage() == 3;
    if (view.awaiting_reply) view.stage = VoiceTurnStage::kThinking;
    if (Stage() == 4) view.caption = "你好，这里是 RodakOS";
    view.revision = GetVoiceDisplayRevision();
    return view;
}
VoiceStatusLightSnapshot VoiceAssistantService::Light() {
    const auto state = GetState();
    VoiceStatusLightSnapshot view;
    view.phase = state.phase;
    view.awaiting_reply = state.awaiting_reply;
    view.user_speech = Stage() == 2;
    if (Stage() == 4) view.playback_level = static_cast<uint8_t>(lv_tick_get() / 4);
    view.interaction_starts = count_;
    return view;
}
}  // namespace rodakos

namespace simulator {
void MountVoice(Devices& devices) {
    auto& services = devices.services;
    assistant = {};
    auto& runtime = devices.Make<Wake>();
    auto& wake = devices.Make<VoiceWakeService>(assistant, runtime);
    auto& light = devices.Make<VoiceStatusLightService>(*services.lights(), [] { return assistant.Light(); });
    wake.SetEnabled(true);
    status_light = &light;
    services.SetVoiceAssistant(&assistant);
    services.SetVoiceTurnProgress(&assistant);
    services.SetVoiceWake(&wake);
    services.SetVoiceStatusLight(&light);
}
void ResetVoice() { status_light = nullptr; }
void StartVoiceDemo() { assistant.StartDemo(); }
void TickVoice() {
    if (status_light) status_light->Tick(lv_tick_get());
}
}  // namespace simulator
