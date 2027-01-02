#include "phone_os/voice_audio_frontend.h"

#include "rodakos_adapters/audio_codec_input.h"
#if defined(RODAKOS_RELEASE_TESTS)
#include "phone_os/voice_feed_progress_observer.h"
#include "phone_os/voice_tick_observer.h"
#endif

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <new>
#include <utility>

#include <esp_heap_caps.h>
#include <esp_log.h>
#if RODAKOS_VOICE_HAS_LOCAL_WAKE
#include <esp_mn_iface.h>
#include <esp_mn_models.h>
#include <esp_mn_speech_commands.h>
#include <model_path.h>
#endif
#include <esp_afe_sr_models.h>
#include <esp_afe_config.h>
#include <esp_timer.h>
#include <lwip/api.h>
#include <freertos/idf_additions.h>

#ifndef RODAKOS_VOICE_WIDEBAND_BYPASS
#define RODAKOS_VOICE_WIDEBAND_BYPASS 1
#endif

#if RODAKOS_VOICE_HAS_LOCAL_WAKE
extern const uint8_t rodakos_voice_models_start[]
    asm("_binary_rodakos_voice_models_start");
#endif

namespace rodakos {
namespace {
constexpr const char* TAG = "VoiceAudioFrontend";
constexpr const char* kWakeAudioInputOwner = "voice-wake-frontend";
constexpr const char* kConversationAudioInputOwner = "voice-conversation-frontend";
constexpr int kWakeInputPriority = 10;
constexpr int kConversationInputPriority = 30;
constexpr uint32_t kSampleRate = 16000;
// BigSmart TDM order: MIC2, MIC3 (ES8311 loopback), MIC1, unused.
// Keep all slots so MIC1/MIC2 can be selected between utterances; MIC3 remains the AEC reference.
constexpr uint16_t kInputChannels = 4;
constexpr uint16_t kMainMicTdmSlot = 2;
constexpr uint16_t kBitsPerSample = 16;
constexpr uint16_t kInputChannelMask = 0;
constexpr int kInputGain = 30;
constexpr int kHighPlaybackInputGain = 24;
constexpr int kHighPlaybackHeadroomVolume = 75;

struct ReferenceSetting {
    AudioCodecInput::InputGainProfile profile;
    int headroom_level;
};

ReferenceSetting ReferenceForVolume(VoiceAudioFrontend::VolumeReader read_volume, bool headroom) {
    using Profile = AudioCodecInput::InputGainProfile;
    if (headroom) {
        return {Profile::kAecReference0Db, 8720};
    }
    if (read_volume == nullptr) {
        return {Profile::kAecReference10Db, VoiceMicSelector::kReferenceHeadroomLevel};
    }
    const int volume = read_volume();
    // Invert the upper ES8311 curve (-12 dB at 50, 0 dB at 100) in 3 dB
    // ES7210 steps, capped at 9 dB. Preserve the acoustic trip point for
    // the main microphones: round(24576 * 10^((gain_db - 9) / 20)).
    if (volume >= 94) return {Profile::kAecReference0Db, 8720};
    if (volume >= 82) return {Profile::kAecReference3Db, 12317};
    if (volume >= 69) return {Profile::kAecReference6Db, 17398};
    return {Profile::kAecReference9Db, VoiceMicSelector::kReferenceHeadroomLevel};
}
// Returning to 30 dB while the user still talks after playback stops raises the input
// by 6 dB mid-utterance. AFE VAD (after noise suppression) extends the 24 dB hold so
// steady fan noise cannot latch it; the window matches the 600 ms end-of-speech silence.
constexpr int64_t kAdcHeadroomSpeechHoldUs = 600 * 1000;
// Bounds the hold if VAD stays on without playback, so 24 dB cannot persist indefinitely.
constexpr int64_t kAdcHeadroomMaxSpeechHoldUs = 15 * 1000 * 1000;
// Same window as VoiceInputPowerHistory: ~140 ms AFE delay plus one 32 ms fetch.
constexpr int64_t kAdcHeadroomWindowUs = 200 * 1000;
// 64 ms RX DMA + ES7210 settling window after a 30 <-> 24 dB analog gain step.
constexpr size_t kAdcGainSettleSamples = 1024;
// Switching main mics 30 <-> 24 dB while MIC3 stays at 0 dB changes the MIC/MIC3 transfer
// function by 2x; exempt local barge-in confirmation across 480 ms of active playback
// reference while ESP-SR VOIP_HIGH_PERF linear NLMS re-converges.
constexpr size_t kAdcAecReconvergeSamples = 7680;
#if RODAKOS_VOICE_HAS_LOCAL_WAKE
constexpr int kDetectionDurationMs = 3000;
// 0.2 is conservative for a quiet near-field lab. The lower threshold is paired
// with a distinctive command and the existing single-command gate so distant
// speech can reach MultiNet without turning arbitrary audio into a wake.
constexpr float kDetectionThreshold = 0.14F;
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
// MultiNet reports a match after the phrase ends; keep feeding so a late result is counted.
constexpr size_t kWakeEvaluationTailMs = 1500;
#endif
// MultiNet times out kDetectionDurationMs after clean() and drops what it buffered, so a phrase
// that straddles that boundary is lost (measured: 1/9 matches when speech began 2 s into the
// window, 9/9 at 0 s and 1 s). Restarting the window during silence keeps every phrase onset
// within the first second. The silence run must exceed a pause inside the wake phrase.
constexpr size_t kWakeRealignAfterMs = 1000;
constexpr size_t kWakeRealignSilenceMs = 400;
// Continuous modulated playback pins wake_noise_energy_q8_ to syllable valleys so quiet-room
// silence realignment never fires. Allow realignment once window age >= 1.2 s and >= 400 ms
// of continuous verified pure-echo frames (active MIC3, strong cancellation, no onset/fallback)
// have elapsed.
constexpr size_t kWakeEchoRealignAfterMs = 1200;
constexpr size_t kWakeEchoRealignDurationMs = 400;
// External ambient room music carries no MIC3 loopback reference and modulates too deeply for
// quiet-room silence realignment; realign during steady non-speech ambient spans after cooldown.
constexpr size_t kWakeAmbientRealignAfterMs = 1300;
constexpr size_t kWakeAmbientRealignDurationMs = 480;
constexpr size_t kWakeAmbientSpeechCooldownMs = 640;
constexpr int64_t kWakeMinAmbientEnergy = 256;
constexpr int64_t kWakeSilenceRatio = 3;
constexpr int64_t kWakeMinNoiseEnergy = 16;
constexpr size_t kSamplesPerMs = kSampleRate / 1000;
constexpr int kWakeCommandId = 1;
constexpr int kGeCommandId = 2;
constexpr int kKaCommandId = 3;
constexpr int kKaiCommandId = 4;

bool RegisterWakeCandidates(const std::string& command) {
    if (esp_mn_commands_add(kWakeCommandId, command.c_str()) != ESP_OK) return false;
    // MultiNet uses toneless pinyin. Register only equal-length 4-syllable leaf rivals:
    // in mn5q8_cn get_results_from_beam_v2, adding a 5-syllable prefix child ("ni hao da ke ai")
    // makes child_num != 0, excluding "ni hao da ke" from 8-blank leaf decoding without
    // blocking 4th-syllable detections on "你好大可爱".
    if (command != "ni hao da ke") return true;
    return esp_mn_commands_add(kGeCommandId, "ni hao da ge") == ESP_OK &&
           esp_mn_commands_add(kKaCommandId, "ni hao da ka") == ESP_OK &&
           esp_mn_commands_add(kKaiCommandId, "ni hao da kai") == ESP_OK;
}

struct WakeMatch {
    float target = 0.f;
    float ge = 0.f;
    float other = 0.f;
    float prefix_rival = 0.f;
    int top_id = 0;
    int target_rank = 0;

    float max_alternative() const { return std::max({ge, other, prefix_rival}); }

    bool Accept(VoiceWakeFrontend::SpeechBand band, float threshold) const {
        if (target < threshold) return false;
        if (band == VoiceWakeFrontend::SpeechBand::kMasked) {
            const float ge_limit = std::max({.82f * ge, ge - .12f, 1.35f * ge - .38f});
            return target > std::max(other, ge_limit);
        }
        if (band == VoiceWakeFrontend::SpeechBand::kRestored) {
            const float ge_limit = std::max({.85f * ge, ge - .05f, 1.50f * ge - .21f});
            return target > std::max(1.25f * other, ge_limit);
        }
        return target > std::max(1.25f * other, 1.25f * ge);
    }
};

constexpr size_t kWakeBandHistorySamples = 480 * kSamplesPerMs;
constexpr size_t kWakeRestoredHistorySamples = 320 * kSamplesPerMs;

VoiceWakeFrontend::SpeechBand ResolveChunkBand(
    const VoiceWakeFrontend::SpeechBand* bands, size_t count) {
    using Band = VoiceWakeFrontend::SpeechBand;
    if (bands == nullptr || count == 0) return Band::kNormal;
    size_t masked = 0;
    for (size_t i = 0; i < count; ++i) {
        if (bands[i] == Band::kRestored) return Band::kRestored;
        if (bands[i] == Band::kMasked) ++masked;
    }
    return masked * 2 >= count ? Band::kMasked : Band::kNormal;
}

WakeMatch ScoreWakeCandidates(const esp_mn_results_t* results) {
    if (!results || results->num <= 0 || results->num > ESP_MN_RESULT_MAX_NUM) return {};
    WakeMatch match;
    bool has_target = false;
    float top_score = -1.f;
    for (int i = 0; i < results->num; ++i) {
        const int id = results->command_id[i];
        const float score = results->prob[i];
        if (!std::isfinite(score)) return {};
        if (score > top_score || (score == top_score && id != kWakeCommandId)) {
            top_score = score;
            match.top_id = id;
        }
        if (id == kWakeCommandId) {
            has_target = true;
            match.target = std::max(match.target, score);
        } else if (id == kGeCommandId) {
            match.ge = std::max(match.ge, score);
        } else {
            match.other = std::max(match.other, score);
        }
    }
    if (has_target) {
        int rank = 1;
        for (int i = 0; i < results->num; ++i) {
            if (results->command_id[i] != kWakeCommandId && results->prob[i] > match.target) {
                ++rank;
            }
        }
        match.target_rank = rank;
    }
    return match;
}
#endif
constexpr size_t kConversationReadSamples = 320;
constexpr size_t kMaxQueuedFrames = 80;
constexpr TickType_t kIdleDelay = pdMS_TO_TICKS(20);
constexpr TickType_t kInputRetryDelay = pdMS_TO_TICKS(100);
constexpr int kIdleCloseIterations = 15;
// Covers the 20 x 50 ms announce-teardown retry window so wake->conversation handoff
// keeps ES7210 open across announce shutdown while still reclaiming leaked idle state.
constexpr int kHandoffCloseIterations = 100;
// 固定 ESP-SR 2.2.2 的 1MIC/WebRTC 合同：feed 返回写入主 FIFO 的字节数。
// WebRTC 按 10ms 分块；fetch 必须有完整帧，短读超时会消费并丢弃 partial PCM。
constexpr size_t kAfeWebRtcBytes = 160 * sizeof(int16_t);
constexpr int kAfeRingFrames = 50;
constexpr size_t kAfeMaxUncertainFrames = 4;
constexpr int64_t kAfeStallUs = 100000;

const char* AfeStageName(AfeProducerStage stage) {
    switch (stage) {
        case AfeProducerStage::kInputOpen: return "input_open";
        case AfeProducerStage::kRawRead: return "raw_read";
        case AfeProducerStage::kReadReturned: return "read_returned";
        case AfeProducerStage::kReadFailed: return "read_failed";
        case AfeProducerStage::kFeedAdmission: return "feed_admission";
        case AfeProducerStage::kPrepareFeed: return "prepare_feed";
        case AfeProducerStage::kFeedAdmitted: return "feed_admitted";
        case AfeProducerStage::kApiBoundary: return "api_boundary";
        case AfeProducerStage::kReturnedWaitPublish: return "returned_wait_publish";
        case AfeProducerStage::kCreditPublished: return "credit_published";
        case AfeProducerStage::kBetweenReads: return "between_reads";
        default: return "unknown";
    }
}

struct AfeGapWindow {
    int64_t began_us = 0;
    uint32_t generation = 0;
    uint32_t epoch = 0;
    unsigned first_stall = 0;
    unsigned last_stall = 0;
    uint32_t max_observation_gap_us = 0;
    uint32_t max_observation_lock_us = 0;
};

void LogAfeProducerObservation(const AfeProducerObservation& producer, uint32_t generation,
                              uint32_t epoch, unsigned stall, unsigned gap_id, int64_t observed_us,
                              const char* event = "stall") {
    const bool same_scope = producer.generation == generation && producer.epoch == epoch;
    ESP_LOGI(TAG, "AFE %s producer: generation=%u epoch=%u count=%u gap_id=%u scope=%s producer_generation=%u producer_epoch=%u stage=%s seq=%u age_us=%u detail=%d previous_us=%u",
             event, static_cast<unsigned>(generation), static_cast<unsigned>(epoch), stall, gap_id,
             same_scope ? "current" : "stale", static_cast<unsigned>(producer.generation),
             static_cast<unsigned>(producer.epoch), AfeStageName(producer.stage),
             static_cast<unsigned>(producer.sequence),
             static_cast<unsigned>(same_scope ? AfeElapsedUs(producer.began_us, observed_us) : 0),
             static_cast<int>(producer.detail), static_cast<unsigned>(producer.previous_elapsed_us));
    ESP_LOGI(TAG, "AFE %s maxima: generation=%u epoch=%u count=%u gap_id=%u scope=%s window=producer_epoch producer_generation=%u producer_epoch=%u read_us=%u read_seq=%u api_wall_us=%u api_seq=%u return_to_publish_us=%u publish_seq=%u",
             event, static_cast<unsigned>(generation), static_cast<unsigned>(epoch), stall, gap_id,
             same_scope ? "current" : "stale", static_cast<unsigned>(producer.generation),
             static_cast<unsigned>(producer.epoch), static_cast<unsigned>(producer.max_read_us),
             static_cast<unsigned>(producer.max_read_sequence), static_cast<unsigned>(producer.max_api_us),
             static_cast<unsigned>(producer.max_api_sequence), static_cast<unsigned>(producer.max_return_to_publish_us),
             static_cast<unsigned>(producer.max_publish_sequence));
}

void LogAfeGapClosed(const AfeGapWindow& gap, const char* reason, int64_t decision_us,
                    int64_t last_fetch_return_us, unsigned fetches, unsigned feed_sequence,
                    unsigned credits, const AfeProducerObservation& producer, int64_t observed_us) {
    ESP_LOGI(TAG, "AFE input gap closed: generation=%u epoch=%u gap_id=%u first_stall=%u last_stall=%u warnings=%u reason=%s elapsed_us=%u decision_elapsed_us=%u fetch_return_age_us=%u observe_gap_max_us=%u observe_lock_max_us=%u fetches=%u feed_seq=%u credits=%u",
             static_cast<unsigned>(gap.generation), static_cast<unsigned>(gap.epoch), gap.first_stall,
             gap.first_stall, gap.last_stall, gap.last_stall - gap.first_stall + 1, reason,
             static_cast<unsigned>(AfeElapsedUs(gap.began_us, observed_us)),
             static_cast<unsigned>(AfeElapsedUs(gap.began_us, decision_us)),
             static_cast<unsigned>(last_fetch_return_us == 0 ? 0 : AfeElapsedUs(last_fetch_return_us, observed_us)),
             static_cast<unsigned>(gap.max_observation_gap_us), static_cast<unsigned>(gap.max_observation_lock_us),
             fetches, feed_sequence, credits);
    LogAfeProducerObservation(producer, gap.generation, gap.epoch, gap.last_stall, gap.first_stall,
                              observed_us, "gap");
}

class LifecycleLock {
public:
    explicit LifecycleLock(SemaphoreHandle_t mutex) : mutex_(mutex) {
        xSemaphoreTakeRecursive(mutex_, portMAX_DELAY);
    }
    ~LifecycleLock() { xSemaphoreGiveRecursive(mutex_); }
private:
    SemaphoreHandle_t mutex_;
};

}  // namespace

VoiceAudioFrontend::VoiceAudioFrontend(AudioCodecInput& input, VolumeReader read_volume,
                                       DuckVolumeReader read_duck_volume)
    : input_(input), read_volume_(read_volume), read_duck_volume_(read_duck_volume) {
    mutex_ = xSemaphoreCreateMutex();
    lifecycle_mutex_ = xSemaphoreCreateRecursiveMutex();
}

VoiceAudioFrontend::~VoiceAudioFrontend() {
    capture_retirement_owner_.Close();
    Deinit();
    capture_retirement_owner_.Drain();
    TaskHandle_t wake_notification_task = nullptr;
    if (mutex_ != nullptr) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        wake_notification_task = wake_notification_task_;
        wake_notification_stopping_ = wake_notification_task != nullptr;
        xSemaphoreGive(mutex_);
    }
    if (wake_notification_task != nullptr) {
        xTaskNotifyGive(wake_notification_task);
        while (eTaskGetState(wake_notification_task) != eSuspended) {
            vTaskDelay(1);
        }
        vTaskDelete(wake_notification_task);
        if (mutex_ != nullptr) {
            xSemaphoreTake(mutex_, portMAX_DELAY);
            if (wake_notification_task_ == wake_notification_task) {
                wake_notification_task_ = nullptr;
            }
            xSemaphoreGive(mutex_);
        }
    }
    if (lifecycle_mutex_ != nullptr) {
        vSemaphoreDelete(lifecycle_mutex_);
    }
    if (mutex_ != nullptr) {
        vSemaphoreDelete(mutex_);
        mutex_ = nullptr;
    }
}

