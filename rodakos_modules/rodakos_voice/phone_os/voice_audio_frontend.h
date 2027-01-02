#pragma once

#include "phone_os/voice_features.h"
#include "phone_os/voice_recorder_service.h"
#include "phone_os/voice_pcm_assembler.h"
#include "phone_os/voice_conversation_output_mixer.h"
#include "phone_os/voice_aec_diagnostic_capture.h"
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
#include "phone_os/voice_diagnostic_audio_buffer.h"
#include "phone_os/voice_wake_evaluator.h"
#if RODAKOS_VOICE_HAS_WAKE_AEC
#include "phone_os/wake_echo_onset.h"
#endif
#endif
#include "phone_os/voice_wake_service.h"
#include "phone_os/task-retirement.h"
#include "phone_os/voice_afe_observation.h"
#if RODAKOS_VOICE_HAS_LOCAL_WAKE
#include "phone_os/voice_wake_frontend.h"
#endif
#include "phone_os/voice_mic_selector.h"
#include "phone_os/voice_input_power_history.h"
#if RODAKOS_VOICE_HAS_DUAL_MIC_DUCK
#include "phone_os/voice_dual_mic_sidechannel.h"
#endif

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#if RODAKOS_VOICE_HAS_LOCAL_WAKE
#include <esp_mn_iface.h>
#include <model_path.h>
#endif
#include <esp_afe_sr_iface.h>

namespace rodakos {

class AudioCodecInput;

class VoiceAudioFrontend final : public VoiceWakeRuntime, public VoiceRecorderService {
public:
    using VolumeReader = int (*)();
    struct DuckVolume {
        uint32_t epoch;
        int effective;
    };
    using DuckVolumeReader = DuckVolume (*)();
    explicit VoiceAudioFrontend(AudioCodecInput& input, VolumeReader read_volume = nullptr,
                                DuckVolumeReader read_duck_volume = nullptr);
    ~VoiceAudioFrontend() override;

    bool Init() override;
    void Deinit() override;

    bool StartListening(std::function<void(const std::string&)> on_wake_word) override;
    void StopListening() override;
    void PrepareForAssistantHandoff() override;
    bool IsListening() const override;
    bool IsAvailable() const override { return RODAKOS_VOICE_HAS_LOCAL_WAKE != 0; }
    bool ConfigureWakeWord(const VoiceIdentityConfig& config) override;

    bool Start(const VoiceRecorderConfig& config) override;
    void Stop() override;
    bool IsRunning() const override;
    bool PopFrame(VoicePcmFrame& frame) override;
    void SetPlaybackActive(bool active) override;
    void SetPlaybackOutputPending(bool pending) override;
    bool PlaybackDuckRequested() const override;
    uint32_t PlaybackDuckRevocationEpoch() const override;
    VoiceConversationOutputMixer::Stats GetOutputMixerStats() const;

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
#if RODAKOS_VOICE_HAS_DIAGNOSTICS && RODAKOS_VOICE_HAS_WAKE_AEC
    bool MonitorWakeEchoOnset(bool enable);
    bool TakeWakeEchoOnset();
    bool SetWakeDualMicPolicy(VoiceWakeFrontend::DualMicPolicy policy);
    bool SetWakeFilterMode(WakeEchoFilter::Mode mode);
#endif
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
    void InvalidateAfeContinuityLocked(bool sample_loss = true);
    void FeedWakeSamples(const std::vector<int16_t>& tdm, std::vector<int16_t>& selected,
                         uint32_t generation);
    void ProcessWakeSamples(std::vector<int16_t>& samples, uint32_t generation);
    // `injected` means FeedWakeSamples already replaced the microphone with the clip.
    void ProcessWakeSamples(std::vector<int16_t>& samples, uint32_t generation, uint32_t epoch,
                            bool injected, uint8_t chunk_band = 0, bool pure_echo_chunk = false);
    void StartWakeFrontendLocked();
    void StopListeningStateLocked();
#if RODAKOS_VOICE_HAS_LOCAL_WAKE
    struct WakeChunkBandSpan {
        VoiceWakeFrontend::SpeechBand band = VoiceWakeFrontend::SpeechBand::kNormal;
        size_t samples = 0;
    };
    void ClearWakeChunksLocked();
    VoiceWakeFrontend::SpeechBand ObserveWakeChunkBandLocked(
        VoiceWakeFrontend::SpeechBand chunk_band, size_t count);
    void CleanWakeWindowLocked();
    void TrackWakeWindowLocked(const std::vector<int16_t>& samples, esp_mn_state_t state,
                               bool pure_echo_chunk = false);
    bool ApplyWakeCommandLocked(const std::string& command);
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    void RecordWakeEvaluationLocked(esp_mn_state_t state, VoiceWakeFrontend::SpeechBand band);
#endif
#endif
    void FinishWakeEvaluationLocked(const char* reason);
    void ProcessConversationSamples(const int16_t* samples, size_t count, uint32_t generation,
                                    bool vad_valid, bool vad_speech);
    void SelectMainMicrophone(const std::vector<int16_t>& input, std::vector<int16_t>& output);
    void RecordConversationInputPowerLocked(const std::vector<int16_t>& samples, int64_t read_end_us,
                                            bool settled_24db = false);
    void ResetAdcHeadroomLocked(bool clear_playback = true);
    void RevokeDuckLocked();
    bool GainTransitionLocked(int64_t observed_us) const;
    size_t ResolveReadSamples(Mode mode) const;
    void SetErrorLocked(const char* error);

