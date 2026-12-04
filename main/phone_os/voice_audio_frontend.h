#pragma once

#include "phone_os/voice_recorder_service.h"
#include "phone_os/voice_pcm_assembler.h"
#include "phone_os/voice_aec_diagnostic_capture.h"
#include "phone_os/voice_wake_service.h"
#include "phone_os/task-retirement.h"
#include "phone_os/voice_afe_observation.h"
#include "phone_os/voice_wake_frontend.h"
#include "phone_os/voice_mic_selector.h"
#include "phone_os/voice_input_power_history.h"

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <esp_mn_iface.h>
#include <model_path.h>
#include <esp_afe_sr_iface.h>

namespace rodakos {

class AudioCodecInput;

class VoiceAudioFrontend final : public VoiceWakeRuntime, public VoiceRecorderService {
public:
    explicit VoiceAudioFrontend(AudioCodecInput& input);
    ~VoiceAudioFrontend() override;

    bool Init() override;
    void Deinit() override;

    bool StartListening(std::function<void(const std::string&)> on_wake_word) override;
    void StopListening() override;
    void PrepareForAssistantHandoff() override;
    bool IsListening() const override;
    bool IsAvailable() const override { return true; }
    bool ConfigureWakeWord(const VoiceIdentityConfig& config) override;

    bool Start(const VoiceRecorderConfig& config) override;
    void Stop() override;
    bool IsRunning() const override;
    bool PopFrame(VoicePcmFrame& frame) override;

    // Production voice.announce tickets share the internal-stack wake_notify worker
    // because starting a session reads NVS and opens sockets with lwIP pre-init.
    bool SubmitAnnounceWork(std::function<void()> task);
    // USB diagnostics reuse the internal-stack worker because voice startup accesses NVS.
    bool QueueDiagnosticCommand(std::function<void()> command);
    bool LoadDiagnosticAudio(const std::string& command);
    bool ArmDiagnosticAudio();
    // Arguments `<threshold_permille> <lead_ms>[ <pinyin command>]`: feeds lead_ms of low
    // dither and then the loaded diagnostic audio to the wake recognizer in place of the
    // microphone, logging every match with its probability. No session opens; threshold
    // and command are restored when the audio is exhausted or listening stops.
    bool StartWakeEvaluation(const std::string& arguments);
    bool ReplayDiagnosticAudio();
    void ClearDiagnosticAudio();
    bool ArmAecDiagnosticCapture(uint32_t duration_ms = 6000);
    void StopAecDiagnosticCapture();
    bool ClearAecDiagnosticCapture();
    VoiceAecDiagnosticCapture::Status GetAecDiagnosticCaptureStatus() const;
    bool ReadAecDiagnosticCaptureChunk(uint8_t channel, size_t offset, size_t count,
                                       std::string& hex) const;

    const char* name() const override { return "esp-sr-multinet"; }
    const char* last_error() const override { return last_error_.c_str(); }
    std::string LastErrorSnapshot() const override;

private:
    enum class Mode {
        kIdle,
        kWakeOnly,
        kConversation,
    };
    enum class NotificationWorkKind {
        kNone,
        kAnnounce,
        kDiagnostic,
    };

    static void CaptureTaskEntry(void* arg);
    static void AfeFetchTaskEntry(void* arg);
    static void WakeNotificationTaskEntry(void* arg);

    bool InitModelLocked();
    void ReleaseWakeModelLocked();
    void ReleaseModelLocked();
    bool EnsureCaptureTaskLocked();
    bool EnsureWakeNotificationTaskLocked();
    bool QueueNotificationWork(std::function<void()> work, NotificationWorkKind kind);
    bool EnsureInputForMode(Mode mode);
    void CaptureTask();
    bool StartAfe(uint32_t generation);
    void StopAfe();
    void AfeFetchTask();
    void InvalidateAfeContinuityLocked();
    void FeedWakeSamples(const std::vector<int16_t>& tdm, std::vector<int16_t>& selected,
                         uint32_t generation);
    void ProcessWakeSamples(std::vector<int16_t>& samples, uint32_t generation);
    // `injected` means FeedWakeSamples already replaced the microphone with the clip.
    void ProcessWakeSamples(std::vector<int16_t>& samples, uint32_t generation, uint32_t epoch,
                            bool injected);
    void StartWakeFrontendLocked();
    void StopListeningStateLocked();
    void CleanWakeWindowLocked();
    void TrackWakeWindowLocked(const std::vector<int16_t>& samples, esp_mn_state_t state);
    bool ApplyWakeCommandLocked(const std::string& command);
    void ReplaceWithEvaluationAudioLocked(std::vector<int16_t>& samples);
    void RecordWakeEvaluationLocked(esp_mn_state_t state);
    void FinishWakeEvaluationLocked(const char* reason);
    void ProcessConversationSamples(const int16_t* samples, size_t count, uint32_t generation,
                                    bool vad_valid, bool vad_speech);
    void SelectMainMicrophone(const std::vector<int16_t>& input, std::vector<int16_t>& output);
    void RecordConversationInputPowerLocked(const std::vector<int16_t>& samples, int64_t read_end_us);
    size_t ResolveReadSamples(Mode mode) const;
    void SetErrorLocked(const char* error);