bool VoiceAudioFrontend::Init() {
    if (mutex_ == nullptr || lifecycle_mutex_ == nullptr) {
        return false;
    }
    LifecycleLock lifecycle(lifecycle_mutex_);
    if (deinitializing_ || capture_retirement_owner_.IsClosed()) return false;

    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (initialized_) {
        if (!wake_model_ready_) {
            ReleaseWakeModelLocked();
            if (!InitModelLocked()) {
                xSemaphoreGive(mutex_);
                return false;
            }
        }
        xSemaphoreGive(mutex_);
        return true;
    }

    if (!InitModelLocked()) {
        xSemaphoreGive(mutex_);
        return false;
    }

    initialized_ = true;
    const bool had_wake_notification_task = wake_notification_task_ != nullptr;
    const bool task_started = EnsureWakeNotificationTaskLocked() &&
                              EnsureCaptureTaskLocked();
    TaskHandle_t wake_notification_task_to_delete = nullptr;
    if (!task_started) {
        initialized_ = false;
        ReleaseModelLocked();
        if (!had_wake_notification_task && wake_notification_task_ != nullptr) {
            wake_notification_task_to_delete = wake_notification_task_;
            wake_notification_task_ = nullptr;
        }
    }
    xSemaphoreGive(mutex_);
    if (wake_notification_task_to_delete != nullptr) {
        vTaskDelete(wake_notification_task_to_delete);
    }
    return task_started;
}

void VoiceAudioFrontend::Deinit() {
    if (mutex_ == nullptr || lifecycle_mutex_ == nullptr) {
        return;
    }

    xSemaphoreTakeRecursive(lifecycle_mutex_, portMAX_DELAY);
    deinitializing_ = true;
    Stop();
    ClearDiagnosticAudio();
    StopAecDiagnosticCapture();
    ClearAecDiagnosticCapture();
    xSemaphoreTake(mutex_, portMAX_DELAY);
    task_running_ = false;
    const auto capture_retirement = capture_retirement_ticket_;
    ++wake_generation_;
    mode_ = Mode::kIdle;
    wake_handoff_pending_ = false;
    on_wake_word_ = {};
    frames_.clear();
    conversation_assembler_.Reset();
    wake_notification_pending_ = false;
    pending_wake_callback_ = {};
    pending_notification_work_ = {};
    pending_notification_work_kind_ = NotificationWorkKind::kNone;
    pending_wake_word_.clear();
    pending_wake_generation_ = 0;
    xSemaphoreGive(mutex_);

    input_.CloseForOwner(kWakeAudioInputOwner);
    input_.CloseForOwner(kConversationAudioInputOwner);

    capture_retirement.Join();

    xSemaphoreTake(mutex_, portMAX_DELAY);
    input_open_ = false;
    ReleaseModelLocked();
#if RODAKOS_VOICE_HAS_LOCAL_WAKE
    wake_frontend_.Stop();
    ClearWakeChunksLocked();
#endif
    mic_selector_.Reset();
    ResetAdcHeadroomLocked();
    initialized_ = false;
    xSemaphoreGive(mutex_);
    xSemaphoreGiveRecursive(lifecycle_mutex_);
    while (true) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        const bool active = wake_notification_active_;
        xSemaphoreGive(mutex_);
        if (!active || xTaskGetCurrentTaskHandle() == wake_notification_task_) break;
        vTaskDelay(1);
    }
    LifecycleLock lifecycle(lifecycle_mutex_);
    deinitializing_ = false;
}

bool VoiceAudioFrontend::StartListening(
    std::function<void(const std::string&)> on_wake_word) {
#if !RODAKOS_VOICE_HAS_LOCAL_WAKE
    (void)on_wake_word;
    if (mutex_ != nullptr) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        SetErrorLocked("Local wake word disabled in build");
        xSemaphoreGive(mutex_);
    }
    return false;
#else
    if (lifecycle_mutex_ == nullptr) return false;
    LifecycleLock lifecycle(lifecycle_mutex_);
    // Finishing an evaluation can release a model whose command did not restore; Init()
    // must run after that so it rebuilds the model before listening resumes.
    ClearDiagnosticAudio();
    if (!Init()) {
        return false;
    }

    Stop();
    xSemaphoreTake(mutex_, portMAX_DELAY);
    ++wake_generation_;
    on_wake_word_ = std::move(on_wake_word);
    mode_ = Mode::kWakeOnly;
    wake_handoff_pending_ = false;
    frames_.clear();
    conversation_assembler_.Reset();
    if (multinet_ != nullptr && multinet_data_ != nullptr) {
        CleanWakeWindowLocked();
    }
    StartWakeFrontendLocked();
    const bool task_started = EnsureCaptureTaskLocked();
    xSemaphoreGive(mutex_);

    if (!task_started || !EnsureInputForMode(Mode::kWakeOnly)) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        if (mode_ == Mode::kWakeOnly) {
            mode_ = Mode::kIdle;
            on_wake_word_ = {};
        }
        SetErrorLocked("Microphone unavailable for wake-word monitoring");
        xSemaphoreGive(mutex_);
        input_.CloseForOwner(kWakeAudioInputOwner);
        return false;
    }

    std::string wake_word;
    unsigned selected_slot = 0;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    wake_word = wake_identity_.wake_word;
    selected_slot = static_cast<unsigned>(mic_selector_.selected_slot());
    xSemaphoreGive(mutex_);
    ESP_LOGI(TAG, "Always-on wake monitoring armed for %s on TDM slot %u",
             wake_word.c_str(), selected_slot);
    return true;
#endif
}

void VoiceAudioFrontend::StopListeningStateLocked() {
    FinishWakeEvaluationLocked("stopped");
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    if (mode_ == Mode::kWakeOnly &&
        aec_diagnostic_capture_.GetStatus().state == VoiceAecDiagnosticCapture::State::kCapturing) {
        aec_diagnostic_capture_.Stop();
    }
#endif
    ++wake_generation_;
    if (mode_ == Mode::kWakeOnly) {
        mode_ = Mode::kIdle;
    }
    on_wake_word_ = {};
#if RODAKOS_VOICE_HAS_LOCAL_WAKE
    wake_frontend_.Stop();
    ClearWakeChunksLocked();
#endif
    mic_selector_.ResetSession();
}

void VoiceAudioFrontend::PrepareForAssistantHandoff() {
    if (lifecycle_mutex_ == nullptr || mutex_ == nullptr) return;
    LifecycleLock lifecycle(lifecycle_mutex_);
    xSemaphoreTake(mutex_, portMAX_DELAY);
    StopListeningStateLocked();
    wake_handoff_pending_ = true;
    xSemaphoreGive(mutex_);
}

void VoiceAudioFrontend::StopListening() {
    if (lifecycle_mutex_ == nullptr) return;
    LifecycleLock lifecycle(lifecycle_mutex_);
    if (mutex_ == nullptr) {
        return;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    StopListeningStateLocked();
    wake_handoff_pending_ = false;
    if (mode_ == Mode::kIdle) {
        input_open_ = false;
    }
    xSemaphoreGive(mutex_);
    input_.CloseForOwner(kWakeAudioInputOwner);
}

void VoiceAudioFrontend::StartWakeFrontendLocked() {
    mic_selector_.ResetSession();
#if RODAKOS_VOICE_HAS_LOCAL_WAKE
    ClearWakeChunksLocked();
#if defined(CONFIG_RODAKOS_WAKE_AEC) || defined(CONFIG_RODAKOS_WAKE_AGC)
#if defined(CONFIG_RODAKOS_WAKE_AEC)
    constexpr bool kWakeAec = true;
#else
    constexpr bool kWakeAec = false;
#endif
#if defined(CONFIG_RODAKOS_WAKE_AGC)
    constexpr bool kWakeAgc = true;
#else
    constexpr bool kWakeAgc = false;
#endif
    wake_frontend_.Start(kWakeAec, kWakeAgc);
#else
    wake_frontend_.Stop();
#endif
#endif
}

bool VoiceAudioFrontend::ConfigureWakeWord(const VoiceIdentityConfig& config) {
    VoiceIdentityConfig normalized;
    std::string error;
    if (!NormalizeVoiceIdentityConfig(config, normalized, error)) {
        if (mutex_ == nullptr) return false;
        xSemaphoreTake(mutex_, portMAX_DELAY);
        SetErrorLocked(error.empty() ? "Invalid voice identity" : error.c_str());
        xSemaphoreGive(mutex_);
        return false;
    }
    if (mutex_ == nullptr) return false;

    xSemaphoreTake(mutex_, portMAX_DELAY);
    FinishWakeEvaluationLocked("identity_changed");
#if !RODAKOS_VOICE_HAS_LOCAL_WAKE
    wake_identity_ = normalized;
    wake_model_ready_ = false;
    xSemaphoreGive(mutex_);
    return true;
#else
    if (multinet_data_ == nullptr || multinet_ == nullptr) {
        wake_identity_ = normalized;
        wake_model_ready_ = false;
        xSemaphoreGive(mutex_);
        return true;
    }

    if (!ApplyWakeCommandLocked(normalized.wake_command)) {
        // A failed update may have partially changed the command graph. Do not
        // treat the old model as usable; release it and require an explicit
        // Configure/Init rebuild before listening or detection can resume.
        ReleaseWakeModelLocked();
        SetErrorLocked("MultiNet rejected voice identity command");
        xSemaphoreGive(mutex_);
        return false;
    }
    wake_identity_ = normalized;
    wake_model_ready_ = true;
    xSemaphoreGive(mutex_);
    ESP_LOGI(TAG, "MultiNet wake command updated: display=%s command=%s",
             normalized.wake_word.c_str(), normalized.wake_command.c_str());
    return true;
#endif
}

bool VoiceAudioFrontend::IsListening() const {
    if (mutex_ == nullptr) {
        return false;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool listening = initialized_ && task_running_ && input_open_ &&
                           mode_ == Mode::kWakeOnly;
    xSemaphoreGive(mutex_);
    return listening;
}

bool VoiceAudioFrontend::Start(const VoiceRecorderConfig& config) {
    if (lifecycle_mutex_ == nullptr) return false;
    LifecycleLock lifecycle(lifecycle_mutex_);
    if (!Init()) {
        return false;
    }
    if (config.sample_rate != static_cast<int>(kSampleRate) ||
        config.channels != 1 ||
        config.bits_per_sample != static_cast<int>(kBitsPerSample) ||
        config.frame_duration_ms <= 0) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        SetErrorLocked("Unsupported voice recorder format");
        xSemaphoreGive(mutex_);
        return false;
    }

    PrepareForAssistantHandoff();
    Stop();
    xSemaphoreTake(mutex_, portMAX_DELAY);
    recorder_config_ = config;
    const uint32_t generation = ++conversation_generation_;
    conversation_starting_ = true;
    wake_handoff_pending_ = false;
    const bool task_started = EnsureCaptureTaskLocked();
    xSemaphoreGive(mutex_);
    if (!task_started) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        conversation_starting_ = false;
        xSemaphoreGive(mutex_);
        input_.CloseForOwner(kWakeAudioInputOwner);
        return false;
    }
    const auto initial_reference = ReferenceForVolume(read_volume_, false);
    const bool input_opened = input_.OpenForOwner(
        kConversationAudioInputOwner,
        kConversationInputPriority,
        kSampleRate,
        kInputChannels,
        kBitsPerSample,
        kInputGain,
        kInputChannelMask,
        initial_reference.profile);
    if (!input_opened) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        conversation_starting_ = false;
        SetErrorLocked("Microphone unavailable for assistant session");
        input_open_ = false;
        xSemaphoreGive(mutex_);
        input_.CloseForOwner(kConversationAudioInputOwner);
        input_.CloseForOwner(kWakeAudioInputOwner);
        return false;
    }
    if (!StartAfe(generation)) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        conversation_starting_ = false;
        input_open_ = false;
        xSemaphoreGive(mutex_);
        input_.CloseForOwner(kConversationAudioInputOwner);
        input_.CloseForOwner(kWakeAudioInputOwner);
        return false;
    }

#if RODAKOS_VOICE_HAS_DUAL_MIC_DUCK
#if !defined(RODAKOS_VOICE_DUCK_DB) || RODAKOS_VOICE_DUCK_DB != 0 || RODAKOS_VOICE_HAS_DIAGNOSTICS
    if (input_.IsFourSlotTdm() && !dual_mic_.Start(true)) {
        ESP_LOGW(TAG, "No PSRAM for dual-mic analysis, continuing at unity gain");
    }
#endif
#endif
    xSemaphoreTake(mutex_, portMAX_DELAY);
    conversation_starting_ = false;
    input_open_ = true;
    last_error_.clear();
    mode_ = Mode::kConversation;
    reference_headroom_level_ = initial_reference.headroom_level;
    mic_selector_.ResetSession();
    ResetAdcHeadroomLocked();
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    aec_diagnostic_capture_.Begin(generation);
#endif
    if (!afe_fetch_stopping_ && afe_fetch_task_ != nullptr) {
        xTaskNotifyGive(afe_fetch_task_);
    }
    xSemaphoreGive(mutex_);

    ESP_LOGI(TAG, "Conversation capture started: %d Hz, %d ms frames",
             config.sample_rate, config.frame_duration_ms);
    return true;
}