    AudioCodecInput& input_;
    const VolumeReader read_volume_;
    const DuckVolumeReader read_duck_volume_;
    int reference_headroom_level_ = VoiceMicSelector::kReferenceHeadroomLevel;
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    VoiceAecDiagnosticCapture aec_diagnostic_capture_;
#endif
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
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    VoiceDiagnosticAudioBuffer diagnostic_audio_;
#if RODAKOS_VOICE_HAS_LOCAL_WAKE
    VoiceWakeEvaluator wake_evaluator_;
#if RODAKOS_VOICE_HAS_WAKE_AEC
    std::unique_ptr<WakeEchoOnset> wake_echo_onset_;
    std::atomic<bool> wake_echo_onset_pending_{false};
#endif
#endif
#endif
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
#if RODAKOS_VOICE_HAS_LOCAL_WAKE
    srmodel_list_t* models_ = nullptr;
    esp_mn_iface_t* multinet_ = nullptr;
    model_iface_data_t* multinet_data_ = nullptr;
#endif
    bool wake_model_ready_ = false;
    size_t wake_chunk_samples_ = 0;
#if RODAKOS_VOICE_HAS_LOCAL_WAKE
    VoiceWakeFrontend wake_frontend_;
    std::vector<int16_t> wake_frontend_output_;
    std::vector<VoiceWakeFrontend::SpeechBand> wake_frontend_output_bands_;
    std::vector<uint8_t> wake_frontend_output_pure_echo_;
    std::vector<int16_t> wake_chunk_buffer_;
    std::vector<VoiceWakeFrontend::SpeechBand> wake_chunk_bands_;
    std::vector<uint8_t> wake_chunk_pure_echo_;
    std::deque<WakeChunkBandSpan> wake_recent_band_spans_;
    size_t wake_window_samples_ = 0;
    size_t wake_silent_samples_ = 0;
    size_t wake_pure_echo_samples_ = 0;
    size_t wake_steady_ambient_samples_ = 0;
    size_t wake_speech_cooldown_samples_ = 0;
    int64_t wake_noise_energy_q8_ = 0;
    int64_t wake_ambient_energy_q8_ = 0;
    uint32_t wake_realignments_ = 0;
#endif
    uint32_t wake_generation_ = 0;
    std::string last_error_;
    VoiceIdentityConfig wake_identity_ = DefaultVoiceIdentityConfig();
    VoiceMicSelector mic_selector_;
    VoiceInputPowerHistory conversation_input_power_;
    // Conversation input gain state. Explicit valid flags keep a zero timestamp meaningful.
    bool adc_headroom_active_ = false;
    bool adc_headroom_speech_hold_active_ = false;
    int64_t adc_headroom_speech_hold_until_us_ = 0;
    bool adc_headroom_non_playback_started_ = false;
    int64_t adc_headroom_non_playback_since_us_ = 0;
    bool adc_headroom_last_read_valid_ = false;
    int64_t adc_headroom_last_read_us_ = 0;
    bool adc_headroom_has_read_ = false;
    size_t adc_gain_settle_samples_ = 0;
    size_t adc_aec_reconverge_samples_ = 0;
    bool adc_gain_transition_valid_ = false;
    int64_t adc_gain_transition_last_read_us_ = 0;
    // The playback owner publishes odd epochs during output. A late capture
    // result from an earlier reply must never duck the next one.
    std::atomic<uint32_t> playback_epoch_{0};
    std::atomic<uint32_t> playback_output_pending_{0};
    std::atomic<uint32_t> duck_epoch_{0};
    std::atomic<uint32_t> duck_volume_epoch_{0};
    std::atomic<uint32_t> duck_published_ms_{0};
    std::atomic<uint32_t> duck_revocation_epoch_{0};
    VoiceConversationOutputMixer output_mixer_;
    std::array<int16_t, 512> mixer_output_scratch_{};
#if RODAKOS_VOICE_HAS_DUAL_MIC_DUCK
    VoiceDualMicSidechannel dual_mic_;
#endif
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