    AudioCodecInput& input_;
    VoiceAecDiagnosticCapture aec_diagnostic_capture_;
    SemaphoreHandle_t lifecycle_mutex_ = nullptr;
    bool deinitializing_ = false;
    mutable SemaphoreHandle_t mutex_ = nullptr;
    TaskRetirementOwner capture_retirement_owner_;
    TaskRetirementTicket capture_retirement_ticket_;
    TaskHandle_t task_ = nullptr;
    TaskHandle_t wake_notification_task_ = nullptr;
    bool wake_notification_stopping_ = false;
    bool wake_notification_active_ = false;
    bool wake_notification_pending_ = false;
    std::function<void(const std::string&)> pending_wake_callback_;
    std::function<void()> pending_notification_work_;
    NotificationWorkKind pending_notification_work_kind_ = NotificationWorkKind::kNone;
    int16_t* diagnostic_audio_ = nullptr;
    size_t diagnostic_audio_samples_ = 0;
    size_t diagnostic_audio_loaded_ = 0;
    size_t diagnostic_audio_position_ = 0;
    bool diagnostic_audio_active_ = false;
    bool wake_evaluation_active_ = false;
    bool wake_evaluation_command_override_ = false;
    // Set when the evaluation feeds the clip through the wake AEC/AGC frontend.
    bool wake_evaluation_frontend_ = false;
    // Gain of the live microphone added to the injected clip, Q12; 0 disables the echo mix.
    int32_t wake_evaluation_echo_q12_ = 0;
    // Advances whenever an evaluation starts or finishes.
    uint32_t wake_evaluation_epoch_ = 0;
    unsigned wake_evaluation_threshold_permille_ = 0;
    size_t wake_evaluation_lead_samples_ = 0;
    size_t wake_evaluation_fed_samples_ = 0;
    uint32_t wake_evaluation_dither_ = 0;
    size_t wake_evaluation_detections_ = 0;
    size_t wake_evaluation_timeouts_ = 0;
    std::string pending_wake_word_;
    uint32_t pending_wake_generation_ = 0;
    bool initialized_ = false;
    bool task_running_ = false;
    bool input_open_ = false;
    bool conversation_starting_ = false;
    bool wake_handoff_pending_ = false;
    Mode mode_ = Mode::kIdle;
    VoiceRecorderConfig recorder_config_;
    std::function<void(const std::string&)> on_wake_word_;
    std::deque<VoicePcmFrame> frames_;
    VoicePcmAssembler conversation_assembler_;
    srmodel_list_t* models_ = nullptr;
    esp_mn_iface_t* multinet_ = nullptr;
    model_iface_data_t* multinet_data_ = nullptr;
    bool wake_model_ready_ = false;
    size_t wake_chunk_samples_ = 0;
    VoiceWakeFrontend wake_frontend_;
    std::vector<int16_t> wake_frontend_output_;
    std::vector<int16_t> wake_chunk_buffer_;
    size_t wake_window_samples_ = 0;
    size_t wake_silent_samples_ = 0;
    int64_t wake_noise_energy_q8_ = 0;
    uint32_t wake_realignments_ = 0;
    uint32_t wake_generation_ = 0;
    std::string last_error_;
    VoiceIdentityConfig wake_identity_ = DefaultVoiceIdentityConfig();
    VoiceMicSelector mic_selector_;
    VoiceInputPowerHistory conversation_input_power_;
    const esp_afe_sr_iface_t* afe_iface_ = nullptr;
    esp_afe_sr_data_t* afe_data_ = nullptr;
    TaskHandle_t afe_fetch_task_ = nullptr;
    bool afe_fetch_stopping_ = false;
    uint32_t conversation_generation_ = 0;
    uint32_t afe_generation_ = 0;
    bool afe_feed_active_ = false;
    bool afe_feed_started_ = false;
    size_t afe_fetch_bytes_ = 0;
    size_t afe_feed_max_bytes_ = 0;
    size_t afe_capacity_bytes_ = 0;
    size_t afe_credit_bytes_ = 0;
    size_t afe_uncertain_bytes_ = 0;
    bool afe_resync_pending_ = false;
    uint32_t afe_stream_epoch_ = 0;
    unsigned afe_feed_calls_ = 0;
    unsigned afe_feed_returns_ = 0;
    unsigned afe_feed_errors_ = 0;
    int64_t afe_started_us_ = 0;
    AfeProducerDiagnostics afe_producer_diagnostics_;
};

}  // namespace rodakos