void VoiceAudioFrontend::Stop() {
    if (lifecycle_mutex_ == nullptr) return;
    LifecycleLock lifecycle(lifecycle_mutex_);
    if (mutex_ == nullptr) {
        return;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (mode_ == Mode::kConversation) {
        mode_ = Mode::kIdle;
    }
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    if (aec_diagnostic_capture_.GetStatus().state == VoiceAecDiagnosticCapture::State::kCapturing)
        aec_diagnostic_capture_.Stop();
#endif
    ++conversation_generation_;
    frames_.clear();
    conversation_assembler_.Reset();
    conversation_input_power_ = {};
    mic_selector_.ResetSession();
    ResetAdcHeadroomLocked();
    xSemaphoreGive(mutex_);
    StopAfe();
#if RODAKOS_VOICE_HAS_DUAL_MIC_DUCK
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    if (dual_mic_.enabled()) {
        const auto stats = dual_mic_.stats();
        if (stats.candidates) {
            const auto& first = stats.first_candidate;
            ESP_LOGI(TAG, "First dual-mic candidate: hop=%u score=%.2f lateral=%u low=%u "
                          "peaks=%u broadband=%u first_pct=%u previous_pct=%u last_pct=%u",
                     static_cast<unsigned>(first.hop), static_cast<double>(first.score),
                     static_cast<unsigned>(first.lateral), static_cast<unsigned>(first.low),
                     static_cast<unsigned>(first.peaks), static_cast<unsigned>(first.broadband),
                     static_cast<unsigned>(first.first_pct), static_cast<unsigned>(first.previous_pct),
                     static_cast<unsigned>(first.last_pct));
        }
        ESP_LOGI(TAG, "Dual-mic stats: hops=%u evidence=%u longest=%u candidates=%u "
                      "blocks=%u mean_wall_us=%u max_wall_us=%u reference_windows=%u wall_ge_350us=%u "
                      "cpu_blocks=%u mean_cpu_us=%u max_cpu_us=%u cpu_ge_350us=%u "
                      "max_i_stall_us=%u max_d_stall_us=%u fading_windows=%u rising_windows=%u",
                 static_cast<unsigned>(stats.hops), static_cast<unsigned>(stats.evidence_hops),
                 static_cast<unsigned>(stats.longest_run), static_cast<unsigned>(stats.candidates),
                 static_cast<unsigned>(stats.blocks),
                 static_cast<unsigned>(stats.blocks ? stats.total_wall_us / stats.blocks : 0),
                 static_cast<unsigned>(stats.max_wall_us),
                 static_cast<unsigned>(stats.reference_windows),
                 static_cast<unsigned>(stats.wall_ge_350us),
                 static_cast<unsigned>(stats.cpu_blocks),
                 static_cast<unsigned>(stats.cpu_blocks ? stats.total_cpu_us / stats.cpu_blocks : 0),
                 static_cast<unsigned>(stats.max_cpu_us),
                 static_cast<unsigned>(stats.cpu_ge_350us),
                 static_cast<unsigned>(stats.max_i_stall_us),
                 static_cast<unsigned>(stats.max_d_stall_us),
                 static_cast<unsigned>(stats.fading_windows),
                 static_cast<unsigned>(stats.rising_windows));
    }
#endif
    dual_mic_.Stop();
#endif
    input_.CloseForOwner(kConversationAudioInputOwner);
}

bool VoiceAudioFrontend::IsRunning() const {
    if (mutex_ == nullptr) {
        return false;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool running = initialized_ && task_running_ && mode_ == Mode::kConversation;
    xSemaphoreGive(mutex_);
    return running;
}

bool VoiceAudioFrontend::PopFrame(VoicePcmFrame& frame) {
    if (mutex_ == nullptr) {
        return false;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (frames_.empty()) {
        xSemaphoreGive(mutex_);
        return false;
    }
    frame = std::move(frames_.front());
    frames_.pop_front();
    xSemaphoreGive(mutex_);
    return true;
}

void VoiceAudioFrontend::SetPlaybackActive(bool active) {
    const uint32_t epoch = playback_epoch_.load(std::memory_order_relaxed);
    if (static_cast<bool>(epoch & 1U) != active) {
        playback_epoch_.store(epoch + 1, std::memory_order_release);
    }
}

void VoiceAudioFrontend::SetPlaybackOutputPending(bool pending) {
    static_assert(sizeof(playback_output_pending_) == 4 &&
                  alignof(decltype(playback_output_pending_)) == 4);
#ifndef ESP_PLATFORM
    static_assert(std::atomic<uint32_t>::is_always_lock_free);
#endif
    playback_output_pending_.store(pending ? 1U : 0U, std::memory_order_release);
}

VoiceConversationOutputMixer::Stats VoiceAudioFrontend::GetOutputMixerStats() const {
    if (mutex_ == nullptr) return {};
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const auto stats = output_mixer_.GetStats();
    xSemaphoreGive(mutex_);
    return stats;
}

bool VoiceAudioFrontend::PlaybackDuckRequested() const {
    // The S3 PSRAM workaround allows plain aligned loads and stores only.
    static_assert(sizeof(duck_epoch_) == 4 && alignof(decltype(duck_epoch_)) == 4);
    static_assert(sizeof(duck_published_ms_) == 4 && alignof(decltype(duck_published_ms_)) == 4);
    static_assert(sizeof(duck_revocation_epoch_) == 4 &&
                  alignof(decltype(duck_revocation_epoch_)) == 4);
#ifndef ESP_PLATFORM
    static_assert(std::atomic<uint32_t>::is_always_lock_free);
#endif
    constexpr uint32_t kDuckFreshnessMs = 250U;
    const uint32_t request = duck_epoch_.load(std::memory_order_acquire);
    if (!(request & 1U) || request != playback_epoch_.load(std::memory_order_acquire)) {
        return false;
    }
    if (read_duck_volume_) {
        const auto volume = read_duck_volume_();
        if (volume.effective < VoiceDualMicSidechannel::kMinActiveVolume ||
            volume.epoch != duck_volume_epoch_.load(std::memory_order_acquire)) {
            return false;
        }
    }
    const uint32_t now_ms = static_cast<uint32_t>(esp_timer_get_time() / 1000);
    const uint32_t published_ms = duck_published_ms_.load(std::memory_order_acquire);
    return static_cast<uint32_t>(now_ms - published_ms) <= kDuckFreshnessMs;
}

uint32_t VoiceAudioFrontend::PlaybackDuckRevocationEpoch() const {
    return duck_revocation_epoch_.load(std::memory_order_acquire);
}

void VoiceAudioFrontend::RevokeDuckLocked() {
    duck_epoch_.store(0, std::memory_order_release);
    duck_revocation_epoch_.store(
        duck_revocation_epoch_.load(std::memory_order_relaxed) + 1U,
        std::memory_order_release);
}

bool VoiceAudioFrontend::ArmAecDiagnosticCapture(uint32_t duration_ms) {
#if !RODAKOS_VOICE_HAS_DIAGNOSTICS
    (void)duration_ms;
    return false;
#else
    if (mutex_ == nullptr || lifecycle_mutex_ == nullptr) return false;
    LifecycleLock lifecycle(lifecycle_mutex_);
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool accepted = initialized_ && !deinitializing_ && !diagnostic_audio_.active() &&
                          aec_diagnostic_capture_.Arm(duration_ms);
    if (accepted && mode_ == Mode::kConversation) {
        aec_diagnostic_capture_.Begin(conversation_generation_);
    } else if (accepted && mode_ == Mode::kWakeOnly) {
        aec_diagnostic_capture_.Begin(wake_generation_);
    }
    xSemaphoreGive(mutex_);
    return accepted;
#endif
}

void VoiceAudioFrontend::StopAecDiagnosticCapture() {
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    if (mutex_ == nullptr) return;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    aec_diagnostic_capture_.Stop();
    xSemaphoreGive(mutex_);
#endif
}

bool VoiceAudioFrontend::ClearAecDiagnosticCapture() {
#if !RODAKOS_VOICE_HAS_DIAGNOSTICS
    return false;
#else
    if (mutex_ == nullptr) return false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool cleared = aec_diagnostic_capture_.Clear();
    xSemaphoreGive(mutex_);
    return cleared;
#endif
}

VoiceAecDiagnosticCapture::Status VoiceAudioFrontend::GetAecDiagnosticCaptureStatus() const {
#if !RODAKOS_VOICE_HAS_DIAGNOSTICS
    return {};
#else
    if (mutex_ == nullptr) return {};
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const auto status = aec_diagnostic_capture_.GetStatus();
    xSemaphoreGive(mutex_);
    return status;
#endif
}

bool VoiceAudioFrontend::ReadAecDiagnosticCaptureChunk(uint8_t channel, size_t offset,
                                                      size_t count, std::string& hex) const {
#if !RODAKOS_VOICE_HAS_DIAGNOSTICS
    (void)channel;
    (void)offset;
    (void)count;
    (void)hex;
    return false;
#else
    if (mutex_ == nullptr) return false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool read = aec_diagnostic_capture_.ReadChunk(channel, offset, count, hex);
    xSemaphoreGive(mutex_);
    return read;
#endif
}

void VoiceAudioFrontend::ClearDiagnosticAudio() {
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    if (mutex_ == nullptr) return;
    xSemaphoreTake(mutex_, portMAX_DELAY);
#if RODAKOS_VOICE_HAS_LOCAL_WAKE
    if (wake_evaluator_.active()) FinishWakeEvaluationLocked("cancelled");
#endif
    diagnostic_audio_.Clear();
    xSemaphoreGive(mutex_);
#endif
}

bool VoiceAudioFrontend::ArmDiagnosticAudio() {
#if !(RODAKOS_VOICE_HAS_DIAGNOSTICS && RODAKOS_VOICE_HAS_LOCAL_WAKE)
    return false;
#else
    if (mutex_ == nullptr) return false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const auto capture_state = aec_diagnostic_capture_.GetStatus().state;
    const bool ready = capture_state != VoiceAecDiagnosticCapture::State::kArmed &&
                       capture_state != VoiceAecDiagnosticCapture::State::kCapturing &&
                       mode_ == Mode::kWakeOnly && !wake_evaluator_.active() &&
                       diagnostic_audio_.IsComplete();
    if (ready) {
        diagnostic_audio_.ArmPlayback();
    }
    xSemaphoreGive(mutex_);
    if (!ready) ESP_LOGW(TAG, "USB simulated wake rejected: not listening or incomplete audio");
    return ready;
#endif
}

#if RODAKOS_VOICE_HAS_DIAGNOSTICS && RODAKOS_VOICE_HAS_WAKE_AEC
bool VoiceAudioFrontend::MonitorWakeEchoOnset(bool enable) {
    if (!mutex_) return false;
    std::unique_ptr<WakeEchoOnset> next;
    if (enable) {
        next.reset(new (std::nothrow) WakeEchoOnset);
        if (!next) return false;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool ready = !enable || (mode_ == Mode::kWakeOnly && wake_frontend_.aec_active());
    if (ready) {
        wake_echo_onset_.swap(next);
        wake_echo_onset_pending_.store(false, std::memory_order_release);
    }
    xSemaphoreGive(mutex_);
    return ready;
}

bool VoiceAudioFrontend::TakeWakeEchoOnset() {
    return wake_echo_onset_pending_.exchange(false, std::memory_order_acq_rel);
}

bool VoiceAudioFrontend::SetWakeDualMicPolicy(VoiceWakeFrontend::DualMicPolicy policy) {
    if (!mutex_) return false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    wake_frontend_.SetDualMicPolicy(policy);
    xSemaphoreGive(mutex_);
    return true;
}

bool VoiceAudioFrontend::SetWakeFilterMode(WakeEchoFilter::Mode mode) {
    if (!mutex_) return false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    wake_frontend_.SetFilterMode(mode);
    xSemaphoreGive(mutex_);
    return true;
}
#endif

bool VoiceAudioFrontend::StartWakeEvaluation(const std::string& raw_arguments) {
#if !(RODAKOS_VOICE_HAS_LOCAL_WAKE && RODAKOS_VOICE_HAS_DIAGNOSTICS)
    (void)raw_arguments;
    return false;
#else
    if (mutex_ == nullptr || lifecycle_mutex_ == nullptr) return false;
    VoiceWakeEvaluator::Config config;
    const char* reject_reason = nullptr;
    if (!VoiceWakeEvaluator::ParseArguments(raw_arguments,
                                            static_cast<size_t>(kDetectionDurationMs),
                                            config, reject_reason)) {
        ESP_LOGW(TAG, "Wake evaluation rejected: %s",
                 reject_reason != nullptr ? reject_reason : "invalid arguments");
        return false;
    }
    LifecycleLock lifecycle(lifecycle_mutex_);
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool ready = initialized_ && !deinitializing_ && mode_ == Mode::kWakeOnly &&
                       wake_model_ready_ && multinet_ != nullptr && multinet_data_ != nullptr &&
                       !wake_evaluator_.active() && !diagnostic_audio_.active() &&
                       !wake_notification_pending_ && diagnostic_audio_.HasLoadedClip();
    if (!ready || (config.through_frontend && !wake_frontend_.IsActive()) ||
        (config.repeats > 1 &&
         diagnostic_audio_.sample_count() > config.repeat_stride_ms * kSamplesPerMs)) {
        xSemaphoreGive(mutex_);
        ESP_LOGW(TAG, "Wake evaluation rejected: not listening, incomplete audio or no frontend");
        return false;
    }
    const bool override_command = !config.command.empty() &&
                                  config.command != wake_identity_.wake_command;
    wake_evaluator_.Begin(config, override_command, kSampleRate);
    // Recreate both stages so the AGC gain and AEC filter do not carry over from earlier
    // clips or the room; each trial then starts from the same state.
    if (config.through_frontend) {
        wake_frontend_.Start(wake_frontend_.aec_active(), wake_frontend_.agc_active());
    }
    ClearWakeChunksLocked();
    if (override_command && !ApplyWakeCommandLocked(config.command)) {
        FinishWakeEvaluationLocked("rejected_command");
        xSemaphoreGive(mutex_);
        return false;
    }
    multinet_->set_det_threshold(multinet_data_,
                                 static_cast<float>(config.threshold_permille) / 1000.0F);
    CleanWakeWindowLocked();
    wake_noise_energy_q8_ = 0;
    wake_ambient_energy_q8_ = 0;
    wake_realignments_ = 0;
    diagnostic_audio_.StartPlayback();
    ESP_LOGI(TAG, "Wake evaluation started: threshold_permille=%u lead_ms=%u audio_ms=%u frontend=%d echo_db=%s%d command=%s",
             config.threshold_permille, static_cast<unsigned>(config.lead_ms),
             static_cast<unsigned>(diagnostic_audio_.sample_count() / (kSampleRate / 1000)),
             config.through_frontend ? 1 : 0, config.mix_echo ? "" : "off/", config.echo_gain_db,
             override_command ? config.command.c_str() : wake_identity_.wake_command.c_str());
    xSemaphoreGive(mutex_);
    return true;
#endif
}

#if RODAKOS_VOICE_HAS_LOCAL_WAKE
void VoiceAudioFrontend::ClearWakeChunksLocked() {
    wake_chunk_buffer_.clear();
    wake_chunk_bands_.clear();
    wake_chunk_pure_echo_.clear();
}

VoiceWakeFrontend::SpeechBand VoiceAudioFrontend::ObserveWakeChunkBandLocked(
    VoiceWakeFrontend::SpeechBand chunk_band, size_t count) {
    using Band = VoiceWakeFrontend::SpeechBand;
    if (count == 0) return chunk_band;
    wake_recent_band_spans_.push_back({chunk_band, count});
    size_t total = 0;
    for (const auto& span : wake_recent_band_spans_) total += span.samples;
    while (total > kWakeBandHistorySamples && !wake_recent_band_spans_.empty()) {
        auto& front = wake_recent_band_spans_.front();
        const size_t excess = total - kWakeBandHistorySamples;
        if (front.samples <= excess) {
            total -= front.samples;
            wake_recent_band_spans_.pop_front();
        } else {
            front.samples -= excess;
            total -= excess;
        }
    }
    size_t trailing = 0;
    size_t masked = 0;
    bool has_restored = false;
    for (auto it = wake_recent_band_spans_.rbegin(); it != wake_recent_band_spans_.rend(); ++it) {
        if (trailing < kWakeRestoredHistorySamples && it->band == Band::kRestored) {
            has_restored = true;
        }
        if (it->band != Band::kNormal) {
            masked += it->samples;
        }
        trailing += it->samples;
    }
    if (has_restored) return Band::kRestored;
    return total > 0 && masked * 2 >= total ? Band::kMasked : Band::kNormal;
}

void VoiceAudioFrontend::CleanWakeWindowLocked() {
    multinet_->clean(multinet_data_);
    wake_window_samples_ = 0;
    wake_silent_samples_ = 0;
    wake_pure_echo_samples_ = 0;
    wake_steady_ambient_samples_ = 0;
    wake_speech_cooldown_samples_ = 0;
    wake_recent_band_spans_.clear();
}

void VoiceAudioFrontend::TrackWakeWindowLocked(const std::vector<int16_t>& samples,
                                               esp_mn_state_t state, bool pure_echo_chunk) {
    if (state != ESP_MN_STATE_DETECTING) {
        CleanWakeWindowLocked();
        return;
    }
    int64_t energy = 0;
    for (const int16_t sample : samples) energy += static_cast<int64_t>(sample) * sample;
    energy /= static_cast<int64_t>(std::max<size_t>(1, samples.size()));
    energy = std::max(energy, kWakeMinNoiseEnergy);
    // The floor drops to quiet chunks at once and rises over seconds: gaps between syllables
    // keep it low during speech, while a fan or other steady noise still becomes the floor.
    // Q8 keeps the slow rise from truncating to zero when the floor is only a few LSB.
    const int64_t energy_q8 = energy << 8;
    if (wake_noise_energy_q8_ == 0 || energy_q8 < wake_noise_energy_q8_) {
        wake_noise_energy_q8_ = energy_q8;
    } else {
        wake_noise_energy_q8_ += (energy_q8 - wake_noise_energy_q8_ + 255) / 256;
    }
    if (wake_ambient_energy_q8_ == 0) {
        wake_ambient_energy_q8_ = energy_q8;
    } else if (energy_q8 < wake_ambient_energy_q8_) {
        wake_ambient_energy_q8_ -= (wake_ambient_energy_q8_ - energy_q8 + 31) / 32;
    } else {
        wake_ambient_energy_q8_ +=
            (std::min(energy_q8, wake_ambient_energy_q8_ * 8) - wake_ambient_energy_q8_ + 31) / 32;
    }
    wake_window_samples_ += samples.size();
    const bool silent = energy_q8 <= wake_noise_energy_q8_ * kWakeSilenceRatio;
    wake_silent_samples_ = silent ? wake_silent_samples_ + samples.size() : 0;
    wake_pure_echo_samples_ = pure_echo_chunk ? wake_pure_echo_samples_ + samples.size() : 0;
    if (energy_q8 > wake_ambient_energy_q8_ * 3) {
        wake_speech_cooldown_samples_ = kWakeAmbientSpeechCooldownMs * kSamplesPerMs;
        wake_steady_ambient_samples_ = 0;
    } else {
        wake_speech_cooldown_samples_ -=
            std::min(wake_speech_cooldown_samples_, samples.size());
        const bool steady_ambient =
            wake_speech_cooldown_samples_ == 0 &&
            wake_ambient_energy_q8_ >= (kWakeMinAmbientEnergy << 8) &&
            energy_q8 * 2 <= wake_ambient_energy_q8_ * 5;
        wake_steady_ambient_samples_ =
            steady_ambient ? wake_steady_ambient_samples_ + samples.size() : 0;
    }
    const bool quiet_realign =
        wake_window_samples_ >= kWakeRealignAfterMs * kSamplesPerMs &&
        wake_silent_samples_ >= kWakeRealignSilenceMs * kSamplesPerMs;
    const bool echo_realign =
        wake_window_samples_ >= kWakeEchoRealignAfterMs * kSamplesPerMs &&
        wake_pure_echo_samples_ >= kWakeEchoRealignDurationMs * kSamplesPerMs;
    const bool ambient_realign =
        wake_window_samples_ >= kWakeAmbientRealignAfterMs * kSamplesPerMs &&
        wake_steady_ambient_samples_ >= kWakeAmbientRealignDurationMs * kSamplesPerMs;
    if (quiet_realign || echo_realign || ambient_realign) {
        ++wake_realignments_;
        CleanWakeWindowLocked();
    }
}

bool VoiceAudioFrontend::ApplyWakeCommandLocked(const std::string& command) {
    return esp_mn_commands_clear() == ESP_OK &&
           RegisterWakeCandidates(command) &&
           esp_mn_commands_update() == nullptr;
}

#if RODAKOS_VOICE_HAS_DIAGNOSTICS
void VoiceAudioFrontend::RecordWakeEvaluationLocked(esp_mn_state_t state,
                                                    VoiceWakeFrontend::SpeechBand band) {
    const unsigned at_ms =
        static_cast<unsigned>(wake_evaluator_.fed_samples() / (kSampleRate / 1000));
    if (state == ESP_MN_STATE_TIMEOUT) {
        wake_evaluator_.RecordTimeout();
        ESP_LOGI(TAG, "Wake evaluation timeout: at_ms=%u", at_ms);
        return;
    }
    if (state != ESP_MN_STATE_DETECTED) return;
    esp_mn_results_t* results = multinet_->get_results(multinet_data_);
    const auto effective_band = wake_evaluator_.through_frontend()
        ? band
        : VoiceWakeFrontend::SpeechBand::kNormal;
    const auto match = ScoreWakeCandidates(results);
    const bool accepted = match.Accept(effective_band, wake_evaluator_.threshold());
    wake_evaluator_.RecordDetection(accepted);
    ESP_LOGI(TAG,
             "Wake candidates: target=%.3f alternative=%.3f ge=%.3f strong=%d "
             "other=%.3f restored=%d prefix=%.3f top_id=%d rank=%d",
             static_cast<double>(match.target), static_cast<double>(match.max_alternative()),
             static_cast<double>(match.ge),
             effective_band != VoiceWakeFrontend::SpeechBand::kNormal ? 1 : 0,
             static_cast<double>(match.other),
             effective_band == VoiceWakeFrontend::SpeechBand::kRestored ? 1 : 0,
             static_cast<double>(match.prefix_rival), match.top_id, match.target_rank);
    ESP_LOGI(TAG, "Wake evaluation detected: at_ms=%u matched=%d prob=%.3f text=%s", at_ms,
             accepted ? 1 : 0, static_cast<double>(match.target),
             results != nullptr ? results->string : "");
}
#endif
#endif

void VoiceAudioFrontend::FinishWakeEvaluationLocked(const char* reason) {
#if !(RODAKOS_VOICE_HAS_LOCAL_WAKE && RODAKOS_VOICE_HAS_DIAGNOSTICS)
    (void)reason;
#else
    if (!wake_evaluator_.active()) return;
    const auto summary = wake_evaluator_.End();
    diagnostic_audio_.StopPlayback();
    bool restored = true;
    // The evaluation's dither and clips do not describe the room; relearn the floor.
    wake_noise_energy_q8_ = 0;
    wake_ambient_energy_q8_ = 0;
    if (multinet_ != nullptr && multinet_data_ != nullptr) {
        multinet_->set_det_threshold(multinet_data_, kDetectionThreshold);
        CleanWakeWindowLocked();
        if (summary.command_override) {
            restored = ApplyWakeCommandLocked(wake_identity_.wake_command);
        }
    }
    const auto frontend_stats = wake_frontend_.stats();
    ESP_LOGI(TAG, "Wake input: samples=%u mic1_clips=%u mic2_clips=%u ref_clips=%u",
             static_cast<unsigned>(summary.input_samples),
             static_cast<unsigned>(summary.mic1_clips), static_cast<unsigned>(summary.mic2_clips),
             static_cast<unsigned>(summary.reference_clips));
    ESP_LOGI(TAG, "Wake AEC: dual_frames=%u dual_max_us=%u dual_fallbacks=%u failures=%u nlms_us=%llu fft_us=%llu mask_us=%llu hb_us=%llu",
             static_cast<unsigned>(frontend_stats.dual_frames),
             static_cast<unsigned>(frontend_stats.dual_max_us),
             static_cast<unsigned>(frontend_stats.dual_fallbacks),
             static_cast<unsigned>(frontend_stats.failures),
             static_cast<unsigned long long>(frontend_stats.nlms_us),
             static_cast<unsigned long long>(frontend_stats.fft_us),
             static_cast<unsigned long long>(frontend_stats.mask_us),
             static_cast<unsigned long long>(frontend_stats.hb_us));
    if (frontend_stats.processed_samples && frontend_stats.aec_frames + frontend_stats.bypassed_frames > 0) {
        ESP_LOGI(TAG, "Wake reference: quiet_samples=%llu energy=%llu recovered_frames=%u",
                 static_cast<unsigned long long>(frontend_stats.quiet_reference_samples),
                 static_cast<unsigned long long>(frontend_stats.reference_energy),
                 static_cast<unsigned>(frontend_stats.recovered_frames));
    }
    const double erle_db = frontend_stats.aec_out_energy > 0
        ? 10.0 * std::log10(static_cast<double>(frontend_stats.aec_in_energy) /
                            static_cast<double>(frontend_stats.aec_out_energy))
        : 0.0;
    // Share of one core spent in AEC/AGC relative to the audio it processed.
    const double frontend_cpu_pct = frontend_stats.processed_samples > 0
        ? 100.0 * static_cast<double>(frontend_stats.process_us) /
              (static_cast<double>(frontend_stats.processed_samples) * 1e6 / kSampleRate)
        : 0.0;
    ESP_LOGI(TAG, "Wake evaluation finished: reason=%s threshold_permille=%u fed_ms=%u detections=%u timeouts=%u realignments=%u aec_frames=%u aec_bypassed=%u aec_in_out_db=%.1f frontend_cpu_pct=%.1f restored=%d",
             reason, summary.threshold_permille,
             static_cast<unsigned>(summary.fed_samples / (kSampleRate / 1000)),
             static_cast<unsigned>(summary.detections),
             static_cast<unsigned>(summary.timeouts),
             static_cast<unsigned>(wake_realignments_),
             static_cast<unsigned>(frontend_stats.aec_frames),
             static_cast<unsigned>(frontend_stats.bypassed_frames), erle_db, frontend_cpu_pct,
             restored ? 1 : 0);
    // Drop processed evaluation samples still waiting for a MultiNet chunk.
    wake_frontend_.Reset();
    ClearWakeChunksLocked();
    if (!restored) {
        // A failed graph update leaves no trustworthy command. Going idle makes the wake
        // supervisor re-arm, and that rebuilds the model from the active identity.
        ReleaseWakeModelLocked();
        ++wake_generation_;
        if (mode_ == Mode::kWakeOnly) mode_ = Mode::kIdle;
        on_wake_word_ = {};
        SetErrorLocked("Wake evaluation could not restore the wake command");
    }
#endif
}

bool VoiceAudioFrontend::ReplayDiagnosticAudio() {
#if !RODAKOS_VOICE_HAS_DIAGNOSTICS
    return false;
#else
    if (mutex_ == nullptr || lifecycle_mutex_ == nullptr) return false;
    LifecycleLock lifecycle(lifecycle_mutex_);
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const auto capture_state = aec_diagnostic_capture_.GetStatus().state;
    const bool ready = capture_state != VoiceAecDiagnosticCapture::State::kArmed &&
                       capture_state != VoiceAecDiagnosticCapture::State::kCapturing &&
                       initialized_ && !deinitializing_ && mode_ == Mode::kConversation &&
                       afe_data_ != nullptr && !afe_fetch_stopping_ &&
                       afe_generation_ == conversation_generation_ &&
                       diagnostic_audio_.CanReplay();
    if (ready) {
        diagnostic_audio_.StartPlayback();
    }
    xSemaphoreGive(mutex_);
    if (ready) ESP_LOGI(TAG, "USB diagnostic audio replay started");
    return ready;
#endif
}

bool VoiceAudioFrontend::LoadDiagnosticAudio(const std::string& command) {
#if !RODAKOS_VOICE_HAS_DIAGNOSTICS
    (void)command;
    return false;
#else
    if (mutex_ == nullptr || lifecycle_mutex_ == nullptr) return false;
    LifecycleLock lifecycle(lifecycle_mutex_);
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const auto capture_state = aec_diagnostic_capture_.GetStatus().state;
    const bool capture_busy = capture_state == VoiceAecDiagnosticCapture::State::kArmed ||
                              capture_state == VoiceAecDiagnosticCapture::State::kCapturing;
    const bool wake_mode_ready = mode_ == Mode::kWakeOnly && !diagnostic_audio_.active();
    const bool conversation_mode_ready =
        mode_ == Mode::kConversation && !afe_fetch_stopping_ &&
        diagnostic_audio_.IsIdleOrAtEnd();
    if (!initialized_ || deinitializing_ || capture_busy ||
        (!wake_mode_ready && !conversation_mode_ready) ||
        wake_notification_active_ || wake_notification_pending_ || pending_notification_work_) {
        xSemaphoreGive(mutex_);
        return false;
    }
    const bool accepted = diagnostic_audio_.LoadCommand(command);
    xSemaphoreGive(mutex_);
    return accepted;
#endif
}

bool VoiceAudioFrontend::SubmitAnnounceWork(std::function<void()> task) {
    return QueueNotificationWork(std::move(task), NotificationWorkKind::kAnnounce);
}

bool VoiceAudioFrontend::QueueDiagnosticCommand(std::function<void()> command) {
    return QueueNotificationWork(std::move(command), NotificationWorkKind::kDiagnostic);
}

bool VoiceAudioFrontend::QueueNotificationWork(std::function<void()> work,
                                               NotificationWorkKind kind) {
    if (!work || kind == NotificationWorkKind::kNone ||
        mutex_ == nullptr || lifecycle_mutex_ == nullptr) {
        return false;
    }
    LifecycleLock lifecycle(lifecycle_mutex_);
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool accepted = initialized_ && !deinitializing_ &&
                          wake_notification_task_ != nullptr &&
                          !wake_notification_stopping_ && !wake_notification_active_ &&
                          !wake_notification_pending_ && !pending_notification_work_;
    if (accepted) {
        pending_notification_work_ = std::move(work);
        pending_notification_work_kind_ = kind;
        xTaskNotifyGive(wake_notification_task_);
    }
    xSemaphoreGive(mutex_);
    return accepted;
}

void VoiceAudioFrontend::CaptureTaskEntry(void* arg) {
    static_cast<VoiceAudioFrontend*>(arg)->CaptureTask();
}
void VoiceAudioFrontend::AfeFetchTaskEntry(void* arg) { static_cast<VoiceAudioFrontend*>(arg)->AfeFetchTask(); }

void VoiceAudioFrontend::WakeNotificationTaskEntry(void* arg) {
    auto* owner = static_cast<VoiceAudioFrontend*>(arg);
    if (owner == nullptr) {
        vTaskDelete(nullptr);
        return;
    }
    // Wake callbacks open sockets on this long-lived task. lwIP then allocates an 84 B
    // per-thread semaphore from internal RAM and keeps it. Allocate it here, before a
    // Camera session fragments the heap, so it cannot later split the only 8 KiB block.
    netconn_thread_init();

    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        std::function<void(const std::string&)> callback;
        std::function<void()> notification_work;
        NotificationWorkKind notification_work_kind = NotificationWorkKind::kNone;
        std::string wake_word;
        bool stopping = false;
        bool should_notify = false;
        if (owner->mutex_ != nullptr) {
            xSemaphoreTake(owner->mutex_, portMAX_DELAY);
            stopping = owner->wake_notification_stopping_;
            if (!stopping) {
                owner->wake_notification_active_ = true;
                notification_work = std::move(owner->pending_notification_work_);
                notification_work_kind = owner->pending_notification_work_kind_;
                owner->pending_notification_work_kind_ = NotificationWorkKind::kNone;
            }
            if (!stopping && owner->wake_notification_pending_) {
                callback = std::move(owner->pending_wake_callback_);
                wake_word = std::move(owner->pending_wake_word_);
                should_notify = owner->initialized_ &&
                                owner->wake_generation_ ==
                                    owner->pending_wake_generation_ &&
                                static_cast<bool>(callback);
                owner->wake_notification_pending_ = false;
                owner->pending_wake_generation_ = 0;
            }
            xSemaphoreGive(owner->mutex_);
        }

        if (stopping) {
            vTaskSuspend(nullptr);
            continue;
        }
        if (should_notify) {
            callback(wake_word);
            ESP_LOGI(TAG,
                     "Wake notification handled: stack_min_free=%u bytes",
                     static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr) *
                                           sizeof(StackType_t)));
        }
        if (notification_work) {
            notification_work();
            const char* label = notification_work_kind == NotificationWorkKind::kAnnounce
                                    ? "Voice announce work"
                                    : "USB voice diagnostic";
            ESP_LOGI(TAG, "%s handled: stack_min_free=%u bytes", label,
                     static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr) *
                                           sizeof(StackType_t)));
        }
        if (owner->mutex_ != nullptr) {
            xSemaphoreTake(owner->mutex_, portMAX_DELAY);
            owner->wake_notification_active_ = false;
            xSemaphoreGive(owner->mutex_);
        }
    }
}

bool VoiceAudioFrontend::InitModelLocked() {
#if !RODAKOS_VOICE_HAS_LOCAL_WAKE
    wake_model_ready_ = true;
    return true;
#else
    if (multinet_data_ != nullptr && wake_model_ready_) {
        return true;
    }
    if (multinet_data_ != nullptr) {
        ReleaseWakeModelLocked();
    }

    const bool retain_models = models_ != nullptr;
    if (!retain_models) models_ = srmodel_load(rodakos_voice_models_start);
    const auto fail = [this, retain_models]() {
        if (retain_models) ReleaseWakeModelLocked();
        else ReleaseModelLocked();
        return false;
    };
    if (models_ == nullptr) {
        SetErrorLocked("Embedded speech model unavailable");
        return fail();
    }
    if (models_->num <= 0) {
        SetErrorLocked("Embedded speech model list is empty");
        return fail();
    }

    char* model_name = esp_srmodel_filter(models_, ESP_MN_PREFIX, "cn");
    if (model_name == nullptr) {
        SetErrorLocked("Chinese MultiNet model unavailable");
        return fail();
    }
    // ESP-SR 2.2.2 的 mn5q8_cn 与 mn7_cn create/destroy 拥有全局命令表；新模型需重新核验合同。
    if (std::strcmp(model_name, "mn5q8_cn") != 0 && std::strcmp(model_name, "mn7_cn") != 0) {
        SetErrorLocked("Unsupported MultiNet command ownership contract");
        return fail();
    }

    multinet_ = esp_mn_handle_from_name(model_name);
    if (multinet_ == nullptr) {
        SetErrorLocked("MultiNet runtime unavailable");
        return fail();
    }

    multinet_data_ = multinet_->create(model_name, kDetectionDurationMs);
    if (multinet_data_ == nullptr) {
        SetErrorLocked("MultiNet initialization failed");
        return fail();
    }

    multinet_->set_det_threshold(multinet_data_, kDetectionThreshold);
    // create 已创建命令表；此处只登记命令，失败时也统一由 destroy 释放。
    if (!RegisterWakeCandidates(wake_identity_.wake_command)) {
        SetErrorLocked("Wake command registration failed");
        return fail();
    }
    if (esp_mn_commands_update() != nullptr) {
        SetErrorLocked("Wake command is unsupported by the speech model");
        return fail();
    }
    wake_chunk_samples_ = static_cast<size_t>(multinet_->get_samp_chunksize(multinet_data_));
    if (wake_chunk_samples_ == 0) {
        SetErrorLocked("Invalid MultiNet audio chunk size");
        return fail();
    }

    wake_model_ready_ = true;
    return true;
#endif
}

bool VoiceAudioFrontend::StartAfe(uint32_t generation) {
#if defined(RODAKOS_RELEASE_TESTS)
    InitializeVoiceTickObserver();
    VoiceTickBeginSnapshot tick_begin{};
#endif
    // Lifecycle transitions are serialized; workers only see a published instance.
    xSemaphoreTake(mutex_, portMAX_DELAY);
    afe_config_t* afe_config = afe_config_init("MR", nullptr, AFE_TYPE_VC, AFE_MODE_HIGH_PERF);
    if (afe_config == nullptr) { SetErrorLocked("AFE configuration failed"); xSemaphoreGive(mutex_); return false; }
    afe_config->aec_mode = AEC_MODE_VOIP_HIGH_PERF;
    afe_config->vad_mode = VAD_MODE_0;
    afe_config->vad_model_name = nullptr;
    afe_config->vad_min_speech_ms = 128;
    afe_config->vad_min_noise_ms = 200;
    afe_config->vad_delay_ms = 128;
    afe_config->vad_mute_playback = false;
    afe_config->vad_init = true;
#if CONFIG_USE_DEVICE_AEC
    afe_config->aec_init = true;
#else
    afe_config->aec_init = false;
#endif
    afe_config->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;
    afe_config->afe_ringbuf_size = kAfeRingFrames;
    afe_iface_ = esp_afe_handle_from_config(afe_config);
    afe_data_ = afe_iface_ ? afe_iface_->create_from_config(afe_config) : nullptr;
    afe_config_free(afe_config);
    if (afe_data_ == nullptr) { afe_iface_ = nullptr; SetErrorLocked("AFE initialization failed"); xSemaphoreGive(mutex_); return false; }
    const int feed_samples = afe_iface_->get_feed_chunksize(afe_data_);
    const int fetch_samples = afe_iface_->get_fetch_chunksize(afe_data_);
#if CONFIG_USE_DEVICE_AEC
    constexpr int expected_feed_samples = 256;
#else
    constexpr int expected_feed_samples = 160;
#endif
    if (feed_samples != expected_feed_samples || fetch_samples != 512 ||
        afe_iface_->reset_buffer == nullptr || afe_iface_->reset_vad == nullptr ||
        afe_iface_->get_feed_channel_num(afe_data_) != 2 ||
        afe_iface_->get_fetch_channel_num(afe_data_) != 1 ||
        afe_iface_->get_samp_rate(afe_data_) != kSampleRate) {
        afe_iface_->destroy(afe_data_);
        afe_data_ = nullptr;
        afe_iface_ = nullptr;
        SetErrorLocked("Invalid AFE MR input format");
        xSemaphoreGive(mutex_);
        return false;
    }
    afe_generation_ = generation;
    afe_fetch_stopping_ = false;
    afe_feed_started_ = false;
    afe_fetch_bytes_ = static_cast<size_t>(fetch_samples) * sizeof(int16_t);
    afe_feed_max_bytes_ = ((static_cast<size_t>(feed_samples) + 159) / 160) * kAfeWebRtcBytes;
    afe_capacity_bytes_ = afe_fetch_bytes_ * kAfeRingFrames;
    afe_credit_bytes_ = afe_uncertain_bytes_ = 0;
    afe_resync_pending_ = false;
    afe_stream_epoch_ = 0;
    afe_feed_calls_ = afe_feed_returns_ = afe_feed_errors_ = 0;
    afe_started_us_ = esp_timer_get_time();
    output_mixer_.SetEnabled(RODAKOS_VOICE_WIDEBAND_BYPASS != 0);
    output_mixer_.Reset(generation, afe_stream_epoch_);
#if defined(RODAKOS_RELEASE_TESTS)
    BeginVoiceTickObservation(generation, 0, afe_started_us_, &tick_begin);
#endif
    ESP_LOGI(TAG, "AFE flow ready: generation=%u feed_samples=%d fetch_bytes=%u capacity=%u",
             static_cast<unsigned>(generation), feed_samples,
             static_cast<unsigned>(afe_fetch_bytes_), static_cast<unsigned>(afe_capacity_bytes_));
    if (xTaskCreatePinnedToCoreWithCaps(AfeFetchTaskEntry, "afe_fetch", 6144, this, 4,
                                &afe_fetch_task_, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        afe_iface_->destroy(afe_data_); afe_data_ = nullptr; afe_iface_ = nullptr;
        SetErrorLocked("AFE fetch task creation failed"); xSemaphoreGive(mutex_);
#if defined(RODAKOS_RELEASE_TESTS)
        LogVoiceTickBegin(generation, 0, tick_begin);
        ObserveVoiceTickBoundary("fetch_create_failed", generation, 0, tick_begin.token, 0,
                                 esp_timer_get_time(), true);
#endif
        return false;
    }
    xSemaphoreGive(mutex_);
#if defined(RODAKOS_RELEASE_TESTS)
    LogVoiceTickBegin(generation, 0, tick_begin);
#endif
    return true;
}

void VoiceAudioFrontend::ReleaseWakeModelLocked() {
#if RODAKOS_VOICE_HAS_LOCAL_WAKE
    if (multinet_data_ != nullptr && multinet_ != nullptr) {
        multinet_->destroy(multinet_data_);
    }
    multinet_data_ = nullptr;
    multinet_ = nullptr;
#endif
    wake_chunk_samples_ = 0;
    wake_model_ready_ = false;
}

void VoiceAudioFrontend::ReleaseModelLocked() {
    ReleaseWakeModelLocked();
#if RODAKOS_VOICE_HAS_LOCAL_WAKE
    if (models_ != nullptr) {
        esp_srmodel_deinit(models_);
        models_ = nullptr;
    }
#endif
}

bool VoiceAudioFrontend::EnsureCaptureTaskLocked() {
    if (task_ != nullptr) {
        task_running_ = true;
        return true;
    }

    const auto previous_retirement = capture_retirement_ticket_;
    auto retirement = ReserveTaskRetirement(
        capture_retirement_owner_, CaptureTaskEntry, this);
    if (!retirement) {
        SetErrorLocked("Voice capture task retirement unavailable");
        return false;
    }
    capture_retirement_ticket_ = retirement;
    task_running_ = true;
    TaskHandle_t created_task = nullptr;
#if CONFIG_SOC_CPU_CORES_NUM > 1
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        TaskRetirementEntry, "voice_frontend", 8192, TaskRetirementContext(retirement),
        4, &created_task, 0,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created = xTaskCreateWithCaps(
        TaskRetirementEntry, "voice_frontend", 8192, TaskRetirementContext(retirement),
        4, &created_task,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
    if (created != pdPASS) {
        CancelTaskRetirement(retirement);
        capture_retirement_ticket_ = previous_retirement;
        task_running_ = false;
        task_ = nullptr;
        SetErrorLocked("Voice capture task creation failed");
        return false;
    }
    task_ = created_task;
    PublishTaskRetirement(retirement, created_task);
    return true;
}

bool VoiceAudioFrontend::EnsureWakeNotificationTaskLocked() {
    if (wake_notification_task_ != nullptr) {
        return true;
    }

    wake_notification_stopping_ = false;
    // 回调会读取 NVS；SPI Flash 临时关闭外部 RAM cache 时，任务栈必须位于内部 SRAM。
    const BaseType_t created = xTaskCreate(
        WakeNotificationTaskEntry, "wake_notify", 6144, this, 4,
        &wake_notification_task_);
    if (created != pdPASS) {
        wake_notification_task_ = nullptr;
        SetErrorLocked("Wake notification task unavailable");
        return false;
    }
    ESP_LOGI(TAG,
             "Wake notification task ready in internal SRAM: free=%u largest=%u",
             static_cast<unsigned>(
                 heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
             static_cast<unsigned>(
                 heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
    return true;
}

bool VoiceAudioFrontend::EnsureInputForMode(Mode mode) {
    if (mode == Mode::kIdle) {
        return true;
    }
    const int priority = mode == Mode::kConversation
                             ? kConversationInputPriority
                             : kWakeInputPriority;
    const char* owner = mode == Mode::kConversation
                            ? kConversationAudioInputOwner
                            : kWakeAudioInputOwner;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (mode_ != mode) {
        xSemaphoreGive(mutex_);
        return false;
    }
    using GainProfile = AudioCodecInput::InputGainProfile;
    bool use_reference = mode == Mode::kConversation;
#if RODAKOS_VOICE_HAS_LOCAL_WAKE
    use_reference = use_reference || wake_frontend_.aec_active();
#endif
    bool use_adc_headroom = use_reference && mic_selector_.needs_adc_headroom();
    if (mode == Mode::kConversation) {
        const bool high_volume_playback =
            use_reference && read_volume_ != nullptr &&
            read_volume_() >= kHighPlaybackHeadroomVolume;
        if (!use_adc_headroom &&
            (playback_epoch_.load(std::memory_order_acquire) & 1U) &&
            (adc_headroom_active_ || high_volume_playback)) {
            // Pre-engage 24 dB at playback start when volume >= 75 (including default Vol 80)
            // and keep it latched across inter-clause TTS pauses so the linear AEC path never
            // steps mid-reply.
            use_adc_headroom = true;
        }
        if (use_adc_headroom) {
            adc_headroom_non_playback_started_ = false;
            adc_headroom_non_playback_since_us_ = 0;
        } else {
            const int64_t now_us = esp_timer_get_time();
            if (adc_headroom_active_ && adc_headroom_speech_hold_active_ &&
                now_us < adc_headroom_speech_hold_until_us_) {
                if (!adc_headroom_non_playback_started_) {
                    adc_headroom_non_playback_started_ = true;
                    adc_headroom_non_playback_since_us_ = now_us;
                }
                use_adc_headroom =
                    now_us >= adc_headroom_non_playback_since_us_ &&
                    now_us - adc_headroom_non_playback_since_us_ < kAdcHeadroomMaxSpeechHoldUs;
            }
            if (!use_adc_headroom) {
                adc_headroom_speech_hold_active_ = false;
                adc_headroom_speech_hold_until_us_ = 0;
                adc_headroom_non_playback_started_ = false;
                adc_headroom_non_playback_since_us_ = 0;
            }
        }
    }
    int mic_gain = use_adc_headroom ? kHighPlaybackInputGain : kInputGain;
    if (mode == Mode::kWakeOnly && use_reference) {
        mic_gain = kInputGain - mic_selector_.wake_gain_reduction_db();
        use_adc_headroom = mic_gain < kInputGain;
    }
    const auto reference = use_reference
        ? ReferenceForVolume(read_volume_, use_adc_headroom)
        : ReferenceSetting{GainProfile::kUniform, VoiceMicSelector::kReferenceHeadroomLevel};
    const bool was_open = input_open_;
    const bool opened = input_.OpenForOwner(owner, priority, kSampleRate, kInputChannels,
                                            kBitsPerSample, mic_gain, kInputChannelMask,
                                            reference.profile);
    const bool keep_streaming = !opened && was_open && input_.IsOpen();
    const bool ready = opened || keep_streaming;
    input_open_ = ready;
    if (mode == Mode::kConversation) {
        if (opened) {
            const bool next_headroom = use_adc_headroom;
            if (adc_headroom_has_read_ && adc_headroom_active_ != next_headroom) {
                adc_gain_settle_samples_ = kAdcGainSettleSamples;
                adc_aec_reconverge_samples_ = kAdcAecReconvergeSamples;
            }
            adc_headroom_active_ = next_headroom;
        } else if (keep_streaming) {
            if (adc_headroom_has_read_ && adc_headroom_active_ != use_adc_headroom) {
                adc_gain_settle_samples_ = kAdcGainSettleSamples;
                adc_aec_reconverge_samples_ = kAdcAecReconvergeSamples;
            }
        } else {
            adc_headroom_active_ = false;
        }
    }
    if (opened) {
        reference_headroom_level_ = reference.headroom_level;
        last_error_.clear();
    } else if (!keep_streaming) {
        last_error_ = mode == Mode::kWakeOnly
                          ? "Microphone unavailable for wake-word monitoring"
                          : "Microphone unavailable for assistant session";
    }
    xSemaphoreGive(mutex_);
    // Capture may already have published the next read failure.
    return ready;
}

void VoiceAudioFrontend::CaptureTask() {
    int idle_iterations = 0;
    std::vector<int16_t> afe_feed_buffer;
    std::vector<int16_t> samples;
    std::vector<int16_t> selected_samples;
    std::vector<int16_t> mixer_ref_samples;
    uint32_t feed_generation = 0;
    uint32_t feed_epoch = 0;
    uint32_t analysis_epoch = 0;
#if RODAKOS_VOICE_HAS_DUAL_MIC_DUCK
    uint32_t analysis_volume_epoch = 0;
    uint32_t analysis_revocation = 0;
#endif
    uint32_t read_sequence = 0;
    while (true) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        const bool task_running = task_running_;
        const Mode mode = mode_;
        const uint32_t generation = conversation_generation_;
        const uint32_t read_epoch = afe_stream_epoch_;
        const uint32_t playback = playback_epoch_.load(std::memory_order_acquire);
        const uint32_t revocation = PlaybackDuckRevocationEpoch();
        const uint32_t wake_generation = wake_generation_;
        const size_t read_samples = ResolveReadSamples(mode) * kInputChannels;
        xSemaphoreGive(mutex_);

        if (!task_running) {
            break;
        }
        if (mode == Mode::kIdle || read_samples == 0) {
            afe_feed_buffer.clear();
            ++idle_iterations;
            xSemaphoreTake(mutex_, portMAX_DELAY);
            const int close_threshold =
                wake_handoff_pending_ ? kHandoffCloseIterations : kIdleCloseIterations;
            if (idle_iterations >= close_threshold) {
                if (mode_ == Mode::kIdle && !conversation_starting_) {
                    wake_handoff_pending_ = false;
                    input_.CloseForOwner(kWakeAudioInputOwner);
                    input_.CloseForOwner(kConversationAudioInputOwner);
                    input_open_ = false;
                    ResetAdcHeadroomLocked();
                }
                idle_iterations = 0;
            }
            xSemaphoreGive(mutex_);
            vTaskDelay(kIdleDelay);
            continue;
        }

        idle_iterations = 0;
        if (mode == Mode::kConversation)
            afe_producer_diagnostics_.Publish(AfeProducerStage::kInputOpen, generation, read_epoch,
                                              read_sequence, esp_timer_get_time());
        if (!EnsureInputForMode(mode)) {
            vTaskDelay(kInputRetryDelay);
            continue;
        }

        samples.resize(read_samples);
        const char* owner = mode == Mode::kConversation
                                ? kConversationAudioInputOwner
                                : kWakeAudioInputOwner;
        const int64_t read_begin_us = mode == Mode::kConversation ? esp_timer_get_time() : 0;
#if RODAKOS_VOICE_HAS_DUAL_MIC_DUCK
        const auto volume = (playback & 1U) && read_duck_volume_
            ? read_duck_volume_() : DuckVolume{0, 0};
#endif
        if (mode == Mode::kConversation)
            afe_producer_diagnostics_.Publish(AfeProducerStage::kRawRead, generation, read_epoch,
                                              ++read_sequence, read_begin_us);
        const bool read_ok = input_.ReadForOwner(owner, samples.data(),
                                                static_cast<int>(samples.size() * sizeof(int16_t)));
        const int64_t raw_observed_us = esp_timer_get_time();
        if (mode == Mode::kConversation)
            afe_producer_diagnostics_.Publish(read_ok ? AfeProducerStage::kReadReturned
                                                       : AfeProducerStage::kReadFailed,
                generation, read_epoch, read_sequence, raw_observed_us,
                read_ok ? static_cast<int32_t>(samples.size() / kInputChannels) : 0,
                AfeElapsedUs(read_begin_us, raw_observed_us));
        if (!read_ok) {
            afe_feed_buffer.clear();
            xSemaphoreTake(mutex_, portMAX_DELAY);
            if (mode == Mode::kConversation) {
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
                aec_diagnostic_capture_.MarkDiscontinuity(true, generation);
#endif
                output_mixer_.InvalidateContinuity();
                analysis_epoch = 0;
                RevokeDuckLocked();
                adc_headroom_active_ = false;
            }
            input_open_ = false;
            if (mode_ == mode) {
                last_error_ = mode == Mode::kWakeOnly
                                  ? "Microphone read failed during wake-word monitoring"
                                  : "Microphone read failed during assistant session";
            }
            xSemaphoreGive(mutex_);
            vTaskDelay(kInputRetryDelay);
            continue;
        }

        if (mode == Mode::kConversation) {
            afe_producer_diagnostics_.Publish(AfeProducerStage::kFeedAdmission, generation, read_epoch,
                                              read_sequence, esp_timer_get_time());
            xSemaphoreTake(mutex_, portMAX_DELAY);
            const bool can_feed = mode_ == mode && generation == conversation_generation_ &&
                                  afe_data_ != nullptr && !afe_fetch_stopping_ && !afe_resync_pending_ &&
                                  read_epoch == afe_stream_epoch_;
            const uint32_t stream_epoch = afe_stream_epoch_;
            bool transitioning = false;
            bool adc_headroom_snapshot = false;
            if (can_feed) {
                afe_feed_active_ = true;
                // EnsureInputForMode set this for the read that just returned; the selector
                // update below only affects the next read.
                if (adc_headroom_active_) {
                    adc_headroom_last_read_valid_ = true;
                    adc_headroom_last_read_us_ = raw_observed_us;
                }
                adc_headroom_has_read_ = true;
                const size_t read_frames = samples.size() / kInputChannels;
                const bool gain_settling = adc_gain_settle_samples_ > 0;
                if (gain_settling) {
                    adc_gain_settle_samples_ -=
                        std::min(adc_gain_settle_samples_, read_frames);
                    adc_gain_transition_valid_ = true;
                    adc_gain_transition_last_read_us_ = raw_observed_us;
                }
                SelectMainMicrophone(samples, selected_samples);
                if (!gain_settling && adc_aec_reconverge_samples_ > 0 &&
                    mic_selector_.playback_hold()) {
                    adc_aec_reconverge_samples_ -=
                        std::min(adc_aec_reconverge_samples_, read_frames);
                    adc_gain_transition_valid_ = true;
                    adc_gain_transition_last_read_us_ = raw_observed_us;
                }
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
                aec_diagnostic_capture_.AppendRaw(samples.data(), samples.size() / kInputChannels,
                    generation, raw_observed_us, mic_selector_.selected_slot());
                diagnostic_audio_.ReplacePlaybackSamples(selected_samples);
#endif
                mixer_ref_samples.resize(read_frames);
                for (size_t i = 0; i < read_frames; ++i) {
                    mixer_ref_samples[i] = samples[i * kInputChannels + 1];
                }
                VoiceConversationOutputMixer::CaptureState mixer_state{};
                mixer_state.playback_pending =
                    playback_output_pending_.load(std::memory_order_acquire) != 0;
                mixer_state.playback_active = (playback & 1U) != 0;
                mixer_state.adc_headroom = adc_headroom_active_;
                mixer_state.gain_settling = gain_settling;
                output_mixer_.PushRaw(selected_samples.data(), mixer_ref_samples.data(),
                                      read_frames, mixer_state);
                RecordConversationInputPowerLocked(
                    selected_samples, raw_observed_us, adc_headroom_active_ && !gain_settling);
                adc_headroom_snapshot = adc_headroom_active_;
                transitioning = GainTransitionLocked(raw_observed_us);
            } else if (mode_ == mode && generation == conversation_generation_ &&
                       afe_data_ != nullptr && (afe_resync_pending_ || read_epoch != afe_stream_epoch_)) {
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
                // 此 raw read 已消耗但未 AppendRaw；取消/旧代不计入当前 capture。
                aec_diagnostic_capture_.MarkDiscontinuity(true, generation);
#endif
                analysis_epoch = 0;
                RevokeDuckLocked();
            }
            xSemaphoreGive(mutex_);
            if (can_feed) {
                afe_producer_diagnostics_.Publish(AfeProducerStage::kPrepareFeed, generation, stream_epoch,
                    read_sequence, esp_timer_get_time(), static_cast<int32_t>(afe_feed_buffer.size() / 2));
                if (feed_generation != generation || feed_epoch != stream_epoch) {
                    afe_feed_buffer.clear();
                    feed_generation = generation;
                    feed_epoch = stream_epoch;
                    analysis_epoch = 0;
                }
                // Analyze the raw read before the AFE can evict it from cache.
                // StopAfe waits for this lease and the epoch check follows the feed.
                bool request = false;
                bool duck_revoked = false;
#if RODAKOS_VOICE_HAS_DUAL_MIC_DUCK
                if (dual_mic_.enabled() && (playback & 1U)) {
                    if (analysis_epoch != playback || analysis_volume_epoch != volume.epoch ||
                        analysis_revocation != revocation) {
                        dual_mic_.ResetPlayback();
                        analysis_epoch = playback;
                        analysis_volume_epoch = volume.epoch;
                        duck_revoked = true;
                    }
                    const int effective = read_duck_volume_ ? volume.effective :
                        (read_volume_ ? read_volume_() : 0);
                    const bool pending_headroom =
                        effective >= kHighPlaybackHeadroomVolume && !adc_headroom_snapshot;
                    const bool effective_transition = transitioning || pending_headroom;
                    if (effective < VoiceDualMicSidechannel::kMinActiveVolume ||
                        effective_transition) {
                        duck_revoked = true;
                    }
                    request = dual_mic_.Process(samples.data(), samples.size() / kInputChannels,
                                                effective, true, effective_transition) &&
                              effective >= VoiceDualMicSidechannel::kMinActiveVolume;
                }
#else
                (void)transitioning;
                (void)adc_headroom_snapshot;
                (void)analysis_epoch;
#endif
                for (size_t i = 0; i < samples.size() / kInputChannels; ++i) {
                    afe_feed_buffer.push_back(selected_samples[i]);
                    afe_feed_buffer.push_back(samples[i * 4 + 1]);
                }
                const size_t feed_size = static_cast<size_t>(afe_iface_->get_feed_chunksize(afe_data_)) * 2;
                while (feed_size > 0 && afe_feed_buffer.size() >= feed_size) {
                    xSemaphoreTake(mutex_, portMAX_DELAY);
                    if (afe_resync_pending_) {
                        // 重同步会丢弃旧输入尾部，避免把 reset 前后数据重新拼成连续输入。
                        afe_feed_buffer.clear();
                        xSemaphoreGive(mutex_);
                        break;
                    }
                    afe_feed_started_ = true;
                    const unsigned feed_call = ++afe_feed_calls_;
                    const int64_t feed_started_us = esp_timer_get_time();
                    const int64_t afe_started_us = afe_started_us_;
                    afe_producer_diagnostics_.Publish(AfeProducerStage::kFeedAdmitted, generation, stream_epoch,
                        feed_call, feed_started_us, static_cast<int32_t>(afe_feed_buffer.size() / 2));
                    xSemaphoreGive(mutex_);
                    // The marker-to-return interval includes scheduling and SDK waits, not DSP CPU time.
                    const int64_t api_begin_us = esp_timer_get_time();
                    afe_producer_diagnostics_.Publish(AfeProducerStage::kApiBoundary, generation, stream_epoch,
                                                      feed_call, api_begin_us);
#if defined(RODAKOS_RELEASE_TESTS)
                    const auto feed_progress_ticket = ArmVoiceFeedProgress(
                        generation, stream_epoch, feed_call,
                        reinterpret_cast<uintptr_t>(xTaskGetCurrentTaskHandle()),
                        api_begin_us, afe_started_us);
#endif
                    const int written = afe_iface_->feed(afe_data_, afe_feed_buffer.data());
                    const int64_t api_return_us = esp_timer_get_time();
#if defined(RODAKOS_RELEASE_TESTS)
                    VoiceFeedProgressSnapshot feed_progress;
                    CloseVoiceFeedProgress(feed_progress_ticket, api_return_us, feed_progress);
#endif
                    afe_producer_diagnostics_.Publish(AfeProducerStage::kReturnedWaitPublish, generation,
                        stream_epoch, feed_call, api_return_us, written, AfeElapsedUs(api_begin_us, api_return_us));
                    xSemaphoreTake(mutex_, portMAX_DELAY);
                    ++afe_feed_returns_;
                    const bool current = mode_ == Mode::kConversation &&
                                         generation == conversation_generation_;
                    const bool valid = written > 0 &&
                        static_cast<size_t>(written) <= afe_feed_max_bytes_ &&
                        static_cast<size_t>(written) % kAfeWebRtcBytes == 0;
                    const bool overflow = valid && (afe_credit_bytes_ > afe_capacity_bytes_ ||
                        static_cast<size_t>(written) > afe_capacity_bytes_ - afe_credit_bytes_);
                    if (valid && !overflow) {
                        afe_credit_bytes_ += static_cast<size_t>(written);
                    } else if (current) {
                        ++afe_feed_errors_;
                        InvalidateAfeContinuityLocked();
                        // 0 是本次输出被丢弃；其他异常可能已写部分数据，须在无 feed 时重同步。
                        if (written != 0 || afe_uncertain_bytes_ != 0) afe_resync_pending_ = true;
                    }
                    const int64_t published_us = esp_timer_get_time();
                    afe_producer_diagnostics_.Publish(AfeProducerStage::kCreditPublished, generation,
                        stream_epoch, feed_call, published_us, written, AfeElapsedUs(api_return_us, published_us));
                    const unsigned feed_errors = afe_feed_errors_;
                    const unsigned credits = static_cast<unsigned>(afe_credit_bytes_);
                    const bool resync = afe_resync_pending_;
                    const bool report_error = current && (!valid || overflow) &&
                                              (feed_errors == 1 || feed_errors % 100 == 0);
                    if (!afe_fetch_stopping_ && afe_fetch_task_ != nullptr &&
                        (afe_credit_bytes_ >= afe_fetch_bytes_ || afe_resync_pending_)) {
                        xTaskNotifyGive(afe_fetch_task_);
                    }
                    xSemaphoreGive(mutex_);
#if defined(RODAKOS_RELEASE_TESTS)
                    LogVoiceFeedProgress("complete", feed_progress, published_us);
#endif
                    if (report_error)
                        ESP_LOGW(TAG, "AFE feed rejected: count=%u returned=%d credits=%u resync=%d",
                                 feed_errors, written, credits, resync);
                    if (feed_call == 1) {
                        ESP_LOGI(TAG, "AFE first feed: generation=%u begin_ms=%lld before_api_us=%u api_wall_us=%u return_to_publish_us=%u written=%d",
                                 static_cast<unsigned>(generation),
                                 static_cast<long long>((feed_started_us - afe_started_us) / 1000),
                                 static_cast<unsigned>(AfeElapsedUs(feed_started_us, api_begin_us)),
                                 static_cast<unsigned>(AfeElapsedUs(api_begin_us, api_return_us)),
                                 static_cast<unsigned>(AfeElapsedUs(api_return_us, published_us)), written);
                    }
                    afe_feed_buffer.erase(afe_feed_buffer.begin(), afe_feed_buffer.begin() + feed_size);
                }
                xSemaphoreTake(mutex_, portMAX_DELAY);
                // A dropped feed or fetch can invalidate continuity without a full AFE reset.
                const bool current = generation == conversation_generation_ &&
                    stream_epoch == afe_stream_epoch_ && !afe_resync_pending_ &&
                    playback == playback_epoch_.load(std::memory_order_acquire) &&
                    revocation == PlaybackDuckRevocationEpoch();
                if (request && current) {
                    duck_published_ms_.store(static_cast<uint32_t>(raw_observed_us / 1000),
                                             std::memory_order_release);
#if RODAKOS_VOICE_HAS_DUAL_MIC_DUCK
                    duck_volume_epoch_.store(volume.epoch, std::memory_order_release);
#endif
                    duck_epoch_.store(playback, std::memory_order_release);
                } else if (!current || duck_revoked) {
                    if (!current) analysis_epoch = 0;
                    RevokeDuckLocked();
                } else {
                    duck_epoch_.store(0, std::memory_order_release);
                }
#if RODAKOS_VOICE_HAS_DUAL_MIC_DUCK
                analysis_revocation = PlaybackDuckRevocationEpoch();
#endif
                afe_feed_active_ = false;
                if (!afe_fetch_stopping_ && afe_fetch_task_ != nullptr && afe_resync_pending_) {
                    xTaskNotifyGive(afe_fetch_task_);
                }
                xSemaphoreGive(mutex_);
            }
            afe_producer_diagnostics_.Publish(AfeProducerStage::kBetweenReads, generation, read_epoch,
                read_sequence, esp_timer_get_time(), static_cast<int32_t>(afe_feed_buffer.size() / 2));
        } else if (mode == Mode::kWakeOnly) {
            FeedWakeSamples(samples, selected_samples, wake_generation);
        }
        // No sleep after a successful read. At 100 Hz vTaskDelay(1) is a whole 10 ms tick; with
        // AEC working during playback, read + feed + sleep took about 22 ms per 20 ms block, so
        // the 90 ms I2S RX ring overflowed and about 10% of microphone audio was lost. The
        // sample-counted frame clock then fell seconds behind and barge-in rejected every frame
        // as stale. A successful read blocks on DMA once the loop has caught up, which already
        // lets IDLE0 run; failed reads and idle mode still sleep above.
    }

    input_.CloseForOwner(kWakeAudioInputOwner);
    input_.CloseForOwner(kConversationAudioInputOwner);
    xSemaphoreTake(mutex_, portMAX_DELAY);
    input_open_ = false;
    task_ = nullptr;
    xSemaphoreGive(mutex_);
}

void VoiceAudioFrontend::StopAfe() {
    // mode is already idle: no new feed leases. Keep fetch draining until the
    // last feed returns, without holding the mutex needed by the consumer.
    while (true) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        const bool feeding = afe_feed_active_;
        if (!feeding) {
            afe_fetch_stopping_ = true;
            if (afe_fetch_task_ != nullptr) xTaskNotifyGive(afe_fetch_task_);
        }
        xSemaphoreGive(mutex_);
        if (!feeding) break;
        vTaskDelay(1);
    }
    TaskHandle_t worker = afe_fetch_task_;
    if (worker != nullptr) {
        while (eTaskGetState(worker) != eSuspended) vTaskDelay(1);
        vTaskDeleteWithCaps(worker);
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    afe_fetch_task_ = nullptr;
    if (afe_data_ != nullptr) afe_iface_->destroy(afe_data_);
    afe_data_ = nullptr;
    afe_iface_ = nullptr;
    xSemaphoreGive(mutex_);
}

void VoiceAudioFrontend::AfeFetchTask() {
#if defined(RODAKOS_RELEASE_TESTS)
    uint32_t tick_token = 0;
    bool tick_initialized = false;
    uint32_t tick_epoch = 0;
#endif
    unsigned fetch_errors = 0;
    unsigned cancelled_results = 0;
    unsigned stalls = 0;
    unsigned resyncs = 0;
    unsigned resync_errors = 0;
    unsigned resync_discarded = 0;
    unsigned fetch_calls = 0;
    bool output_started = false;
    bool fetch_started = false;
    bool stall_reported = false;
    int64_t waiting_since_us = 0;
    int64_t last_observation_us = 0;
    int64_t last_fetch_return_us = 0;
    int64_t last_successful_fetch_us = 0;
    uint32_t waiting_max_observation_gap_us = 0;
    uint32_t waiting_max_observation_lock_us = 0;
    AfeGapWindow gap;
    uint32_t generation = 0;
    while (true) {
        const int64_t lock_begin_us = esp_timer_get_time();
        xSemaphoreTake(mutex_, portMAX_DELAY);
        const int64_t acquired_us = esp_timer_get_time();
        const uint32_t observation_gap_us = last_observation_us == 0 ? 0 :
            AfeElapsedUs(last_observation_us, acquired_us);
        const uint32_t observation_lock_us = AfeElapsedUs(lock_begin_us, acquired_us);
        last_observation_us = acquired_us;
        if (gap.began_us != 0) {
            gap.max_observation_gap_us = std::max(gap.max_observation_gap_us, observation_gap_us);
            gap.max_observation_lock_us = std::max(gap.max_observation_lock_us, observation_lock_us);
        }
        const bool stopping = afe_fetch_stopping_;
        generation = afe_generation_;
        const uint32_t epoch = afe_stream_epoch_;
#if defined(RODAKOS_RELEASE_TESTS)
        if (!tick_initialized) {
            tick_token = CurrentVoiceTickObservation(generation, epoch);
            tick_initialized = true;
        }
        tick_epoch = epoch;
#endif
        const bool active = mode_ == Mode::kConversation && generation == conversation_generation_;
        if (!stopping && active && afe_resync_pending_ && !afe_feed_active_) {
#if defined(RODAKOS_RELEASE_TESTS)
            const uint32_t resync_gap_id = gap.began_us != 0 ? gap.first_stall : 0;
#endif
            // Only this worker reads; admission is stopped and existing leases have returned.
            // Reset retains the SDK's WebRTC tail, so output continues using actual byte credits.
            const int reset = afe_iface_->reset_buffer(afe_data_);
            const int reset_vad = afe_iface_->reset_vad(afe_data_);
            const bool reset_ok = reset == 1 && reset_vad == 1;
            if (reset_ok) {
                afe_credit_bytes_ = afe_uncertain_bytes_ = 0;
                afe_resync_pending_ = false;
                ++afe_stream_epoch_;
                conversation_input_power_ = {};
                // Preserve the active playback epoch across AFE resync so dual-mic
                // analysis rebuilds its baseline and resumes for the same reply.
                ResetAdcHeadroomLocked(false);
                ++resyncs;
                resync_errors = 0;
                InvalidateAfeContinuityLocked();
            } else {
                ++resync_errors;
                if (resync_errors >= 3) {
                    SetErrorLocked("AFE buffer recovery failed");
                    mode_ = Mode::kIdle;
                    afe_fetch_stopping_ = true;
                }
            }
            waiting_since_us = 0;
            stall_reported = false;
            const unsigned feed_sequence = afe_feed_calls_;
            const unsigned credits = static_cast<unsigned>(afe_credit_bytes_);
            const int64_t reset_observed_us = esp_timer_get_time();
#if defined(RODAKOS_RELEASE_TESTS)
            VoiceTickSnapshot tick_resync_snapshot;
#endif
            if (gap.began_us != 0 && (reset_ok || resync_errors >= 3)) {
                const auto producer = afe_producer_diagnostics_.Snapshot();
                const int64_t closed_us = esp_timer_get_time();
                xSemaphoreGive(mutex_);
#if defined(RODAKOS_RELEASE_TESTS)
                tick_token = FreezeVoiceTickObservation(generation, epoch, tick_token,
                    resync_gap_id, closed_us, reset_ok || resync_errors >= 3, tick_resync_snapshot);
#endif
                LogAfeGapClosed(gap, reset_ok ? "resynced" : "cancelled", reset_observed_us,
                                last_fetch_return_us, fetch_calls, feed_sequence, credits,
                                producer, closed_us);
                gap = {};
            } else {
                xSemaphoreGive(mutex_);
#if defined(RODAKOS_RELEASE_TESTS)
                tick_token = FreezeVoiceTickObservation(generation, epoch, tick_token,
                    resync_gap_id, reset_observed_us, reset_ok || resync_errors >= 3, tick_resync_snapshot);
#endif
            }
#if defined(RODAKOS_RELEASE_TESTS)
            LogVoiceTickObservation("resync", tick_resync_snapshot);
            if (reset_ok) {
                tick_token = BeginVoiceTickObservation(generation, epoch + 1, reset_observed_us);
                tick_epoch = epoch + 1;
            }
#endif
            if (reset_ok)
                ESP_LOGW(TAG, "AFE flow resynchronized: generation=%u count=%u",
                         static_cast<unsigned>(generation), resyncs);
            else
                ESP_LOGW(TAG, "AFE flow reset failed: generation=%u count=%u status=%d vad_status=%d",
                         static_cast<unsigned>(generation), resync_errors, reset, reset_vad);
            vTaskDelay(reset_ok ? 1 : pdMS_TO_TICKS(100));
            continue;
        }
        const bool resync_draining = active && afe_resync_pending_ && afe_feed_active_;
        const bool ready = afe_credit_bytes_ >= afe_fetch_bytes_;
        // Cancellation/resync must keep the consumer available to outstanding producers.
        const bool fed = afe_feed_started_ && (ready || !active || resync_draining);
        if (!stopping && active && !fed) {
            const int64_t now = esp_timer_get_time();
            if (waiting_since_us == 0) {
                waiting_since_us = now;
                waiting_max_observation_gap_us = observation_gap_us;
                waiting_max_observation_lock_us = observation_lock_us;
            } else {
                waiting_max_observation_gap_us = std::max(waiting_max_observation_gap_us, observation_gap_us);
                waiting_max_observation_lock_us = std::max(waiting_max_observation_lock_us, observation_lock_us);
            }
            if (!stall_reported && now - waiting_since_us >= kAfeStallUs) {
                stall_reported = true;
                ++stalls;
                // A transient scheduling stall (e.g. TLS handshake on core 0) does not
                // drop samples from the feed/fetch streams; only real feed/fetch/resync
                // sample loss invalidates the logical sample-index mixer ring.
                InvalidateAfeContinuityLocked(false);
                if (gap.began_us == 0)
                    gap = {waiting_since_us, generation, epoch, stalls, stalls,
                           waiting_max_observation_gap_us, waiting_max_observation_lock_us};
                gap.last_stall = stalls;
                const auto producer = afe_producer_diagnostics_.Snapshot();
                // Sample after the independent tuple copy: its stage timestamp cannot be future.
                const int64_t observed_us = esp_timer_get_time();
                const unsigned feeds = afe_feed_calls_;
                const unsigned returns = afe_feed_returns_;
                const unsigned credits = static_cast<unsigned>(afe_credit_bytes_);
                const unsigned uncertain = static_cast<unsigned>(afe_uncertain_bytes_);
                const bool feed_active = afe_feed_active_;
                const bool resync = afe_resync_pending_;
                xSemaphoreGive(mutex_);
#if defined(RODAKOS_RELEASE_TESTS)
                VoiceTickSnapshot tick_snapshot;
                tick_token = FreezeVoiceTickObservation(generation, epoch, tick_token,
                    gap.first_stall, observed_us, false, tick_snapshot);
                VoiceFeedProgressSnapshot feed_progress;
                if (producer.stage == AfeProducerStage::kApiBoundary &&
                    producer.generation == generation && producer.epoch == epoch) {
                    SnapshotOpenVoiceFeedProgress(generation, epoch, producer.sequence, feed_progress);
                } else {
                    feed_progress.identity.generation = generation;
                    feed_progress.identity.epoch = epoch;
                    feed_progress.identity.sequence = producer.sequence;
                    feed_progress.status = kVoiceFeedProgressStale;
                    feed_progress.flags = kVoiceFeedProgressProducerUnaligned | kVoiceFeedProgressArmAfterUnknown;
                }
                // Logging can block while Capture advances the live feed identity.
                LogVoiceTickObservation("stall", tick_snapshot);
                LogVoiceFeedProgress("open", feed_progress);
#endif
                ESP_LOGW(TAG, "AFE input stalled: phase=%s generation=%u count=%u feeds=%u returns=%u credits=%u epoch=%u gap_id=%u uncertain=%u feed_active=%d resync=%d wait_us=%u observe_gap_us=%u observe_lock_us=%u observe_gap_max_us=%u observe_lock_max_us=%u fetch_return_age_us=%u output_age_us=%u",
                         output_started ? "running" : "warmup", static_cast<unsigned>(generation),
                         stalls, feeds, returns, credits, static_cast<unsigned>(epoch), gap.first_stall,
                         uncertain, feed_active, resync,
                         static_cast<unsigned>(AfeElapsedUs(waiting_since_us, observed_us)),
                         static_cast<unsigned>(observation_gap_us), static_cast<unsigned>(observation_lock_us),
                         static_cast<unsigned>(gap.max_observation_gap_us), static_cast<unsigned>(gap.max_observation_lock_us),
                         static_cast<unsigned>(last_fetch_return_us == 0 ? 0 : AfeElapsedUs(last_fetch_return_us, observed_us)),
                         static_cast<unsigned>(last_successful_fetch_us == 0 ? 0 : AfeElapsedUs(last_successful_fetch_us, observed_us)));
                LogAfeProducerObservation(producer, generation, epoch, stalls, gap.first_stall, observed_us);
                vTaskDelay(1);
                continue;
            }
        }
        bool first_fetch = false;
        if (!stopping && fed) {
            // A failed fetch consumes at most the prepaid frame; remaining credit stays conservative.
            if (ready) afe_credit_bytes_ -= afe_fetch_bytes_;
            waiting_since_us = 0;
            stall_reported = false;
            first_fetch = !fetch_started;
            fetch_started = true;
        }
        const unsigned feed_sequence = afe_feed_calls_;
        const unsigned feed_returns = afe_feed_returns_;
        const unsigned credits = static_cast<unsigned>(afe_credit_bytes_);
        const int64_t event_us = esp_timer_get_time();
        const int64_t started_us = afe_started_us_;
        if (gap.began_us != 0 && (!active || stopping)) {
            const auto producer = afe_producer_diagnostics_.Snapshot();
            const int64_t closed_us = esp_timer_get_time();
            xSemaphoreGive(mutex_);
#if defined(RODAKOS_RELEASE_TESTS)
            VoiceTickSnapshot tick_snapshot;
            tick_token = FreezeVoiceTickObservation(generation, epoch, tick_token,
                gap.first_stall, closed_us, false, tick_snapshot);
#endif
            LogAfeGapClosed(gap, "cancelled", event_us, last_fetch_return_us, fetch_calls,
                            feed_sequence, credits, producer, closed_us);
#if defined(RODAKOS_RELEASE_TESTS)
            LogVoiceTickObservation("cancelled", tick_snapshot);
#endif
            gap = {};
        } else {
            xSemaphoreGive(mutex_);
        }
        if (first_fetch)
            ESP_LOGI(TAG, "AFE first fetch: generation=%u elapsed_ms=%lld feeds=%u returns=%u credits=%u",
                     static_cast<unsigned>(generation), static_cast<long long>((event_us - started_us) / 1000),
                     feed_sequence, feed_returns, credits);
        if (stopping) break;
        if (!fed) {
            ulTaskNotifyTake(pdTRUE, 1);
            continue;
        }
        ++fetch_calls;
        auto* result = afe_iface_->fetch_with_delay(afe_data_, pdMS_TO_TICKS(100));
        const int64_t fetch_return_us = esp_timer_get_time();
        last_fetch_return_us = fetch_return_us;
        xSemaphoreTake(mutex_, portMAX_DELAY);
        const int64_t result_observed_us = esp_timer_get_time();
        if (gap.began_us != 0) {
            gap.max_observation_gap_us = std::max(gap.max_observation_gap_us,
                                                 AfeElapsedUs(last_observation_us, result_observed_us));
            gap.max_observation_lock_us = std::max(gap.max_observation_lock_us,
                                                  AfeElapsedUs(fetch_return_us, result_observed_us));
        }
        last_observation_us = result_observed_us;
        const bool stopped = afe_fetch_stopping_;
        const bool current = !stopped && mode_ == Mode::kConversation &&
                             generation == conversation_generation_ &&
                             generation == afe_generation_;
        if (!current) {
            ++cancelled_results;
            const unsigned cancelled_feed_sequence = afe_feed_calls_;
            const unsigned cancelled_credits = static_cast<unsigned>(afe_credit_bytes_);
            if (gap.began_us != 0) {
                const auto producer = afe_producer_diagnostics_.Snapshot();
                const int64_t closed_us = esp_timer_get_time();
                xSemaphoreGive(mutex_);
#if defined(RODAKOS_RELEASE_TESTS)
                VoiceTickSnapshot tick_snapshot;
                tick_token = FreezeVoiceTickObservation(generation, epoch, tick_token,
                    gap.first_stall, closed_us, false, tick_snapshot);
#endif
                LogAfeGapClosed(gap, "cancelled", result_observed_us, last_fetch_return_us, fetch_calls,
                                cancelled_feed_sequence, cancelled_credits, producer, closed_us);
#if defined(RODAKOS_RELEASE_TESTS)
                LogVoiceTickObservation("cancelled", tick_snapshot);
#endif
                gap = {};
            } else {
                xSemaphoreGive(mutex_);
            }
            // Stop closes admission first; existing feed may still need this reader to drain.
            if (stopped) break;
            vTaskDelay(1);
            continue;
        }
        if (resync_draining || afe_resync_pending_) {
            ++resync_discarded;
            xSemaphoreGive(mutex_);
            vTaskDelay(1);
            continue;
        }
        const bool invalid = result == nullptr || result->ret_value != ESP_OK ||
                             result->data == nullptr || result->data_size <= 0 ||
                             static_cast<size_t>(result->data_size) != afe_fetch_bytes_;
        const bool first_output = !invalid && !output_started;
        if (invalid) {
            InvalidateAfeContinuityLocked();
            afe_uncertain_bytes_ = std::min(afe_capacity_bytes_, afe_uncertain_bytes_ + afe_fetch_bytes_);
            if (afe_uncertain_bytes_ >= kAfeMaxUncertainFrames * afe_fetch_bytes_)
                afe_resync_pending_ = true;
        } else {
            output_started = true;
            last_successful_fetch_us = fetch_return_us;
        }
        const bool recovered = !invalid && gap.began_us != 0 &&
                               gap.generation == generation && gap.epoch == afe_stream_epoch_;
        const unsigned output_feed_sequence = afe_feed_calls_;
        const unsigned output_feed_returns = afe_feed_returns_;
        const unsigned output_credits = static_cast<unsigned>(afe_credit_bytes_);
        const bool more_ready = !invalid && afe_credit_bytes_ >= afe_fetch_bytes_ && !afe_resync_pending_;
        const int64_t output_elapsed_ms = (esp_timer_get_time() - afe_started_us_) / 1000;
        if (recovered) {
            const auto producer = afe_producer_diagnostics_.Snapshot();
            const int64_t closed_us = esp_timer_get_time();
            xSemaphoreGive(mutex_);
#if defined(RODAKOS_RELEASE_TESTS)
            VoiceTickSnapshot tick_snapshot;
            tick_token = FreezeVoiceTickObservation(generation, epoch, tick_token,
                gap.first_stall, closed_us, false, tick_snapshot);
#endif
            LogAfeGapClosed(gap, "recovered", result_observed_us, last_fetch_return_us, fetch_calls,
                            output_feed_sequence, output_credits, producer, closed_us);
#if defined(RODAKOS_RELEASE_TESTS)
            LogVoiceTickObservation("recovered", tick_snapshot);
#endif
            gap = {};
        } else {
            xSemaphoreGive(mutex_);
        }
        if (first_output)
            ESP_LOGI(TAG, "AFE first output: generation=%u elapsed_ms=%lld feeds=%u returns=%u bytes=%d",
                     static_cast<unsigned>(generation), static_cast<long long>(output_elapsed_ms),
                     output_feed_sequence, output_feed_returns, result->data_size);
        if (invalid) {
            if (++fetch_errors == 1 || fetch_errors % 100 == 0)
                ESP_LOGW(TAG, "AFE fetch rejected: count=%u status=%d bytes=%d", fetch_errors,
                         result ? result->ret_value : ESP_FAIL, result ? result->data_size : 0);
        } else {
            const bool vad_valid = result->vad_state == VAD_SILENCE || result->vad_state == VAD_SPEECH;
            // Preserve silence; vad_cache duplicates pre-trigger history for other consumers.
            ProcessConversationSamples(result->data, result->data_size / sizeof(int16_t),
                                       generation, vad_valid, result->vad_state == VAD_SPEECH);
        }
        if (invalid) {
            vTaskDelay(1);
        } else if (!more_ready) {
            ulTaskNotifyTake(pdTRUE, 1);
        }
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const unsigned feed_errors = afe_feed_errors_;
    const unsigned credits = static_cast<unsigned>(afe_credit_bytes_);
    const unsigned uncertain = static_cast<unsigned>(afe_uncertain_bytes_);
    const auto mixer_stats = output_mixer_.GetStats();
    xSemaphoreGive(mutex_);
    ESP_LOGI(TAG, "AFE fetch stopped: generation=%u current_failures=%u cancelled_results=%u",
             static_cast<unsigned>(generation), fetch_errors, cancelled_results);
    ESP_LOGI(TAG, "AFE flow stopped: generation=%u feed_errors=%u stalls=%u resyncs=%u resync_discarded=%u credits=%u uncertain=%u",
             static_cast<unsigned>(generation), feed_errors, stalls, resyncs, resync_discarded, credits, uncertain);
    ESP_LOGI(TAG, "Wideband bypass stats: generation=%u state=%d raw_frames=%u afe_frames=%u "
                  "switches=%u fallbacks=%u overruns=%u clips=%u delay=%u aligned=%d gain_db=%.2f",
             static_cast<unsigned>(generation), static_cast<int>(mixer_stats.state),
             static_cast<unsigned>(mixer_stats.raw_active_frames),
             static_cast<unsigned>(mixer_stats.afe_protected_frames),
             static_cast<unsigned>(mixer_stats.source_switch_count),
             static_cast<unsigned>(mixer_stats.fallback_frames),
             static_cast<unsigned>(mixer_stats.ring_overruns),
             static_cast<unsigned>(mixer_stats.clip_samples),
             static_cast<unsigned>(mixer_stats.alignment_delay_samples),
             mixer_stats.alignment_valid ? 1 : 0,
             static_cast<double>(mixer_stats.gain_match_db));
#if defined(RODAKOS_RELEASE_TESTS)
    RetireVoiceFeedProgress(generation);
    VoiceTickSnapshot stopped_snapshot;
    FreezeVoiceTickObservation(generation, tick_epoch, tick_token, 0,
                               esp_timer_get_time(), true, stopped_snapshot);
    LogVoiceTickObservation("flow_stop", stopped_snapshot);
    LogVoiceFeedProgressSummary(generation);
#endif
    // The lifecycle owner joins and deletes this task before destroying AFE.
    vTaskSuspend(nullptr);
}

void VoiceAudioFrontend::SelectMainMicrophone(const std::vector<int16_t>& input,
                                              std::vector<int16_t>& output) {
    const size_t count = input.size() / VoiceMicSelector::kChannels;
    output.resize(count);
    mic_selector_.Update(input.data(), count, reference_headroom_level_);
    const size_t slot = mic_selector_.selected_slot();
    for (size_t i = 0; i < count; ++i) output[i] = input[i * VoiceMicSelector::kChannels + slot];
}

void VoiceAudioFrontend::RecordConversationInputPowerLocked(const std::vector<int16_t>& samples,
                                                            int64_t read_end_us,
                                                            bool settled_24db) {
    if (samples.empty()) return;
    // Remove DC like the barge-in output power does, so an ADC offset cannot pass as echo.
    int64_t sum = 0;
    int64_t squares = 0;
    for (const int16_t sample : samples) {
        sum += sample;
        squares += static_cast<int64_t>(sample) * sample;
    }
    const int64_t n = static_cast<int64_t>(samples.size());
    const int64_t power = (squares - sum * sum / n) / n;
    conversation_input_power_.Record(static_cast<uint32_t>(power), read_end_us, settled_24db);
}

void VoiceAudioFrontend::FeedWakeSamples(const std::vector<int16_t>& tdm,
                                         std::vector<int16_t>& selected, uint32_t generation) {
#if !RODAKOS_VOICE_HAS_LOCAL_WAKE
    (void)tdm;
    (void)selected;
    (void)generation;
#else
    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (mode_ != Mode::kWakeOnly || generation != wake_generation_) {
        xSemaphoreGive(mutex_);
        return;
    }
    const int wake_backoff = mic_selector_.wake_gain_reduction_db();
    SelectMainMicrophone(tdm, selected);
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    const int64_t wake_observed_us = esp_timer_get_time();
    if (aec_diagnostic_capture_.GetStatus().state == VoiceAecDiagnosticCapture::State::kCapturing) {
        aec_diagnostic_capture_.AppendRaw(tdm.data(), tdm.size() / kInputChannels,
                                          generation, wake_observed_us,
                                          mic_selector_.selected_slot());
    }
#endif
    // Blocks carry the evaluation epoch they were produced in, so a chunk built before an
    // evaluation starts or stops is dropped instead of reaching the fresh MultiNet window.
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    const uint32_t epoch = wake_evaluator_.epoch();
    const bool eval_active = wake_evaluator_.active();
    if (eval_active) wake_evaluator_.ObserveTdm(tdm);
#if RODAKOS_VOICE_HAS_WAKE_AEC
    if (wake_echo_onset_ &&
        wake_echo_onset_->Observe(tdm.data(), tdm.size() / kInputChannels, wake_backoff)) {
        wake_echo_onset_pending_.store(true, std::memory_order_release);
    }
#endif
    const bool eval_through_frontend = wake_evaluator_.through_frontend();
    const int32_t eval_echo_q12 = wake_evaluator_.echo_q12();
#else
    const uint32_t epoch = 0;
    const bool eval_active = false;
    const bool eval_through_frontend = false;
    const int32_t eval_echo_q12 = 0;
#endif
    const size_t chunk = wake_chunk_samples_;
    const bool has_reference = tdm.size() >= selected.size() * kInputChannels;
    const bool filtered = wake_frontend_.IsActive() &&
                          (!eval_active || eval_through_frontend) &&
                          generation == wake_generation_ && chunk > 0 && has_reference;
    const bool inject = eval_active && generation == wake_generation_ &&
                        wake_model_ready_ && (filtered || eval_echo_q12 != 0);
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    if (inject) {
        // Injected audio replaces the microphone before AEC/AGC. With `wake_echo` playing,
        // the live microphone, which carries the real speaker echo, is added back so both
        // paths face the same acoustic echo the AEC adapts to.
        const std::vector<int16_t> live =
            eval_echo_q12 != 0 ? selected : std::vector<int16_t>();
        wake_evaluator_.FillSamples(diagnostic_audio_, selected);
        wake_evaluator_.MixEcho(selected, live);
    }
#endif
    if (filtered) {
        // TDM slot 1 is the ES8311 loopback (MIC3), the AEC reference.
        const auto* other = tdm.data() + (mic_selector_.selected_slot() == 0 ? 2 : 0);
        WakeEchoOnset* trial = nullptr;
#if RODAKOS_VOICE_HAS_DIAGNOSTICS && RODAKOS_VOICE_HAS_WAKE_AEC
        trial = wake_echo_onset_.get();
#endif
        wake_frontend_.Process(selected.data(), 1, tdm.data() + 1, kInputChannels,
                               selected.size(), wake_frontend_output_, other, wake_backoff,
                               trial, &wake_frontend_output_bands_,
                               &wake_frontend_output_pure_echo_);
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
        if (aec_diagnostic_capture_.GetStatus().state ==
                VoiceAecDiagnosticCapture::State::kCapturing &&
            !wake_frontend_output_.empty()) {
            aec_diagnostic_capture_.AppendAfe(wake_frontend_output_.data(),
                                              wake_frontend_output_.size(),
                                              generation, wake_observed_us);
        }
#endif
        wake_chunk_buffer_.insert(wake_chunk_buffer_.end(), wake_frontend_output_.begin(),
                                  wake_frontend_output_.end());
        wake_chunk_bands_.insert(wake_chunk_bands_.end(), wake_frontend_output_bands_.begin(),
                                 wake_frontend_output_bands_.end());
        wake_chunk_pure_echo_.insert(wake_chunk_pure_echo_.end(),
                                     wake_frontend_output_pure_echo_.begin(),
                                     wake_frontend_output_pure_echo_.end());
        if (wake_chunk_bands_.size() != wake_chunk_buffer_.size()) {
            wake_chunk_bands_.resize(wake_chunk_buffer_.size(), wake_frontend_.speech_band());
        }
        if (wake_chunk_pure_echo_.size() != wake_chunk_buffer_.size()) {
            wake_chunk_pure_echo_.resize(wake_chunk_buffer_.size(), uint8_t{0});
        }
    }
    xSemaphoreGive(mutex_);
    if (!filtered) {
        ProcessWakeSamples(selected, generation, epoch, inject,
                           static_cast<uint8_t>(VoiceWakeFrontend::SpeechBand::kNormal), false);
        return;
    }
    while (true) {
        std::vector<int16_t> block;
        VoiceWakeFrontend::SpeechBand block_band = VoiceWakeFrontend::SpeechBand::kNormal;
        bool block_pure_echo = false;
        xSemaphoreTake(mutex_, portMAX_DELAY);
        if (wake_chunk_buffer_.size() >= chunk) {
            block.assign(wake_chunk_buffer_.begin(),
                         wake_chunk_buffer_.begin() + static_cast<std::ptrdiff_t>(chunk));
            wake_chunk_buffer_.erase(wake_chunk_buffer_.begin(),
                                     wake_chunk_buffer_.begin() + static_cast<std::ptrdiff_t>(chunk));
            if (wake_chunk_bands_.size() >= chunk) {
                block_band = ResolveChunkBand(wake_chunk_bands_.data(), chunk);
                wake_chunk_bands_.erase(
                    wake_chunk_bands_.begin(),
                    wake_chunk_bands_.begin() + static_cast<std::ptrdiff_t>(chunk));
            }
            if (wake_chunk_pure_echo_.size() >= chunk) {
                block_pure_echo = std::all_of(
                    wake_chunk_pure_echo_.begin(),
                    wake_chunk_pure_echo_.begin() + static_cast<std::ptrdiff_t>(chunk),
                    [](uint8_t flag) { return flag != 0; });
                wake_chunk_pure_echo_.erase(
                    wake_chunk_pure_echo_.begin(),
                    wake_chunk_pure_echo_.begin() + static_cast<std::ptrdiff_t>(chunk));
            }
        }
        xSemaphoreGive(mutex_);
        if (block.empty()) return;
        ProcessWakeSamples(block, generation, epoch, inject,
                           static_cast<uint8_t>(block_band), block_pure_echo);
    }
#endif
}

void VoiceAudioFrontend::ProcessWakeSamples(std::vector<int16_t>& samples, uint32_t generation) {
#if !RODAKOS_VOICE_HAS_LOCAL_WAKE
    (void)samples;
    (void)generation;
#else
    xSemaphoreTake(mutex_, portMAX_DELAY);
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    const uint32_t epoch = wake_evaluator_.epoch();
#else
    const uint32_t epoch = 0;
#endif
    xSemaphoreGive(mutex_);
    ProcessWakeSamples(samples, generation, epoch, false,
                       static_cast<uint8_t>(VoiceWakeFrontend::SpeechBand::kNormal), false);
#endif
}

void VoiceAudioFrontend::ProcessWakeSamples(std::vector<int16_t>& samples, uint32_t generation,
                                            uint32_t epoch, bool injected, uint8_t chunk_band,
                                            bool pure_echo_chunk) {
#if !RODAKOS_VOICE_HAS_LOCAL_WAKE
    (void)samples;
    (void)generation;
    (void)epoch;
    (void)injected;
    (void)chunk_band;
    (void)pure_echo_chunk;
#else
    xSemaphoreTake(mutex_, portMAX_DELAY);
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    const uint32_t current_epoch = wake_evaluator_.epoch();
#else
    const uint32_t current_epoch = 0;
    (void)injected;
#endif
    if (mode_ != Mode::kWakeOnly || generation != wake_generation_ ||
        epoch != current_epoch ||
        !wake_model_ready_ || multinet_ == nullptr || multinet_data_ == nullptr) {
        xSemaphoreGive(mutex_);
        return;
    }
    const auto resolved_band = ObserveWakeChunkBandLocked(
        static_cast<VoiceWakeFrontend::SpeechBand>(chunk_band), samples.size());
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    if (wake_evaluator_.active()) {
        if (!injected) wake_evaluator_.FillSamples(diagnostic_audio_, samples);
        const size_t in_flight =
            wake_chunk_buffer_.size() + (injected ? wake_frontend_.buffered_samples() : 0);
        const size_t mn_fed_end =
            wake_evaluator_.fed_samples() >= in_flight
                ? wake_evaluator_.fed_samples() - in_flight
                : 0;
        const size_t mn_fed_begin =
            mn_fed_end >= samples.size() ? mn_fed_end - samples.size() : 0;
        size_t onset_index = 0;
        size_t onset_sample = 0;
        while (wake_evaluator_.repeats() > 1 &&
               wake_evaluator_.TakePendingOnset(mn_fed_end, onset_index, onset_sample)) {
            const size_t phase_samples =
                wake_window_samples_ +
                (onset_sample > mn_fed_begin ? std::min(samples.size(), onset_sample - mn_fed_begin)
                                             : 0);
            ESP_LOGI(TAG, "Wake evaluation onset: index=%u at_ms=%u window_phase_ms=%u realignments=%u",
                     static_cast<unsigned>(onset_index),
                     static_cast<unsigned>(onset_sample / kSamplesPerMs),
                     static_cast<unsigned>(phase_samples / kSamplesPerMs),
                     static_cast<unsigned>(wake_realignments_));
        }
        const esp_mn_state_t evaluation_state = multinet_->detect(multinet_data_, samples.data());
        RecordWakeEvaluationLocked(evaluation_state, resolved_band);
        TrackWakeWindowLocked(samples, evaluation_state, pure_echo_chunk);
        if (wake_evaluator_.IsComplete(diagnostic_audio_.sample_count(),
                                       kWakeEvaluationTailMs * (kSampleRate / 1000))) {
            FinishWakeEvaluationLocked("complete");
        }
        xSemaphoreGive(mutex_);
        return;
    }
#endif
    const esp_mn_state_t state = multinet_->detect(multinet_data_, samples.data());
    if (state != ESP_MN_STATE_DETECTED) {
        TrackWakeWindowLocked(samples, state, pure_echo_chunk);
        xSemaphoreGive(mutex_);
        return;
    }

    const auto match = ScoreWakeCandidates(multinet_->get_results(multinet_data_));
    CleanWakeWindowLocked();
    ESP_LOGI(TAG,
             "Wake candidates: target=%.3f alternative=%.3f ge=%.3f strong=%d "
             "other=%.3f restored=%d prefix=%.3f top_id=%d rank=%d",
             static_cast<double>(match.target), static_cast<double>(match.max_alternative()),
             static_cast<double>(match.ge),
             resolved_band != VoiceWakeFrontend::SpeechBand::kNormal ? 1 : 0,
             static_cast<double>(match.other),
             resolved_band == VoiceWakeFrontend::SpeechBand::kRestored ? 1 : 0,
             static_cast<double>(match.prefix_rival), match.top_id, match.target_rank);
    if (!match.Accept(resolved_band, kDetectionThreshold)) {
        xSemaphoreGive(mutex_);
        return;
    }

    std::function<void(const std::string&)> callback;
    std::string detected_wake_word;
    uint32_t wake_generation = 0;
    if (mode_ == Mode::kWakeOnly) {
        mode_ = Mode::kIdle;
        callback = on_wake_word_;
        on_wake_word_ = {};
        wake_generation = wake_generation_;
        detected_wake_word = wake_identity_.wake_word;
    }
    xSemaphoreGive(mutex_);

    if (callback) {
        ESP_LOGI(TAG, "Wake word detected: %s", detected_wake_word.c_str());
        TaskHandle_t notification_task = nullptr;
        xSemaphoreTake(mutex_, portMAX_DELAY);
        const bool can_notify = wake_generation_ == wake_generation &&
                                wake_notification_task_ != nullptr &&
                                !wake_notification_pending_ &&
                                !pending_notification_work_ &&
                                !wake_notification_active_;
        if (can_notify) {
            pending_wake_callback_ = std::move(callback);
            pending_wake_word_ = wake_identity_.wake_word;
            pending_wake_generation_ = wake_generation;
            wake_notification_pending_ = true;
            wake_handoff_pending_ = true;
            notification_task = wake_notification_task_;
        }
        xSemaphoreGive(mutex_);
        if (!can_notify) {
            xSemaphoreTake(mutex_, portMAX_DELAY);
            if (wake_generation_ == wake_generation && mode_ == Mode::kIdle &&
                !conversation_starting_) {
                input_.CloseForOwner(kWakeAudioInputOwner);
                input_open_ = false;
            }
            SetErrorLocked("Wake notification task unavailable");
            xSemaphoreGive(mutex_);
            ESP_LOGW(TAG,
                     "Wake notification task unavailable: internal_free=%u "
                     "internal_largest=%u psram_free=%u psram_largest=%u",
                     static_cast<unsigned>(
                         heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                     static_cast<unsigned>(
                         heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                     static_cast<unsigned>(
                         heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
                     static_cast<unsigned>(
                         heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
        } else {
            xTaskNotifyGive(notification_task);
            ESP_LOGI(TAG,
                     "Wake notification dispatched: internal_free=%u largest=%u",
                     static_cast<unsigned>(
                         heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                     static_cast<unsigned>(
                         heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
        }
    }
#endif
}

void VoiceAudioFrontend::ProcessConversationSamples(const int16_t* samples, size_t count,
                                                     uint32_t generation, bool vad_valid,
                                                     bool vad_speech) {
    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (mode_ != Mode::kConversation || generation != conversation_generation_) {
        xSemaphoreGive(mutex_);
        return;
    }
    const int64_t observed_us = esp_timer_get_time();
    if (adc_headroom_active_ && vad_valid && vad_speech) {
        const int64_t hold_until_us = observed_us + kAdcHeadroomSpeechHoldUs;
        adc_headroom_speech_hold_until_us_ = adc_headroom_speech_hold_active_
            ? std::max(adc_headroom_speech_hold_until_us_, hold_until_us)
            : hold_until_us;
        adc_headroom_speech_hold_active_ = true;
    }
    const bool frame_adc_headroom = adc_headroom_last_read_valid_ &&
        observed_us >= adc_headroom_last_read_us_ &&
        (observed_us - adc_headroom_last_read_us_) < kAdcHeadroomWindowUs;
    const bool frame_gain_transition = GainTransitionLocked(observed_us);
    output_mixer_.SetPlaybackPending(
        playback_output_pending_.load(std::memory_order_acquire) != 0);
    output_mixer_.SetPlaybackActive(
        (playback_epoch_.load(std::memory_order_acquire) & 1U) != 0);
    const int16_t* uplink_samples = samples;
    if (count <= mixer_output_scratch_.size() &&
        output_mixer_.Process(samples, count, vad_valid, vad_speech,
                              mixer_output_scratch_.data(), mixer_output_scratch_.size())) {
        uplink_samples = mixer_output_scratch_.data();
    }
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    aec_diagnostic_capture_.AppendUplink(uplink_samples, count, generation);
    aec_diagnostic_capture_.AppendAfe(samples, count, generation, observed_us);
#endif
    conversation_assembler_.Append(uplink_samples, count, recorder_config_, observed_us,
                                   vad_valid, vad_speech, frames_, kMaxQueuedFrames,
                                   conversation_input_power_.Peak(observed_us, frame_adc_headroom),
                                   frame_adc_headroom, frame_gain_transition, samples);
    xSemaphoreGive(mutex_);
}

bool VoiceAudioFrontend::GainTransitionLocked(int64_t observed_us) const {
    return adc_gain_transition_valid_ && observed_us >= adc_gain_transition_last_read_us_ &&
           (observed_us - adc_gain_transition_last_read_us_) < kAdcHeadroomWindowUs;
}

void VoiceAudioFrontend::ResetAdcHeadroomLocked(bool clear_playback) {
    adc_headroom_active_ = false;
    adc_headroom_speech_hold_active_ = false;
    adc_headroom_speech_hold_until_us_ = 0;
    adc_headroom_non_playback_started_ = false;
    adc_headroom_non_playback_since_us_ = 0;
    adc_headroom_last_read_valid_ = false;
    adc_headroom_last_read_us_ = 0;
    adc_headroom_has_read_ = false;
    adc_gain_settle_samples_ = 0;
    adc_aec_reconverge_samples_ = 0;
    adc_gain_transition_valid_ = false;
    adc_gain_transition_last_read_us_ = 0;
    if (clear_playback) {
        SetPlaybackActive(false);
        SetPlaybackOutputPending(false);
    }
    RevokeDuckLocked();
}

size_t VoiceAudioFrontend::ResolveReadSamples(Mode mode) const {
    if (mode == Mode::kWakeOnly) {
        return wake_chunk_samples_;
    }
    if (mode == Mode::kConversation) {
        return kConversationReadSamples;
    }
    return 0;
}

void VoiceAudioFrontend::SetErrorLocked(const char* error) {
    last_error_ = error != nullptr && error[0] != '\0'
                      ? error
                      : "Voice audio frontend error";
    ESP_LOGW(TAG, "%s", last_error_.c_str());
}

void VoiceAudioFrontend::InvalidateAfeContinuityLocked(bool sample_loss) {
    conversation_assembler_.InvalidateContinuity();
    if (sample_loss) {
        output_mixer_.InvalidateContinuity();
    }
    RevokeDuckLocked();
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    aec_diagnostic_capture_.MarkDiscontinuity(false, afe_generation_);
#endif
}

std::string VoiceAudioFrontend::LastErrorSnapshot() const {
    if (mutex_ == nullptr) return "Voice audio frontend error";
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const std::string snapshot = last_error_;
    xSemaphoreGive(mutex_);
    return snapshot;
}

}  // namespace rodakos
