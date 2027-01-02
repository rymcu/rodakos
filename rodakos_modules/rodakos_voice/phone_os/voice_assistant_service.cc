#include "phone_os/resource_failure_injection.h"
#include "phone_os/voice_assistant_service.h"

#include "phone_os/audio_output_service.h"
#include "phone_os/realtime_voice_contract.h"
#include "phone_os/voice_assistant_audio_codec.h"
#include "phone_os/voice_status_light_model.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <inttypes.h>
#include <new>
#include <utility>
#include <vector>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/idf_additions.h>

namespace rodakos {

namespace {
constexpr const char* TAG = "VoiceAssistantService";
constexpr const char* kFocusOwner = "voice-assistant";
#if RODAKOS_VOICE_HAS_DUAL_MIC_DUCK && RODAKOS_VOICE_DUCK_DB == 6
constexpr auto kConversationDuck = PlaybackDuck::kMinus6Db;
#elif RODAKOS_VOICE_HAS_DUAL_MIC_DUCK && RODAKOS_VOICE_DUCK_DB == 9
constexpr auto kConversationDuck = PlaybackDuck::kMinus9Db;
#else
constexpr auto kConversationDuck = PlaybackDuck::kOff;
#endif
constexpr uint32_t kIoTaskStackBytes = 48 * 1024;
constexpr UBaseType_t kIoTaskPriority = 4;
constexpr uint32_t kPlaybackTaskStackBytes = 6 * 1024;
// Above assistant_io so a decoded frame reaches DMA as soon as it has room. The write
// blocks, so this task sleeps most of the time and leaves the I/O loop free.
constexpr UBaseType_t kPlaybackTaskPriority = 5;
// 3 s of 60 ms frames: covers the server's prebuffer burst and network jitter without
// letting a stalled speaker hold a whole reply in PSRAM.
constexpr size_t kMaxQueuedPlaybackFrames = 50;
constexpr int64_t kPlaybackRefillGraceUs = 120 * 1000;
// 100 Hz 下 5 ms 会折算为 0 tick，导致空转并饿死 IDLE1。
constexpr TickType_t kIoIdleDelay = 1;
constexpr int64_t kFollowUpControlGraceUs = 100 * 1000;
constexpr uint8_t kHybridSpeechEvidenceMs = 180;
constexpr uint32_t kChimeSampleRate = 16000;

// Two rising 60 ms tones (E6 then A6) with 8 ms fades so the speaker does not click.
std::vector<int16_t> WakeChimePcm() {
    constexpr float kTones[] = {1318.5F, 1760.0F};
    constexpr size_t kToneSamples = kChimeSampleRate * 60 / 1000;
    constexpr size_t kFadeSamples = kChimeSampleRate * 8 / 1000;
    constexpr float kAmplitude = 0.25F * 32767.0F;
    constexpr float kTwoPi = 6.28318530718F;
    std::vector<int16_t> pcm;
    pcm.reserve(kToneSamples * 2);
    for (const float tone : kTones) {
        const float step = kTwoPi * tone / static_cast<float>(kChimeSampleRate);
        for (size_t i = 0; i < kToneSamples; ++i) {
            const size_t edge = std::min(i, kToneSamples - 1 - i);
            const float envelope =
                edge < kFadeSamples ? static_cast<float>(edge) / kFadeSamples : 1.0F;
            pcm.push_back(static_cast<int16_t>(kAmplitude * envelope * std::sin(step * i)));
        }
    }
    return pcm;
}

class ScopeExit {
public:
    explicit ScopeExit(std::function<void()> callback) : callback_(std::move(callback)) {}
    ~ScopeExit() {
        if (callback_) {
            callback_();
        }
    }

    ScopeExit(const ScopeExit&) = delete;
    ScopeExit& operator=(const ScopeExit&) = delete;

private:
    std::function<void()> callback_;
};

// Holds only the handle, so releasing on unwind allocates nothing.
class SemaphoreLock {
public:
    explicit SemaphoreLock(SemaphoreHandle_t mutex) : mutex_(mutex) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
    }
    ~SemaphoreLock() { xSemaphoreGive(mutex_); }
    SemaphoreLock(const SemaphoreLock&) = delete;
    SemaphoreLock& operator=(const SemaphoreLock&) = delete;

private:
    SemaphoreHandle_t mutex_;
};

const char* TriggerName(VoiceAssistantTrigger trigger) {
    switch (trigger) {
        case VoiceAssistantTrigger::kWakeWord:
            return "wake-word";
        case VoiceAssistantTrigger::kRemote:
            return "remote";
        case VoiceAssistantTrigger::kManual:
        default:
            return "manual";
    }
}

void LogVoiceMemorySnapshot(const char* event, uint32_t generation) {
    ESP_LOGI(TAG,
             "%s: generation=%" PRIu32 " internal_free=%u internal_min=%u "
             "internal_largest=%u psram_free=%u psram_min=%u psram_largest=%u dma_min=%u dma_largest=%u",
             event, generation,
             static_cast<unsigned>(
                 heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
             static_cast<unsigned>(
                 heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
             static_cast<unsigned>(
                 heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
             static_cast<unsigned>(
                 heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
             static_cast<unsigned>(
                 heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
             static_cast<unsigned>(
                 heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
             static_cast<unsigned>(heap_caps_get_minimum_free_size(
                 MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(
                 MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
}

}  // namespace

VoiceAssistantService::VoiceAssistantService(AudioFocusService& audio_focus,
                                             VoiceAssistantTransport& transport,
                                             VoiceRecorderService& recorder,
                                             AudioOutputService& audio_output)
    : audio_focus_(audio_focus),
      transport_(transport),
      recorder_(recorder),
      audio_output_(audio_output),
      audio_codec_(std::make_unique<VoiceAssistantAudioCodec>()),
      playback_(kMaxQueuedPlaybackFrames) {
    mutex_ = xSemaphoreCreateMutex();
    transport_.SetInboundHandler([this](VoiceInboundEvent&& event) {
        HandleInbound(std::move(event));
    });
}

VoiceAssistantService::~VoiceAssistantService() {
    io_retirement_owner_.Close();
    playback_retirement_owner_.Close();
    Deinit();
    io_retirement_owner_.Drain();
    playback_retirement_owner_.Drain();
    transport_.SetInboundHandler({});
    if (mutex_ != nullptr) {
        vSemaphoreDelete(mutex_);
        mutex_ = nullptr;
    }
}

bool VoiceAssistantService::Init() {
    if (mutex_ == nullptr) {
        return false;
    }

    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (deinitializing_ || io_retirement_owner_.IsClosed()) {
        xSemaphoreGive(mutex_);
        return false;
    }
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    if (replay_active_) {
        xSemaphoreGive(mutex_);
        return false;
    }
#endif
    if (!initialized_) {
        PublishObservationLocked(true);
        recorder_.Init();
        initialized_ = true;
        phase_ = VoiceAssistantPhase::kIdle;
        message_ = "Ready";
        PublishObservationLocked();
    }
    xSemaphoreGive(mutex_);
    return true;
}

void VoiceAssistantService::Deinit() {
    if (mutex_ == nullptr) {
        return;
    }

    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (deinitializing_) {
        const uint32_t pending_generation = deinitialization_generation_;
        xSemaphoreGive(mutex_);
        while (true) {
            xSemaphoreTake(mutex_, portMAX_DELAY);
            const bool complete = !deinitializing_ ||
                                  deinitialization_generation_ != pending_generation;
            xSemaphoreGive(mutex_);
            if (complete) {
                return;
            }
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    deinitializing_ = true;
    deinitialization_generation_ = NextRealtimeVoiceGeneration(deinitialization_generation_);
    PublishObservationLocked();
    xSemaphoreGive(mutex_);

    StopInteraction();
    xSemaphoreTake(mutex_, portMAX_DELAY);
    initialized_ = false;
    phase_ = VoiceAssistantPhase::kIdle;
    message_ = "Stopped";
    xSemaphoreGive(mutex_);
    recorder_.Deinit();
    xSemaphoreTake(mutex_, portMAX_DELAY);
    deinitializing_ = false;
    PublishObservationLocked();
    xSemaphoreGive(mutex_);
}

bool VoiceAssistantService::StartInteraction(VoiceAssistantTrigger trigger,
                                              const std::string& wake_word,
                                              std::function<bool()> can_start,
                                              uint32_t* started_generation) {
    if (mutex_ == nullptr) {
        return false;
    }
    if (started_generation != nullptr) {
        *started_generation = 0;
    }

    const TaskHandle_t start_task = xTaskGetCurrentTaskHandle();
    uint32_t interaction_generation = 0;
    uint32_t active_transport_generation = 0;
    bool already_active = false;
    bool interaction_busy = true;
    xSemaphoreTake(mutex_, portMAX_DELAY);
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    if (replay_active_) {
        xSemaphoreGive(mutex_);
        return false;
    }
#endif
    if (io_retirement_owner_.IsClosed()) {
        xSemaphoreGive(mutex_);
        return false;
    }
    if (!deinitializing_ && !initialized_) {
        PublishObservationLocked(true);
        recorder_.Init();
        initialized_ = true;
        phase_ = VoiceAssistantPhase::kIdle;
        message_ = "Ready";
        PublishObservationLocked();
    }
    if (trigger != VoiceAssistantTrigger::kWakeWord) {
        if (!stopping_ && phase_ == VoiceAssistantPhase::kIdle) {
            message_ = "Waiting for wake word";
        }
        xSemaphoreGive(mutex_);
        return false;
    }
    already_active = !stopping_ && focus_active_ && transport_active_;
    interaction_busy = deinitializing_ || !initialized_ || stopping_ || start_in_progress_ ||
                       (!already_active &&
                        (io_task_ != nullptr || playback_task_ != nullptr ||
                         (phase_ != VoiceAssistantPhase::kIdle &&
                          phase_ != VoiceAssistantPhase::kError)));
    if (!interaction_busy) {
        start_in_progress_ = true;
        start_task_ = start_task;
        interaction_generation = interaction_generation_;
        PublishObservationLocked();
    }
    if (!interaction_busy && already_active) {
        trigger_ = trigger;
        last_wake_word_ = wake_word;
        active_transport_generation = transport_generation_;
        barge_in_listening_vad_fallback_ = false;
    }
    xSemaphoreGive(mutex_);

    if (interaction_busy) {
        return false;
    }
    ScopeExit complete_start([this, start_task]() {
        CompleteStartAttempt(start_task);
    });

    if (already_active) {
        if (trigger == VoiceAssistantTrigger::kWakeWord && !wake_word.empty()) {
            if (!transport_.SendWakeWordDetected(wake_word, active_transport_generation)) {
                QueueTransportFailure(transport_.last_failure());
                return false;
            }
        }
        if (!transport_.SendStartListening(
                VoiceListeningMode::kRealtime, active_transport_generation)) {
            QueueTransportFailure(transport_.last_failure());
            return false;
        }
        MarkListening("Listening");
        if (started_generation != nullptr) {
            *started_generation = interaction_generation;
        }
        return true;
    }

    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (!initialized_ || deinitializing_ || stopping_ || io_task_ != nullptr ||
        playback_task_ != nullptr ||
        (phase_ != VoiceAssistantPhase::kIdle && phase_ != VoiceAssistantPhase::kError)) {
        xSemaphoreGive(mutex_);
        return false;
    }
    trigger_ = trigger;
    last_wake_word_ = wake_word;
    announce_ = false;
    playback_.ClearDeadline();
    playback_.ClearFailure();
    ClearPlaybackLocked();
    follow_up_rearm_pending_ = false;
    speaking_interrupted_ = false;
    follow_up_rearm_not_before_us_ = 0;
    conversation_policy_.Reset();
    barge_in_policy_.Reset();
    vad_end_policy_.Reset();
    vad_end_sequence_ = 0;
    vad_end_epoch_ = 0;
    playback_vad_started_ = false;
    ResetPlaybackDuckStateLocked();
    recorder_.SetPlaybackActive(false);
    barge_in_listening_vad_fallback_ = false;
    last_listening_speech_ = {};
    interrupt_onset_ms_ = 0;
    interrupt_processing_ = false;
    interrupt_manual_ = false;
    interrupt_was_draining_tail_ = false;
    playback_interrupt_close_pending_ = false;
    playback_closing_ = false;
    reconnect_pending_ = false;
    playback_epoch_policy_.Reset();
    interaction_generation = NextRealtimeVoiceGeneration(interaction_generation_);
    interaction_generation_ = interaction_generation;
    startup_.Begin(interaction_generation, esp_timer_get_time());
    status_light_.OnInteractionStarted();
    SetPhaseLocked(VoiceAssistantPhase::kConnecting, "Connecting");
    diagnostic_ = CloudDiagnosticCode::kRefreshing;
    PublishObservationLocked();
    xSemaphoreGive(mutex_);

    if (can_start && !can_start()) {
        FinishInteraction(VoiceAssistantPhase::kIdle, "Ready", interaction_generation);
        return false;
    }

    // Start capture first so speech immediately after the wake phrase is retained while
    // the I/O task, focus, and WebSocket are being prepared.
    if (!StartRecorderForInteraction(interaction_generation)) {
        FinishInteraction(
            VoiceAssistantPhase::kError, recorder_.last_error(), interaction_generation);
        return false;
    }
    if (!IsInteractionCurrent(interaction_generation)) {
        return false;
    }
    if (before_transport_callback_) {
        before_transport_callback_();
        if (!IsInteractionCurrent(interaction_generation)) {
            return false;
        }
    }

    if (!transport_.PrepareInteraction([this, interaction_generation, can_start]() {
            return IsInteractionCurrent(interaction_generation) &&
                   (!can_start || can_start());
        }, StartupObserver(interaction_generation))) {
        FinishTransportFailure(transport_.last_failure(), interaction_generation);
        return false;
    }
    if (!IsInteractionCurrent(interaction_generation)) {
        return false;
    }

    // Keep this stack in PSRAM so the WebSocket task can reserve scarce internal SRAM.
    // transport_active_ remains false until the listen handshake is committed.
    if (!StartIoTask() || !StartPlaybackTask()) {
        FinishInteraction(
            VoiceAssistantPhase::kError, "Assistant audio task unavailable", interaction_generation);
        return false;
    }

    AudioFocusRequest request;
    request.owner = kFocusOwner;
    request.gain = AudioFocusGain::kExclusive;
    request.resume_on_release = true;
    request.release_playback_hardware = true;

    uint32_t token = 0;
    if (!audio_focus_.RequestFocus(request, token)) {
        FinishInteraction(
            VoiceAssistantPhase::kError, "Audio focus unavailable", interaction_generation);
        return false;
    }

    bool focus_accepted = false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (interaction_generation_ == interaction_generation &&
        initialized_ && !deinitializing_ && !stopping_ &&
        phase_ == VoiceAssistantPhase::kConnecting) {
        focus_active_ = true;
        focus_token_ = token;
        focus_accepted = true;
        PublishObservationLocked();
    }
    xSemaphoreGive(mutex_);
    if (!focus_accepted) {
        audio_focus_.ReleaseFocus(token);
        recorder_.Stop();
        return false;
    }
#if CONFIG_RODAKOS_WAKE_CHIME
    if (trigger == VoiceAssistantTrigger::kWakeWord) {
        PlayWakeChime();
    }
#endif

    uint32_t opened_transport_generation = 0;
    if (!OpenTransportForInteraction(
            trigger, wake_word, interaction_generation, opened_transport_generation)) {
        FinishTransportFailure(transport_.last_failure(), interaction_generation);
        return false;
    }
    if (!IsInteractionCurrent(interaction_generation)) {
        return false;
    }
    if (!transport_.SendStartListening(
            VoiceListeningMode::kRealtime, opened_transport_generation)) {
        FinishTransportFailure(transport_.last_failure(), interaction_generation);
        return false;
    }
    bool transport_committed = false;
    if (mutex_ != nullptr) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        if (interaction_generation_ == interaction_generation && !stopping_ && focus_active_ &&
            reconnect_coordinator_.Begin(interaction_generation, opened_transport_generation)) {
            SetPhaseLocked(
                VoiceAssistantPhase::kListening,
                trigger == VoiceAssistantTrigger::kWakeWord ? "Wake word accepted" : "Listening");
            transport_active_ = true;
            reconnect_pending_ = false;
            transport_committed = true;
            PublishObservationLocked();
        }
        xSemaphoreGive(mutex_);
    }

    if (!transport_committed) {
        FinishInteraction(VoiceAssistantPhase::kError,
                          "Voice reconnect policy unavailable", interaction_generation);
        return false;
    }

    if (!IsInteractionCurrent(interaction_generation)) {
        return false;
    }

    ESP_LOGI(TAG, "Interaction started: trigger=%s focus_token=%" PRIu32,
             TriggerName(trigger), token);
    LogVoiceMemorySnapshot("Interaction memory start", interaction_generation);
    if (started_generation != nullptr) {
        *started_generation = interaction_generation;
    }
    return true;
}

void VoiceAssistantService::StopInteraction() {
    StopInteractionIfCurrent(0);
}

void VoiceAssistantService::StopInteractionIfCurrent(uint32_t generation) {
    FinishInteraction(VoiceAssistantPhase::kIdle, "Ready", generation,
                      CloudDiagnosticCode::kReady, 0, true);
}

bool VoiceAssistantService::IdleLocked() const {
    return !deinitializing_ && !stopping_ && !start_in_progress_ &&
           !focus_active_ && !transport_active_ && io_task_ == nullptr &&
           playback_task_ == nullptr &&
           (phase_ == VoiceAssistantPhase::kIdle || phase_ == VoiceAssistantPhase::kError);
}

bool VoiceAssistantService::IsIdleForAnnounce() {
    if (mutex_ == nullptr) {
        return false;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool idle = IdleLocked();
    xSemaphoreGive(mutex_);
    return idle;
}

bool VoiceAssistantService::IsAnnouncing() {
    if (mutex_ == nullptr) {
        return false;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool announcing = announce_ && !stopping_;
    xSemaphoreGive(mutex_);
    return announcing;
}

VoiceAnnounceDeferResult VoiceAssistantService::DeferAnnounceUnlessIdle(
    const VoiceAnnounceRecord& record) {
    if (mutex_ == nullptr || record.seq == 0) {
        return VoiceAnnounceDeferResult::kUnavailable;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    // IsIdleForAnnounce's snapshot, taken in the same critical section as the store: an
    // interaction ending between a separate check and the store could never hand it over.
    const bool idle = IdleLocked();
    auto result = VoiceAnnounceDeferResult::kIdle;
    if (!idle) {
        bool available = initialized_;
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
        // An offline replay can defer an announcement before the first microphone use.
        available = available || replay_active_;
#endif
        result = available && !deinitializing_ ? VoiceAnnounceDeferResult::kDeferred
                                                : VoiceAnnounceDeferResult::kUnavailable;
        if (result == VoiceAnnounceDeferResult::kDeferred) {
            deferred_announce_ = record;
        }
    }
    xSemaphoreGive(mutex_);
    if (result == VoiceAnnounceDeferResult::kDeferred) {
        ESP_LOGI(TAG, "Announce deferred until interaction ends: seq=%" PRIu32, record.seq);
    }
    return result;
}

struct VoiceAssistantService::AnnounceCommit {
    VoiceAssistantService* service = nullptr;
    int64_t claim_deadline_us = 0;
    uint32_t interaction_generation = 0;
    uint32_t transport_generation = 0;
    // Without a fence no other lock is held, so the commit may wait for mutex_ as before.
    bool wait = false;
    bool contended = false;
    bool expired = false;
    bool committed = false;
};

void VoiceAssistantService::TryCommitAnnounce(void* context) {
    // Runs under the caller's binding lock: bounded local state only. No allocation, logging,
    // I/O, join, callback or wait; mutex_ is only tried, so the Cloud -> Assistant order never
    // blocks while Cloud is held.
    auto& attempt = *static_cast<AnnounceCommit*>(context);
    auto& service = *attempt.service;
    if (xSemaphoreTake(service.mutex_, attempt.wait ? portMAX_DELAY : 0) != pdTRUE) {
        attempt.contended = true;
        return;
    }
    // Sampled with both locks held: a claim that crosses its deadline while either lock is
    // contended never commits.
    const int64_t now_us = esp_timer_get_time();
    attempt.expired = attempt.claim_deadline_us != 0 && now_us >= attempt.claim_deadline_us;
    if (!attempt.expired && service.interaction_generation_ == attempt.interaction_generation &&
        !service.stopping_ && service.focus_active_ &&
        service.transport_generation_ == attempt.transport_generation) {
        // 直接进入 Speaking：服务端紧接着下发 output.start；唤醒词据此打断播报。
        service.SetPhaseLocked(VoiceAssistantPhase::kSpeaking, "Announcing");
        // Speaking 阶段唤醒看门狗不计时：先挂上回复停滞计时，服务端迟迟不说也会结束会话。
        service.conversation_policy_.OnSpeakingStarted(now_us / 1000);
        service.transport_active_ = true;
        attempt.committed = true;
        service.PublishObservationLocked();
    }
    xSemaphoreGive(service.mutex_);
}

bool VoiceAssistantService::StartAnnounce(uint32_t announce_seq, int64_t claim_deadline_us,
                                          std::function<bool()> can_open,
                                          VoiceAnnounceCommitFence commit_fence) {
    if (mutex_ == nullptr || announce_seq == 0) {
        return false;
    }
    // The local 30 s window bounds the claim, not playback: every step before the commit
    // rechecks it with the binding, and nothing after the commit looks at either again.
    const auto claim_open = [claim_deadline_us]() {
        return claim_deadline_us == 0 || esp_timer_get_time() < claim_deadline_us;
    };
    // Evaluated without mutex_: the guard may take the cloud lock.
    const auto still_admitted = [&claim_open, &can_open]() {
        return claim_open() && (!can_open || can_open());
    };
    if (!claim_open()) {
        ESP_LOGW(TAG, "Announce session failed: seq=%" PRIu32 " stage=expired", announce_seq);
        return false;
    }
    if (can_open && !can_open()) {
        ESP_LOGW(TAG, "Announce session failed: seq=%" PRIu32 " stage=binding", announce_seq);
        return false;
    }
    const auto log_announce_failure = [announce_seq](const char* stage,
                                                     const VoiceTransportFailure& failure) {
        ESP_LOGW(TAG, "Announce session failed: seq=%" PRIu32 " stage=%s kind=%d code=%s message=%s",
                 announce_seq, stage != nullptr ? stage : "unknown",
                 static_cast<int>(failure.kind), failure.code.c_str(), failure.message.c_str());
    };
    const TaskHandle_t start_task = xTaskGetCurrentTaskHandle();
    uint32_t interaction_generation = 0;
    xSemaphoreTake(mutex_, portMAX_DELAY);
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    if (replay_active_) {
        xSemaphoreGive(mutex_);
        return false;
    }
#endif
    // 和 StartInteraction 一样按需初始化：开机后还没唤醒过也能播报。
    if (!deinitializing_ && !initialized_ && !io_retirement_owner_.IsClosed()) {
        PublishObservationLocked(true);
        recorder_.Init();
        initialized_ = true;
        phase_ = VoiceAssistantPhase::kIdle;
        message_ = "Ready";
        PublishObservationLocked();
    }
    const bool expired = !claim_open();
    const bool idle = !expired && !io_retirement_owner_.IsClosed() && initialized_ && IdleLocked();
    if (idle) {
        start_in_progress_ = true;
        start_task_ = start_task;
        trigger_ = VoiceAssistantTrigger::kRemote;
        last_wake_word_.clear();
        announce_ = true;
        playback_.ClearDeadline();
        playback_.ClearFailure();
        ClearPlaybackLocked();
        follow_up_rearm_pending_ = false;
        speaking_interrupted_ = false;
        follow_up_rearm_not_before_us_ = 0;
        conversation_policy_.Reset();
        barge_in_policy_.Reset();
        vad_end_policy_.Reset();
        vad_end_sequence_ = 0;
        vad_end_epoch_ = 0;
        playback_vad_started_ = false;
        ResetPlaybackDuckStateLocked();
        recorder_.SetPlaybackActive(false);
        barge_in_listening_vad_fallback_ = false;
        last_listening_speech_ = {};
        interrupt_onset_ms_ = 0;
        interrupt_manual_ = false;
        reconnect_pending_ = false;
        playback_epoch_policy_.Reset();
        interaction_generation = NextRealtimeVoiceGeneration(interaction_generation_);
        interaction_generation_ = interaction_generation;
        startup_.Begin(interaction_generation, esp_timer_get_time());
        SetPhaseLocked(VoiceAssistantPhase::kConnecting, "Connecting");
        diagnostic_ = CloudDiagnosticCode::kRefreshing;
        PublishObservationLocked();
    }
    xSemaphoreGive(mutex_);
    if (!idle) {
        if (expired) {
            ESP_LOGW(TAG, "Announce session failed: seq=%" PRIu32 " stage=expired", announce_seq);
        }
        return false;
    }
    ScopeExit complete_start([this, start_task]() {
        CompleteStartAttempt(start_task);
    });

    if (before_transport_callback_) {
        before_transport_callback_();
        if (!IsInteractionCurrent(interaction_generation)) {
            return false;
        }
    }
    // Credential preparation also calls this guard under the cloud lock after its load.
    if (!transport_.PrepareInteraction([this, interaction_generation, &still_admitted]() {
            return IsInteractionCurrent(interaction_generation) && still_admitted();
        }, StartupObserver(interaction_generation))) {
        const auto failure = transport_.last_failure();
        log_announce_failure("prepare", failure);
        FinishTransportFailure(failure, interaction_generation);
        return false;
    }
    if (!IsInteractionCurrent(interaction_generation)) {
        return false;
    }
    // Rolls back through the ordinary cleanup; an announce that never opened ends Ready.
    const auto abandon_unless_admitted = [&](const char* stage) {
        if (still_admitted()) return false;
        ESP_LOGW(TAG, "Announce session failed: seq=%" PRIu32 " stage=%s",
                 announce_seq, claim_open() ? stage : "expired");
        FinishInteraction(VoiceAssistantPhase::kIdle, "Ready", interaction_generation);
        return true;
    };
    if (abandon_unless_admitted("binding")) {
        return false;
    }
    if (!StartIoTask() || !StartPlaybackTask()) {
        ESP_LOGW(TAG, "Announce session failed: seq=%" PRIu32 " stage=audio_tasks", announce_seq);
        FinishInteraction(
            VoiceAssistantPhase::kError, "Assistant audio task unavailable", interaction_generation);
        return false;
    }

    AudioFocusRequest request;
    request.owner = kFocusOwner;
    request.gain = AudioFocusGain::kExclusive;
    request.resume_on_release = true;
    request.release_playback_hardware = true;
    uint32_t token = 0;
    if (!audio_focus_.RequestFocus(request, token)) {
        ESP_LOGW(TAG, "Announce session failed: seq=%" PRIu32 " stage=audio_focus", announce_seq);
        FinishInteraction(
            VoiceAssistantPhase::kError, "Audio focus unavailable", interaction_generation);
        return false;
    }
    bool focus_accepted = false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (interaction_generation_ == interaction_generation && initialized_ && !deinitializing_ &&
        !stopping_ && phase_ == VoiceAssistantPhase::kConnecting) {
        focus_active_ = true;
        focus_token_ = token;
        focus_accepted = true;
        PublishObservationLocked();
    }
    xSemaphoreGive(mutex_);
    if (!focus_accepted) {
        ESP_LOGW(TAG, "Announce session failed: seq=%" PRIu32 " stage=focus_commit", announce_seq);
        audio_focus_.ReleaseFocus(token);
        return false;
    }
    // An expired or rebound record never opens the session.
    if (abandon_unless_admitted("binding")) {
        return false;
    }

    // 序号只用于这一次 session.open：打开后立刻清掉，之后的普通会话不会带上。
    transport_.SetSessionAnnounce(announce_seq);
    uint32_t opened_transport_generation = 0;
    const bool opened = OpenTransportForInteraction(
        VoiceAssistantTrigger::kRemote, "", interaction_generation, opened_transport_generation,
        still_admitted);
    transport_.SetSessionAnnounce(0);
    if (!opened) {
        const auto failure = transport_.last_failure();
        log_announce_failure("open", failure);
        FinishTransportFailure(failure, interaction_generation);
        return false;
    }
    // Final local claim. The fence holds the binding lock (ordered before mutex_) and runs the
    // commit only while this announce's binding is live, so a binding invalidation lands either
    // wholly before the commit or after Speaking is published. While the binding lock is held
    // mutex_ is only tried: on contention both are released and this task retries until the
    // original claim deadline; a short contention is never reported as a failure.
    AnnounceCommit attempt;
    attempt.service = this;
    attempt.claim_deadline_us = claim_deadline_us;
    attempt.interaction_generation = interaction_generation;
    attempt.transport_generation = opened_transport_generation;
    attempt.wait = !commit_fence;
    bool binding_current = true;
    for (;;) {
        attempt.contended = false;
        if (commit_fence) {
            binding_current = commit_fence(&VoiceAssistantService::TryCommitAnnounce, &attempt);
        } else {
            binding_current = !can_open || can_open();
            if (binding_current) TryCommitAnnounce(&attempt);
        }
        if (!binding_current || !attempt.contended) break;
        if (!claim_open()) {
            attempt.expired = true;
            break;
        }
        vTaskDelay(1);
    }
    const bool committed = binding_current && attempt.committed;
    if (!committed) {
        ESP_LOGW(TAG, "Announce session failed: seq=%" PRIu32 " stage=%s", announce_seq,
                 attempt.expired ? "expired" : (binding_current ? "commit" : "binding"));
        FinishInteraction(VoiceAssistantPhase::kIdle, "Ready", interaction_generation);
        return false;
    }
    ESP_LOGI(TAG, "Announce session started: seq=%" PRIu32 " focus_token=%" PRIu32,
             announce_seq, token);
    return true;
}

bool VoiceAssistantService::InterruptSpeaking() {
    if (mutex_ == nullptr) {
        return false;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool accepted = initialized_ && !deinitializing_ && !stopping_ &&
                          io_running_ && transport_active_ &&
                          phase_ == VoiceAssistantPhase::kSpeaking &&
                          !interrupt_pending_ && !interrupt_processing_ && !speaking_interrupted_;
    if (accepted) {
        interrupt_pending_ = true;
        interrupt_manual_ = true;
        interrupt_onset_ms_ = static_cast<uint32_t>(esp_timer_get_time() / 1000);
        QuiescePlaybackOnInterruptConfirmLocked();
    }
    xSemaphoreGive(mutex_);
    return accepted;
}

void VoiceAssistantService::ProcessInterrupt() {
    uint32_t generation = 0;
    uint32_t onset_ms = 0;
    uint32_t playback_epoch = 0;
    bool manual = false;
    bool active = false;
    bool was_draining_tail = false;
    const int64_t process_enter_us = esp_timer_get_time();
    xSemaphoreTake(mutex_, portMAX_DELAY);
    active = initialized_ && !deinitializing_ && !stopping_ && transport_active_ &&
             phase_ == VoiceAssistantPhase::kSpeaking;
    generation = transport_generation_;
    onset_ms = interrupt_onset_ms_;
    playback_epoch = playback_epoch_policy_.current_epoch();
    manual = interrupt_manual_;
    was_draining_tail =
        interrupt_was_draining_tail_ || playback_.end_pending() || follow_up_rearm_pending_ ||
        HasQueuedSpeakingStopLocked(generation);
    interrupt_was_draining_tail_ = false;
    if (active) {
        interrupt_timing_.generation = generation;
        interrupt_timing_.playback_epoch = playback_epoch;
        interrupt_timing_.manual = manual;
        interrupt_timing_.interrupt_process_enter_us = process_enter_us;
        ClearPlaybackLocked();
        playback_.ClearDeadline();
        if (playback_.running() && playback_task_ != nullptr) {
            playback_interrupt_close_pending_ = true;
            xTaskNotifyGive(playback_task_);
        }
    } else {
        interrupt_processing_ = false;
    }
    const bool announce = announce_;
    xSemaphoreGive(mutex_);
    if (!active) {
        return;
    }
    if (announce) {
        // 播报会话没有对话可接：打断就是结束播报。
        ESP_LOGI(TAG, "Announce interrupted; ending session");
        xSemaphoreTake(mutex_, portMAX_DELAY);
        interrupt_processing_ = false;
        xSemaphoreGive(mutex_);
        StopInteraction();
        return;
    }

    // Reset the downlink decoder immediately (it belongs exclusively to assistant_io).
    // Wait for PlaybackTask to finish closing when no codec write is stalled (bounded
    // to 15 ms if a write is still in flight so a blocked speaker write never stalls
    // barge-in control signaling or uplink frame draining).
    if (audio_codec_ != nullptr) {
        audio_codec_->ResetDecoder();
    }
    const int64_t write_wait_deadline_us = esp_timer_get_time() + 15 * 1000;
    bool local_playback_idle = false;
    while (true) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        const bool write_in_flight = playback_.running() && !playback_.Idle();
        local_playback_idle =
            (!playback_.running() || (playback_.Idle() && !playback_interrupt_close_pending_)) &&
            !playback_closing_;
        xSemaphoreGive(mutex_);
        if (local_playback_idle ||
            (write_in_flight && esp_timer_get_time() >= write_wait_deadline_us)) {
            break;
        }
        vTaskDelay(1);
    }
    if (local_playback_idle && audio_output_.IsOpenForOwner(kFocusOwner)) {
        const int64_t close_begin_us = esp_timer_get_time();
        audio_output_.CloseForOwner(kFocusOwner);
        const int64_t close_return_us = esp_timer_get_time();
        xSemaphoreTake(mutex_, portMAX_DELAY);
        if (interrupt_timing_.output_close_return_us == 0) {
            interrupt_timing_.output_close_begin_us = close_begin_us;
            interrupt_timing_.output_close_return_us = close_return_us;
            interrupt_timing_.closed_by_playback_task = false;
        }
        xSemaphoreGive(mutex_);
    }

    // Commit local playback-stopped state and refresh natural tail classification once
    // before the first control send. Any output.stop arriving after vad/playback.abort
    // may be the server's abort acknowledgement and must not trigger follow-up rearm.
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool still_active = !stopping_ && transport_active_ &&
                              transport_generation_ == generation &&
                              phase_ == VoiceAssistantPhase::kSpeaking &&
                              !speaking_interrupted_;
    if (still_active) {
        playback_.ClearDeadline();
        if (local_playback_idle) {
            barge_in_policy_.StopPlayback();
            playback_vad_started_ = false;
            ResetPlaybackDuckStateLocked();
            recorder_.SetPlaybackActive(false);
        }
        if (!was_draining_tail) {
            was_draining_tail = playback_.end_pending() || follow_up_rearm_pending_ ||
                                HasQueuedSpeakingStopLocked(generation);
        }
    } else {
        interrupt_processing_ = false;
    }
    xSemaphoreGive(mutex_);
    if (!still_active) {
        return;
    }

    const bool device_vad = !manual && playback_epoch != 0;
    const bool suppress_vad = device_vad && transport_.SuppressesDeviceVadEvents(generation);
    // After output.stop the upcoming input.start resets the server's VAD state, so do not
    // open a pre-input.start VAD sequence whose later vad:end would be rejected as unpaired.
    const bool send_vad_events = device_vad && !suppress_vad && !was_draining_tail;
    const uint32_t vad_sequence = send_vad_events ? ++vad_sequence_ : 0;
    const int64_t vad_start_begin_us = send_vad_events ? esp_timer_get_time() : 0;
    const bool vad_sent = !send_vad_events || transport_.SendVadStart(
        "esp-sr", vad_sequence, onset_ms, generation, playback_epoch);
    const int64_t vad_start_return_us = send_vad_events ? esp_timer_get_time() : 0;
    const auto vad_failure = vad_sent ? VoiceTransportFailure{} : transport_.last_failure();
    const int64_t abort_begin_us = esp_timer_get_time();
    const bool sent = transport_.SendAbortSpeaking(
        device_vad ? VoiceAbortReason::kVadDetected : VoiceAbortReason::kWakeWordDetected,
        generation, playback_epoch);
    const int64_t abort_return_us = esp_timer_get_time();
    const auto abort_failure = sent ? VoiceTransportFailure{} : transport_.last_failure();
    // Ensure any speaker write that was still in flight during control sends has finished
    // and the DAC is closed before committing listening state.
    xSemaphoreTake(mutex_, portMAX_DELAY);
    ClearPlaybackLocked();
    if (playback_.running() && playback_task_ != nullptr && !local_playback_idle) {
        playback_interrupt_close_pending_ = true;
        xTaskNotifyGive(playback_task_);
    }
    xSemaphoreGive(mutex_);
    WaitForPlaybackIdle();
    if (audio_output_.IsOpenForOwner(kFocusOwner)) {
        const int64_t close_begin_us = esp_timer_get_time();
        audio_output_.CloseForOwner(kFocusOwner);
        const int64_t close_return_us = esp_timer_get_time();
        xSemaphoreTake(mutex_, portMAX_DELAY);
        if (interrupt_timing_.output_close_return_us == 0) {
            interrupt_timing_.output_close_begin_us = close_begin_us;
            interrupt_timing_.output_close_return_us = close_return_us;
            interrupt_timing_.closed_by_playback_task = false;
        }
        xSemaphoreGive(mutex_);
    }
    // After output.stop the server has already closed that reply and waits for input.start
    // before opening the next turn, so tail barge-in re-arms follow-up listening explicitly.
    const bool rearm_follow_up = !device_vad || was_draining_tail;
    VoiceInterruptTimingSnapshot timing_snapshot{};
    xSemaphoreTake(mutex_, portMAX_DELAY);
    interrupt_timing_.was_draining_tail = was_draining_tail;
    interrupt_timing_.vad_start_begin_us = vad_start_begin_us;
    interrupt_timing_.vad_start_return_us = vad_start_return_us;
    interrupt_timing_.abort_begin_us = abort_begin_us;
    interrupt_timing_.abort_return_us = abort_return_us;
    timing_snapshot = interrupt_timing_;
    interrupt_processing_ = false;
    if (!stopping_ && transport_generation_ == generation) {
        playback_.ClearDeadline();
        barge_in_policy_.StopPlayback();
        playback_vad_started_ = false;
        ResetPlaybackDuckStateLocked();
        recorder_.SetPlaybackActive(false);
        last_listening_speech_ = {};
        playback_epoch_policy_.Interrupt();
        if (rearm_follow_up) {
            vad_end_policy_.Reset();
            vad_end_sequence_ = 0;
            vad_end_epoch_ = 0;
            barge_in_listening_vad_fallback_ = false;
        } else if (send_vad_events && vad_sent && sent) {
            vad_end_sequence_ = vad_sequence;
            vad_end_epoch_ = playback_epoch;
            vad_end_policy_.Start(static_cast<uint32_t>(esp_timer_get_time() / 1000));
            barge_in_listening_vad_fallback_ = true;
        } else {
            barge_in_listening_vad_fallback_ = false;
        }
        follow_up_rearm_pending_ = rearm_follow_up;
        follow_up_rearm_not_before_us_ = 0;
        speaking_interrupted_ = true;
        status_light_.OnBargeIn();
        conversation_policy_.OnSpeakingStopped(esp_timer_get_time() / 1000);
        conversation_policy_.OnFollowUpStarted(esp_timer_get_time() / 1000);
        SetPhaseLocked(rearm_follow_up ? VoiceAssistantPhase::kSpeaking
                                       : VoiceAssistantPhase::kListening,
                       "Interrupted; listening");
    }
    xSemaphoreGive(mutex_);
    ESP_LOGI(TAG, "TTS interrupted: generation=%" PRIu32 " sequence=%" PRIu32
             " onset_ms=%" PRIu32 " vad_sent=%s abort_sent=%s source=%s",
             generation, vad_sequence, onset_ms,
             device_vad ? (suppress_vad ? "suppressed" : (vad_sent ? "yes" : "no")) : "not-needed",
             sent ? "yes" : "no", manual ? "wake-word" : "esp-sr");
    const auto delta_ms = [](int64_t end_us, int64_t begin_us) -> long long {
        return (end_us > 0 && begin_us > 0 && end_us >= begin_us)
            ? static_cast<long long>((end_us - begin_us) / 1000)
            : -1LL;
    };
    ESP_LOGI(TAG, "Interrupt timing: confirm_to_quiesce_us=%lld confirm_to_close_ms=%lld"
             " close_us=%lld confirm_to_vad_ms=%lld confirm_to_abort_ms=%lld closed_by=%s",
             static_cast<long long>(
                 timing_snapshot.playback_quiesced_us >= timing_snapshot.interrupt_confirm_us
                     ? timing_snapshot.playback_quiesced_us - timing_snapshot.interrupt_confirm_us
                     : 0),
             delta_ms(timing_snapshot.output_close_return_us, timing_snapshot.interrupt_confirm_us),
             static_cast<long long>(
                 timing_snapshot.output_close_return_us >= timing_snapshot.output_close_begin_us
                     ? timing_snapshot.output_close_return_us - timing_snapshot.output_close_begin_us
                     : 0),
             delta_ms(timing_snapshot.vad_start_return_us, timing_snapshot.interrupt_confirm_us),
             delta_ms(timing_snapshot.abort_return_us, timing_snapshot.interrupt_confirm_us),
             timing_snapshot.closed_by_playback_task ? "playback-task" : "process-interrupt");
    if (!vad_sent || !sent) {
        HandleTransportFailure(!vad_sent ? vad_failure : abort_failure);
        return;
    }
    // The realtime uplink is already running. Another listen/start would risk
    // resetting the server's capture buffer and losing the new utterance onset.
    // Explicit wake keeps its existing abort/listen contract and never replaces
    // an outstanding VAD end identity while the previous utterance is active.
    if (rearm_follow_up) {
        BeginFollowUpTurn();
    }
}

void VoiceAssistantService::MarkConnecting(const char* message) {
    if (mutex_ == nullptr) {
        return;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (!stopping_) {
        SetPhaseLocked(
            VoiceAssistantPhase::kConnecting, message != nullptr ? message : "Connecting");
    }
    xSemaphoreGive(mutex_);
}

void VoiceAssistantService::MarkListening(const char* message) {
    if (mutex_ == nullptr) {
        return;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (!stopping_) {
        SetPhaseLocked(
            VoiceAssistantPhase::kListening, message != nullptr ? message : "Listening");
    }
    xSemaphoreGive(mutex_);
}

void VoiceAssistantService::MarkSpeaking(const char* message) {
    if (mutex_ == nullptr) {
        return;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (!stopping_) {
        SetPhaseLocked(
            VoiceAssistantPhase::kSpeaking, message != nullptr ? message : "Speaking");
    }
    xSemaphoreGive(mutex_);
}

void VoiceAssistantService::MarkError(const std::string& message) {
    FinishInteraction(
        VoiceAssistantPhase::kError, message.empty() ? "Error" : message);
}

VoiceAssistantPhase VoiceAssistantService::GetPhaseSnapshot() {
    if (mutex_ == nullptr) {
        return VoiceAssistantPhase::kIdle;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const VoiceAssistantPhase phase = phase_;
    xSemaphoreGive(mutex_);
    return phase;
}

VoiceStartupMilestones VoiceAssistantService::GetStartupMilestones() {
    if (mutex_ == nullptr) return {};
    SemaphoreLock lock(mutex_);
    return startup_;
}

VoiceStartupObserver VoiceAssistantService::StartupObserver(uint32_t generation) {
    using Stage = VoiceStartupObserver::Stage;
    return {this, generation, [](void* context, uint32_t interaction, Stage stage,
                                 uint32_t connection, VoiceCredentialPath path) {
        auto& service = *static_cast<VoiceAssistantService*>(context);
        const int64_t now_us = esp_timer_get_time();
        SemaphoreLock lock(service.mutex_);
        auto& startup = service.startup_;
        if (service.interaction_generation_ != interaction || service.stopping_ ||
            service.deinitializing_ || service.phase_ != VoiceAssistantPhase::kConnecting ||
            startup.generation != interaction) return;
        switch (stage) {
            case Stage::kCredentialReady:
                startup.credential_path = path;
                startup.Mark(VoiceStartupMilestones::kCredentialReady, now_us);
                break;
            case Stage::kTransportConnected:
                startup.BeginConnection(connection, now_us);
                break;
            case Stage::kSessionReady:
                if (connection == startup.transport_generation) {
                    startup.Mark(VoiceStartupMilestones::kSessionReady, now_us);
                }
                break;
        }
    }};
}

VoiceAssistantState VoiceAssistantService::GetState() {
    VoiceAssistantState state;
    if (mutex_ == nullptr) {
        return state;
    }

    xSemaphoreTake(mutex_, portMAX_DELAY);
    state.phase = phase_;
    state.diagnostic = diagnostic_;
    state.diagnostic_at_ms = diagnostic_at_ms_;
    state.diagnostic_revision = diagnostic_revision_;
    state.trigger = trigger_;
    state.initialized = initialized_;
    state.stopping = stopping_;
    state.focus_active = focus_active_;
    state.transport_active = transport_active_;
    state.recorder_active = recorder_active_;
    state.announce = announce_;
    state.awaiting_reply = conversation_policy_.waiting_for_reply();
    display_.FillTurn(state, state.awaiting_reply);
    state.focus_token = focus_token_;
    state.message = message_;
    state.last_wake_word = last_wake_word_;
    state.transport_name = transport_.name();
    state.recorder_name = recorder_.name();
    xSemaphoreGive(mutex_);
    return state;
}

VoiceInterruptTimingSnapshot VoiceAssistantService::GetLastInterruptTimingSnapshot() {
    if (mutex_ == nullptr) {
        return {};
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const VoiceInterruptTimingSnapshot copy = interrupt_timing_;
    xSemaphoreGive(mutex_);
    return copy;
}

VoiceStatusLightSnapshot VoiceAssistantService::GetStatusLightSnapshot() {
    VoiceStatusLightSnapshot snapshot;
    if (mutex_ == nullptr) {
        return snapshot;
    }
    const int64_t now_us = esp_timer_get_time();
    xSemaphoreTake(mutex_, portMAX_DELAY);
    snapshot.phase = phase_;
    snapshot.reconnecting = reconnect_pending_;
    snapshot.awaiting_reply = conversation_policy_.waiting_for_reply();
    status_light_.Fill(snapshot, phase_, now_us);
    if (phase_ == VoiceAssistantPhase::kListening && conversation_policy_.waiting_for_follow_up()) {
        snapshot.follow_up_remaining_ms =
            std::max<int64_t>(0, conversation_policy_.follow_up_deadline_ms() - now_us / 1000);
    }
    xSemaphoreGive(mutex_);
    return snapshot;
}

VoiceTurnProgressSnapshot VoiceAssistantService::GetTurnProgressSnapshot() {
    VoiceTurnProgressSnapshot snapshot;
    if (mutex_ == nullptr) {
        return snapshot;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    display_.Fill(snapshot, conversation_policy_.waiting_for_reply(),
                  phase_ == VoiceAssistantPhase::kSpeaking && !speaking_interrupted_ && !stopping_);
    xSemaphoreGive(mutex_);
    return snapshot;
}

uint32_t VoiceAssistantService::GetVoiceDisplayRevision() {
    if (mutex_ == nullptr) {
        return 0;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const uint32_t revision = display_.PollRevision(conversation_policy_.waiting_for_reply());
    xSemaphoreGive(mutex_);
    return revision;
}

// The S3 build keeps IDF's PSRAM workaround (-mdisable-hardware-atomics), so the type-wide
// std::atomic<uint32_t>::is_always_lock_free is false there and is not the contract. The
// contract is narrower: observation_ is one naturally aligned 32-bit word that only ever sees
// an acquire load here and release stores in PublishObservationLocked, never a
// read-modify-write. These asserts pin the width and alignment; that the S3 lowering of those
// two operations is a fenced plain load or store with no lock, helper call or retry is checked
// on the production object, not here.
#ifndef ESP_PLATFORM
static_assert(std::atomic<uint32_t>::is_always_lock_free);
#endif

VoiceAssistantService::ResourceObservation VoiceAssistantService::ObserveResources() const {
    static_assert(sizeof(observation_) == sizeof(uint32_t));
    static_assert(alignof(decltype(observation_)) == sizeof(uint32_t));
    static_assert(alignof(VoiceAssistantService) >= alignof(decltype(observation_)));
    ResourceObservation observation;
    observation.bits = observation_.load(std::memory_order_acquire);
    return observation;
}

void VoiceAssistantService::PublishObservationLocked(bool transition) {
    // Recomputed from the locked flags on every store, so a late section of an older
    // generation can only republish what it finds, never what it captured earlier.
    uint32_t bits = 0;
    if (focus_active_) bits |= ResourceObservation::kFocus;
    if (transport_active_) bits |= ResourceObservation::kTransport;
    if (recorder_active_) bits |= ResourceObservation::kRecorder;
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    if (replay_active_) bits |= ResourceObservation::kUnsettled;
#endif
    if (transition || deinitializing_ || stopping_ || start_in_progress_ || reconnect_pending_) {
        bits |= ResourceObservation::kUnsettled;
    }
    observation_.store(bits, std::memory_order_release);
}

void VoiceAssistantService::SetPhaseLocked(VoiceAssistantPhase phase, const char* message) {
    if (phase_ != phase) display_.OnPhaseChanged(phase);
    phase_ = phase;
    if (phase != VoiceAssistantPhase::kError) diagnostic_ = CloudDiagnosticCode::kReady;
    if (message != nullptr) {
        message_ = message;
    }
}

bool VoiceAssistantService::IsInteractionCurrent(uint32_t generation) {
    if (mutex_ == nullptr) {
        return false;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool current = initialized_ && !deinitializing_ &&
                         interaction_generation_ == generation &&
                         !stopping_ &&
                         phase_ != VoiceAssistantPhase::kIdle &&
                         phase_ != VoiceAssistantPhase::kError;
    xSemaphoreGive(mutex_);
    return current;
}

void VoiceAssistantService::FinishTransportFailure(const VoiceTransportFailure& failure,
                                                     uint32_t expected_generation) {
    const auto diagnostic = VoiceFailureDiagnostic(failure);
    FinishInteraction(diagnostic == CloudDiagnosticCode::kCancelled ? VoiceAssistantPhase::kIdle
                                                                   : VoiceAssistantPhase::kError,
                      CloudDiagnosticTitle(diagnostic), expected_generation, diagnostic);
}

void VoiceAssistantService::FinishInteraction(VoiceAssistantPhase final_phase,
                                               const std::string& message,
                                               uint32_t expected_generation,
                                               CloudDiagnosticCode diagnostic,
                                               uint32_t expected_recording_transport_generation,
                                               bool local_stop) {
    if (mutex_ == nullptr) {
        return;
    }

    const TaskHandle_t current_task = xTaskGetCurrentTaskHandle();
    uint32_t cleanup_generation = 0;
    uint32_t cancelled_interaction_generation = 0;
    uint32_t transport_generation = 0;
    uint32_t token = 0;
    bool should_release = false;
    bool should_end_session = false;
    bool should_stop_recorder = false;
    bool called_from_io_task = false;
    bool called_from_start_task = false;
    TaskRetirementTicket retirement;
    TaskRetirementTicket playback_retirement;

    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (expected_generation != 0 && interaction_generation_ != expected_generation) {
        xSemaphoreGive(mutex_);
        return;
    }
    // A delayed capture failure must not cancel a reconnect or a legitimate recorder stop.
    if (expected_recording_transport_generation != 0 &&
        (!initialized_ || deinitializing_ || stopping_ || !io_running_ ||
         !transport_active_ || !recorder_active_ ||
         transport_generation_ != expected_recording_transport_generation ||
         (phase_ != VoiceAssistantPhase::kListening && phase_ != VoiceAssistantPhase::kSpeaking))) {
        xSemaphoreGive(mutex_);
        return;
    }
    retirement = io_retirement_;
    playback_retirement = playback_retirement_;
    if (stopping_) {
        const uint32_t pending_cleanup_generation = cleanup_generation_;
        const bool same_cleanup_task = cleanup_.task == current_task;
        const bool called_from_io_task = io_task_ != nullptr && io_task_ == current_task;
        const bool called_from_start_task = start_in_progress_ && start_task_ == current_task;
        xSemaphoreGive(mutex_);
        if (!same_cleanup_task && !called_from_io_task && !called_from_start_task) {
            WaitForCleanupComplete(pending_cleanup_generation);
            retirement.Join();
            playback_retirement.Join();
        }
        return;
    }

    stopping_ = true;
    cleanup_resources_released_ = false;
    cleanup_.task = current_task;
    cancelled_interaction_generation = interaction_generation_;
    cleanup_generation = NextRealtimeVoiceGeneration(interaction_generation_);
    interaction_generation_ = cleanup_generation;
    cleanup_generation_ = cleanup_generation;
    cleanup_.final_phase = final_phase;
    cleanup_.message = message.empty() ? "Ready" : message;
    cleanup_.diagnostic = final_phase == VoiceAssistantPhase::kError ? diagnostic : CloudDiagnosticCode::kReady;
    diagnostic_at_ms_ = esp_timer_get_time() / 1000;
    diagnostic_revision_ = NextCloudDiagnosticRevision();
    token = focus_token_;
    should_release = focus_active_;
    // Ordinary interactions commit a realtime input. input.stop would submit its silent tail.
    should_end_session = local_stop && transport_active_ && !announce_;
    should_stop_recorder = recorder_active_;
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    const bool offline = replay_active_;
#else
    constexpr bool offline = false;
#endif
    announce_ = false;
    transport_generation = transport_generation_;
    called_from_io_task = io_task_ != nullptr && io_task_ == current_task;
    called_from_start_task = start_in_progress_ && start_task_ == current_task;
    io_running_ = false;
    playback_.set_running(false);
    ClearPlaybackLocked();
    if (playback_task_ != nullptr) xTaskNotifyGive(playback_task_);
    inbound_events_.Clear();
    reconnect_pending_ = false;
    transport_generation_ = 0;
    interrupt_pending_ = false;
    interrupt_processing_ = false;
    interrupt_manual_ = false;
    interrupt_was_draining_tail_ = false;
    playback_interrupt_close_pending_ = false;
    interrupt_onset_ms_ = 0;
    barge_in_policy_.Reset();
    vad_end_policy_.Reset();
    vad_end_sequence_ = 0;
    vad_end_epoch_ = 0;
    playback_epoch_policy_.Reset();
    playback_vad_started_ = false;
    ResetPlaybackDuckStateLocked();
    if (!offline) recorder_.SetPlaybackActive(false);
    barge_in_listening_vad_fallback_ = false;
    last_listening_speech_ = {};
    follow_up_rearm_pending_ = false;
    follow_up_rearm_not_before_us_ = 0;
    conversation_policy_.Reset();
    message_ = "Stopping";
    PublishObservationLocked();
    xSemaphoreGive(mutex_);

    // Release capture first. Network shutdown may wait for the websocket task, but
    // disabling wake must stop ADC ownership immediately.
    StopRecorderIfNeeded(should_stop_recorder);
    if (!offline) DiscardPendingRecorderFrames();
    if (should_end_session) {
        transport_.SendSessionEnd(transport_generation);
    }
    // Closing before joining assistant_io wakes a reconnect attempt that is blocked
    // in OpenAudioChannel.
    if (!offline) {
        transport_.CloseAudioChannel();
        transport_.WaitForAudioChannelClosed();
    }
    retirement.Join();
    // The speaker must be quiet before its output closes and focus returns to music.
    playback_retirement.Join();
    reconnect_coordinator_.Cancel(cancelled_interaction_generation);

    audio_output_.CloseForOwner(kFocusOwner);
    if (audio_codec_ != nullptr) {
        audio_codec_->Reset();
    }
    ReleaseFocusIfNeeded(token, should_release);

    xSemaphoreTake(mutex_, portMAX_DELAY);
    InteractionCompletion completion{};
    if (stopping_ && cleanup_generation_ == cleanup_generation) {
        focus_active_ = false;
        transport_active_ = false;
        recorder_active_ = false;
        focus_token_ = 0;
        playback_.ClearDeadline();
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
        // External Stop can own teardown while assistant_play still has a write in flight.
        if (saved_playback_queue_) {
            playback_.SwapQueue(*saved_playback_queue_);
            saved_playback_queue_.reset();
        }
#endif
        cleanup_resources_released_ = true;
        // One store inside the generation check: readers never see one flag dropped without
        // the others, and a stale cleanup publishes nothing.
        PublishObservationLocked();
        completion = CompleteInteractionCleanupLocked(cleanup_generation);
    }
    xSemaphoreGive(mutex_);
    DispatchCompletion(completion);
    if (!called_from_io_task && !called_from_start_task) {
        WaitForCleanupComplete(cleanup_generation);
    }
}

VoiceAssistantService::InteractionCompletion
VoiceAssistantService::CompleteInteractionCleanupLocked(uint32_t generation) {
    if (!stopping_ || start_in_progress_ || !cleanup_resources_released_ ||
        io_task_ != nullptr || playback_task_ != nullptr ||
        cleanup_generation_ != generation) {
        return {};
    }

    InteractionCompletion completion{};
    SetPhaseLocked(cleanup_.final_phase, cleanup_.message.c_str());
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    if (replay_active_) {
        completion.handler = std::exchange(replay_handler_, nullptr);
        completion.replay = replay_;
        replay_active_ = false;
    }
#endif
    diagnostic_ = cleanup_.diagnostic;
    stopping_ = false;
    cleanup_resources_released_ = false;
    cleanup_generation_ = 0;
    cleanup_.task = nullptr;
    PublishObservationLocked();
    LogVoiceMemorySnapshot("Interaction memory end", generation);
    // 只在锁内转移所有权；回调由调用方在释放服务锁后执行，不在锁内建立会话或登记。
    if (!deinitializing_) completion.deferred = deferred_announce_;
    deferred_announce_ = {};
    return completion;
}

void VoiceAssistantService::DispatchCompletion(const InteractionCompletion& completion) {
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    if (completion.handler) completion.handler(completion.replay);
#endif
    // The callback is set once before Init, so reading it here without mutex_ is safe.
    if (completion.deferred.seq != 0 && deferred_announce_callback_) {
        deferred_announce_callback_(completion.deferred);
    }
}

void VoiceAssistantService::CompleteStartAttempt(TaskHandle_t task) {
    if (mutex_ == nullptr) {
        return;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    InteractionCompletion completion{};
    if (start_in_progress_ && start_task_ == task) {
        start_in_progress_ = false;
        start_task_ = nullptr;
        PublishObservationLocked();
        if (stopping_ && cleanup_resources_released_) {
            completion = CompleteInteractionCleanupLocked(cleanup_generation_);
        }
    }
    xSemaphoreGive(mutex_);
    DispatchCompletion(completion);
}

void VoiceAssistantService::WaitForCleanupComplete(uint32_t generation) {
    if (mutex_ == nullptr) {
        return;
    }
    while (true) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        const bool complete = !stopping_ || cleanup_generation_ != generation;
        xSemaphoreGive(mutex_);
        if (complete) {
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

void VoiceAssistantService::ReleaseFocusIfNeeded(uint32_t token, bool should_release) {
    if (should_release && token != 0) {
        audio_focus_.ReleaseFocus(token);
        ESP_LOGI(TAG, "Interaction stopped: focus_token=%" PRIu32, token);
    }
}

bool VoiceAssistantService::OpenTransportForInteraction(VoiceAssistantTrigger trigger,
                                                        const std::string& wake_word,
                                                        uint32_t generation,
                                                        uint32_t& transport_generation,
                                                        const std::function<bool()>& can_open) {
    transport_generation = 0;
    if (!transport_.Start()) {
        return false;
    }
    if (!transport_.OpenAudioChannel([this, generation, &can_open]() {
            return IsInteractionCurrent(generation) && (!can_open || can_open());
        }, StartupObserver(generation))) {
        return false;
    }
    if (!IsInteractionCurrent(generation)) {
        transport_.CloseAudioChannel();
        return false;
    }
    const uint32_t opened_transport_generation = transport_.connection_generation();
    if (opened_transport_generation == 0) {
        transport_.CloseAudioChannel();
        return false;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    bool current = initialized_ && !deinitializing_ &&
                         interaction_generation_ == generation && !stopping_ &&
                         phase_ == VoiceAssistantPhase::kConnecting;
    if (current) {
        transport_generation_ = opened_transport_generation;
        transport_generation = opened_transport_generation;
    }
    xSemaphoreGive(mutex_);
    if (!current) {
        transport_.CloseAudioChannel();
        return false;
    }
    if (trigger == VoiceAssistantTrigger::kWakeWord && !wake_word.empty() &&
        !transport_.SendWakeWordDetected(wake_word, opened_transport_generation)) {
        transport_.CloseAudioChannel();
        return false;
    }
    return true;
}

bool VoiceAssistantService::StartRecorderForInteraction(uint32_t generation) {
    VoiceRecorderConfig config;
    config.frame_duration_ms = 60;
    if (!recorder_.Start(config)) {
        return false;
    }

    bool current = false;
    if (mutex_ != nullptr) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        current = interaction_generation_ == generation &&
                  initialized_ && !deinitializing_ &&
                  !stopping_ &&
                  phase_ == VoiceAssistantPhase::kConnecting;
        if (current) {
            recorder_active_ = true;
            startup_.Mark(VoiceStartupMilestones::kCaptureReady, esp_timer_get_time());
            PublishObservationLocked();
        }
        xSemaphoreGive(mutex_);
    }
    if (!current) {
        recorder_.Stop();
    }
    return current;
}

void VoiceAssistantService::StopRecorderIfNeeded(bool should_stop) {
    if (should_stop) {
        recorder_.Stop();
    }
}

void VoiceAssistantService::IoTaskEntry(void* arg) {
    static_cast<VoiceAssistantService*>(arg)->IoTask();
}

bool VoiceAssistantService::AudioWorkerAllowedLocked() const {
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    // The offline player never initializes a microphone or wake model.
    if (replay_active_) return !deinitializing_ && !stopping_;
#endif
    return initialized_ && !deinitializing_ && !stopping_;
}

bool VoiceAssistantService::StartIoTask() {
    if (mutex_ == nullptr) {
        return false;
    }

    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (!AudioWorkerAllowedLocked() || io_retirement_owner_.IsClosed() ||
        phase_ != VoiceAssistantPhase::kConnecting) {
        xSemaphoreGive(mutex_);
        return false;
    }
    // session.ready can be followed by initialize before this task has been created.
    io_running_ = true;
    if (io_task_ != nullptr) {
        xSemaphoreGive(mutex_);
        return true;
    }

    const TaskRetirementTicket previous_retirement = io_retirement_;
    io_retirement_ = ReserveTaskRetirement(io_retirement_owner_, IoTaskEntry, this);
    TaskHandle_t created_task = nullptr;

#if CONFIG_SOC_CPU_CORES_NUM > 1
    const BaseType_t created = !io_retirement_ || FailResource(ResourceFailure::kVoiceTask) ? pdFAIL : xTaskCreatePinnedToCoreWithCaps(
        TaskRetirementEntry, "assistant_io", kIoTaskStackBytes,
        TaskRetirementContext(io_retirement_), kIoTaskPriority, &created_task, 1,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created = !io_retirement_ || FailResource(ResourceFailure::kVoiceTask) ? pdFAIL : xTaskCreateWithCaps(
        TaskRetirementEntry, "assistant_io", kIoTaskStackBytes,
        TaskRetirementContext(io_retirement_), kIoTaskPriority, &created_task,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
    if (created != pdPASS) {
        CancelTaskRetirement(io_retirement_);
        io_retirement_ = previous_retirement;
        const unsigned internal_free = static_cast<unsigned>(
            heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        const unsigned internal_largest = static_cast<unsigned>(
            heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        const unsigned psram_free = static_cast<unsigned>(
            heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        const unsigned psram_largest = static_cast<unsigned>(
            heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        ESP_LOGE(TAG,
                 "Failed to create assistant I/O task in PSRAM: internal_free=%u "
                 "internal_largest=%u psram_free=%u psram_largest=%u stack=%u",
                 internal_free, internal_largest, psram_free, psram_largest,
                 static_cast<unsigned>(kIoTaskStackBytes));
        io_running_ = false;
        io_task_ = nullptr;
        xSemaphoreGive(mutex_);
        return false;
    }
    io_task_ = created_task;
    PublishTaskRetirement(io_retirement_, created_task);
    ESP_LOGI(TAG,
             "Assistant I/O task ready in PSRAM: internal_free=%u largest=%u",
             static_cast<unsigned>(
                 heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
             static_cast<unsigned>(
                 heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
    xSemaphoreGive(mutex_);
    return true;
}

void VoiceAssistantService::PlaybackTaskEntry(void* arg) {
    static_cast<VoiceAssistantService*>(arg)->PlaybackTask();
}

bool VoiceAssistantService::StartPlaybackTask() {
    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (!AudioWorkerAllowedLocked() || playback_retirement_owner_.IsClosed() ||
        phase_ != VoiceAssistantPhase::kConnecting) {
        xSemaphoreGive(mutex_);
        return false;
    }
    playback_.set_running(true);
    if (playback_task_ != nullptr) {
        xSemaphoreGive(mutex_);
        return true;
    }

    const TaskRetirementTicket previous_retirement = playback_retirement_;
    playback_retirement_ = ReserveTaskRetirement(
        playback_retirement_owner_, PlaybackTaskEntry, this);
    TaskHandle_t created_task = nullptr;
    // Same core as assistant_io: AFE and capture own core 0, and the codec write only
    // waits on DMA, so the two tasks share core 1 without competing for CPU.
#if CONFIG_SOC_CPU_CORES_NUM > 1
    const BaseType_t created = !playback_retirement_ || FailResource(ResourceFailure::kVoiceTask)
        ? pdFAIL : xTaskCreatePinnedToCoreWithCaps(
        TaskRetirementEntry, "assistant_play", kPlaybackTaskStackBytes,
        TaskRetirementContext(playback_retirement_), kPlaybackTaskPriority, &created_task, 1,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created = !playback_retirement_ || FailResource(ResourceFailure::kVoiceTask)
        ? pdFAIL : xTaskCreateWithCaps(
        TaskRetirementEntry, "assistant_play", kPlaybackTaskStackBytes,
        TaskRetirementContext(playback_retirement_), kPlaybackTaskPriority, &created_task,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
    if (created != pdPASS) {
        CancelTaskRetirement(playback_retirement_);
        playback_retirement_ = previous_retirement;
        playback_.set_running(false);
        playback_task_ = nullptr;
        xSemaphoreGive(mutex_);
        ESP_LOGE(TAG, "Failed to create assistant playback task in PSRAM: stack=%u",
                 static_cast<unsigned>(kPlaybackTaskStackBytes));
        return false;
    }
    playback_task_ = created_task;
    PublishTaskRetirement(playback_retirement_, created_task);
    xSemaphoreGive(mutex_);
    return true;
}

bool VoiceAssistantService::RequestPlaybackDuckLocked(bool continuing, uint32_t volume_epoch) {
    if constexpr (kConversationDuck == PlaybackDuck::kOff) return false;
    constexpr int64_t kMaxDuckWindowUs = 1400 * 1000;
    constexpr int64_t kMaxVadSpeechFreshnessUs = 300 * 1000;
    const uint32_t revocation = recorder_.PlaybackDuckRevocationEpoch();
    if (!continuing || audio_output_.effective_volume() < kMinConversationDuckVolume ||
        revocation != playback_duck_revocation_epoch_ || volume_epoch != playback_duck_volume_epoch_) {
        playback_duck_engaged_ = false;
        playback_duck_engaged_us_ = 0;
        playback_duck_revocation_epoch_ = revocation;
        playback_duck_volume_epoch_ = volume_epoch;
        return false;
    }

    const int64_t now_us = esp_timer_get_time();
    const bool direct = recorder_.PlaybackDuckRequested();
    const bool vad_fresh = playback_vad_speech_active_ && playback_vad_speech_updated_us_ > 0 &&
        now_us >= playback_vad_speech_updated_us_ &&
        now_us - playback_vad_speech_updated_us_ <= kMaxVadSpeechFreshnessUs;
    const bool early_barge_in = vad_fresh && barge_in_policy_.early_duck_requested();
    const bool requested = direct || early_barge_in;
    if (requested && !playback_duck_engaged_) {
        playback_duck_engaged_ = true;
        playback_duck_engaged_us_ = now_us;
    }
    const bool within_window = playback_duck_engaged_ && now_us >= playback_duck_engaged_us_ &&
        now_us - playback_duck_engaged_us_ < kMaxDuckWindowUs;
    // A persistent direct or early request cannot restart the same expired window.
    if (!requested && (!vad_fresh || !within_window)) playback_duck_engaged_ = false;
    return within_window && (requested || vad_fresh);
}

void VoiceAssistantService::PlaybackTask() {
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    uint32_t attenuated_frames = 0;
    uint32_t conversation_frames = 0;
#endif
    while (true) {
        VoicePlaybackQueue::Frame frame;
        bool close_for_interrupt = false;
        VoicePlaybackBuffer::Claim claim{};
        xSemaphoreTake(mutex_, portMAX_DELAY);
        if (playback_.running() && playback_interrupt_close_pending_) {
            playback_interrupt_close_pending_ = false;
            playback_closing_ = true;
            barge_in_policy_.StopPlayback();
            playback_vad_started_ = false;
            ResetPlaybackDuckStateLocked();
            recorder_.SetPlaybackActive(false);
            close_for_interrupt = true;
        } else {
            claim = playback_.ClaimNext(frame);
        }
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
        const bool replay = replay_active_;
#else
        constexpr bool replay = false;
#endif
        xSemaphoreGive(mutex_);
        if (close_for_interrupt) {
            const int64_t close_begin_us = esp_timer_get_time();
            audio_output_.CloseForOwner(kFocusOwner);
            const int64_t close_return_us = esp_timer_get_time();
            xSemaphoreTake(mutex_, portMAX_DELAY);
            if (interrupt_timing_.output_close_return_us == 0) {
                interrupt_timing_.output_close_begin_us = close_begin_us;
                interrupt_timing_.output_close_return_us = close_return_us;
                interrupt_timing_.closed_by_playback_task = true;
            }
            playback_closing_ = false;
            xSemaphoreGive(mutex_);
            continue;
        }
        if (!claim.running) {
            break;
        }
        if (!claim.has_frame && claim.end_pending) {
            // The reply has ended and its last frame is in DMA. Closing disables I2S at
            // once, so let it play out before closing and re-arming the next turn.
            const int64_t remaining_us =
                VoicePlaybackBuffer::RemainingDrainUs(claim.deadline_us, esp_timer_get_time());
            if (remaining_us > 0) {
                ulTaskNotifyTake(pdTRUE, std::max<TickType_t>(
                    1, pdMS_TO_TICKS((remaining_us + 999) / 1000)));
                continue;
            }
            bool close = false;
            bool interrupt_waiting = false;
            xSemaphoreTake(mutex_, portMAX_DELAY);
            interrupt_waiting = interrupt_pending_ || interrupt_processing_ ||
                                playback_interrupt_close_pending_;
            if (playback_.CompleteDrain(interrupt_waiting)) {
                barge_in_policy_.StopPlayback();
                playback_vad_started_ = false;
                ResetPlaybackDuckStateLocked();
                recorder_.SetPlaybackActive(false);
                playback_closing_ = true;
                close = true;
                display_.EndReply();
                if (!stopping_ && phase_ == VoiceAssistantPhase::kSpeaking &&
                    !speaking_interrupted_ && !announce_) {
                    follow_up_rearm_pending_ = true;
                    follow_up_rearm_not_before_us_ =
                        esp_timer_get_time() + kFollowUpControlGraceUs;
                    message_ = "Preparing follow-up";
                }
            }
            xSemaphoreGive(mutex_);
            if (close) {
                audio_output_.CloseForOwner(kFocusOwner);
                xSemaphoreTake(mutex_, portMAX_DELAY);
                playback_closing_ = false;
                xSemaphoreGive(mutex_);
            } else if (interrupt_waiting) {
                // assistant_io clears the interrupt at a lower priority on this core; block
                // instead of spinning so it can run ClearPlaybackLocked.
                ulTaskNotifyTake(pdTRUE, 1);
            }
            continue;
        }
        if (!claim.has_frame) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
            continue;
        }

        PcmLevelMeter frame_level;
        frame_level.Add(frame.pcm.data(), frame.pcm.size());
        const uint8_t light_level = VoiceStatusLightModel::LevelFromRmsDbfs(frame_level.RmsDbfs());

        // Open on first use so a reply plays at the rate its decoder produced.
        // On transient open/I2C errors, back off once and retry this exact claimed
        // frame unless the reply was stopped or cleared while backing off.
        bool written = false;
        const auto claim_current = [&] {
            return playback_.running() && !stopping_ && !speaking_interrupted_ &&
                   !interrupt_pending_ && !interrupt_processing_ &&
                   !playback_interrupt_close_pending_ &&
                   playback_.clear_generation() == claim.clear_generation;
        };
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
        int64_t write_us = 0;
#endif
        bool codec_open = audio_output_.IsOpenForOwner(kFocusOwner) ||
            audio_output_.OpenForOwner(kFocusOwner, frame.sample_rate, 1, 16);
        if (!codec_open) {
            // A tick delay can start just before a tick boundary.
            const int64_t retry_after_us = esp_timer_get_time() + 20 * 1000;
            vTaskDelay(std::max<TickType_t>(1, pdMS_TO_TICKS(20)));
            while (esp_timer_get_time() < retry_after_us) vTaskDelay(1);
            xSemaphoreTake(mutex_, portMAX_DELAY);
            const bool retry_allowed = claim_current();
            xSemaphoreGive(mutex_);
            if (retry_allowed) {
                codec_open = audio_output_.IsOpenForOwner(kFocusOwner) ||
                    audio_output_.OpenForOwner(kFocusOwner, frame.sample_rate, 1, 16);
            }
        }
        // Either open can block on I2C while an interrupt drops this reply.
        xSemaphoreTake(mutex_, portMAX_DELAY);
        if (!claim_current()) {
            playback_.AbandonWrite();
            xSemaphoreGive(mutex_);
            continue;
        }
        const bool conversation = !replay && !announce_ && recorder_active_ &&
            phase_ == VoiceAssistantPhase::kSpeaking;
        const bool continuing = conversation && playback_vad_started_ && last_written_epoch_valid_ &&
            frame.playback_epoch == last_written_playback_epoch_;
        const uint32_t volume_epoch = audio_output_.duck_ineligible_epoch();
        const bool request_duck = RequestPlaybackDuckLocked(continuing, volume_epoch);
        xSemaphoreGive(mutex_);
        if (codec_open) {
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
            const int64_t write_start = replay ? esp_timer_get_time() : 0;
#endif
            // The first write after a clear or new reply epoch must start at unity,
            // even when the same owner keeps the DAC open across two playback epochs.
            auto duck = PlaybackDuck::kOff;
            if (continuing && kConversationDuck != PlaybackDuck::kOff) {
                duck = request_duck ? kConversationDuck : PlaybackDuck::kRelease;
            }
            bool* changed = nullptr;
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
            bool attenuated = false;
            if (conversation) changed = &attenuated;
#endif
            written = audio_output_.WriteForOwner(
                kFocusOwner, frame.pcm.data(),
                static_cast<int>(frame.pcm.size() * sizeof(int16_t)), duck, changed, volume_epoch);
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
            if (attenuated) ++attenuated_frames;
            if (conversation && written) ++conversation_frames;
            if (replay) write_us = esp_timer_get_time() - write_start;
#endif
        }
        const int64_t write_return_us = codec_open ? esp_timer_get_time() : 0;
        xSemaphoreTake(mutex_, portMAX_DELAY);
        if (write_return_us != 0 &&
            (interrupt_pending_ || interrupt_processing_ || playback_interrupt_close_pending_)) {
            interrupt_timing_.last_write_return_us = write_return_us;
        }
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
        if (replay) VoiceReplayStats::Peak(replay_.speaker_write_max_us, write_us);
#endif
        // A frame written after an interrupt cleared the queue is not counted, so the
        // drain deadline and barge-in window only follow audio that is still wanted.
        if (playback_.FinishWrite(written, claim.clear_generation)) {
            const int64_t now_us = esp_timer_get_time();
            startup_.Mark(VoiceStartupMilestones::kFirstCodecWrite, now_us);
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
            if (replay) {
                replay_.OnWritten();
                playback_.ExtendDeadline(frame.frame_duration_ms, now_us);
                xSemaphoreGive(mutex_);
                continue;
            }
#endif
            status_light_.OnPlaybackFrame(light_level, now_us);
            RecordPlaybackFrameLocked(frame.playback_epoch, frame.frame_duration_ms, now_us);
            if (display_.OnFrameWritten(frame.playback_epoch, frame.audio_seq)) {
                // The text is household reply speech; log its length only.
                ESP_LOGI(TAG, "Caption shown: epoch=%" PRIu32 " seq=%" PRIu32 " bytes=%u",
                         frame.playback_epoch, frame.audio_seq,
                         static_cast<unsigned>(display_.caption_text().size()));
            }
        }
        xSemaphoreGive(mutex_);
    }

#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    if (conversation_frames || attenuated_frames) {
        ESP_LOGI(TAG, "Conversation output: frames=%" PRIu32 " attenuated_frames=%" PRIu32,
                 conversation_frames, attenuated_frames);
    }
#endif
    xSemaphoreTake(mutex_, portMAX_DELAY);
    playback_interrupt_close_pending_ = false;
    playback_closing_ = false;
    playback_.ReleaseWriter();
    playback_task_ = nullptr;
    InteractionCompletion completion{};
    if (stopping_ && cleanup_resources_released_) {
        completion = CompleteInteractionCleanupLocked(cleanup_generation_);
    }
    xSemaphoreGive(mutex_);
    DispatchCompletion(completion);
}

void VoiceAssistantService::ClearPlaybackLocked() {
    playback_.Clear();
    display_.ClearCaption();
    ResetPlaybackDuckStateLocked();
}

bool VoiceAssistantService::HasQueuedSpeakingStopLocked(uint32_t generation) const {
    return inbound_events_.Any([&](const VoiceInboundEvent& ev) {
        return ev.type == VoiceInboundEventType::kSpeakingStopped &&
               ev.transport_generation == generation &&
               playback_epoch_policy_.AcceptStop(ev.playback_epoch);
    });
}

void VoiceAssistantService::QuiescePlaybackOnInterruptConfirmLocked() {
    const int64_t confirm_us = esp_timer_get_time();
    interrupt_timing_ = {};
    interrupt_timing_.generation = transport_generation_;
    interrupt_timing_.playback_epoch = playback_epoch_policy_.current_epoch();
    interrupt_timing_.manual = interrupt_manual_;
    interrupt_timing_.interrupt_confirm_us = confirm_us;
    interrupt_was_draining_tail_ =
        playback_.end_pending() || follow_up_rearm_pending_ ||
        HasQueuedSpeakingStopLocked(transport_generation_);
    if (playback_.running() && playback_task_ != nullptr) {
        playback_interrupt_close_pending_ = true;
    }
    ClearPlaybackLocked();
    playback_.ClearDeadline();
    if (playback_task_ != nullptr) {
        xTaskNotifyGive(playback_task_);
    }
    interrupt_timing_.playback_quiesced_us = esp_timer_get_time();
}

void VoiceAssistantService::WaitForPlaybackIdle() {
    // The worker writes one frame at a time, so this returns within a frame or two of
    // a clear, and after the queued audio when called at the end of a reply.
    while (true) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        const bool idle =
            (!playback_.running() || (playback_.Idle() && !playback_interrupt_close_pending_)) &&
            !playback_closing_;
        xSemaphoreGive(mutex_);
        if (idle) {
            return;
        }
        vTaskDelay(1);
    }
}

#if RODAKOS_VOICE_HAS_DIAGNOSTICS
VoiceReplayStats VoiceAssistantService::GetPlaybackDiagnostic() {
    if (mutex_ == nullptr) return {};
    SemaphoreLock lock(mutex_);
    return replay_;
}

bool VoiceAssistantService::ReplayCurrentLocked(uint32_t generation) const {
    return !stopping_ && !deinitializing_ && !replay_stop_requested_ &&
           generation == interaction_generation_;
}

bool VoiceAssistantService::RequestPlaybackDiagnosticStop() {
    if (mutex_ == nullptr) return false;
    SemaphoreLock lock(mutex_);
    if (!replay_active_) return false;
    // The offline run may have no wake_notify task. Let assistant_io perform cleanup.
    replay_stop_requested_ = true;
    playback_.set_running(false);
    ClearPlaybackLocked();
    playback_.ClearDeadline();
    if (playback_task_) xTaskNotifyGive(playback_task_);
    return true;
}

VoiceReplayStatus VoiceAssistantService::StartPlaybackDiagnostic(VoiceReplayMode mode,
                                                                 VoiceReplayResultHandler handler) {
    const auto reject = [mode, handler](VoiceReplayStatus status) {
        if (handler) handler({mode, status});
        return status;
    };
    if (mutex_ == nullptr || (mode != VoiceReplayMode::kJitter && mode != VoiceReplayMode::kBurst)) {
        return reject(VoiceReplayStatus::kTaskError);
    }
    const TaskHandle_t task = xTaskGetCurrentTaskHandle();
    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (!IdleLocked() || io_retirement_owner_.IsClosed()) {
        xSemaphoreGive(mutex_);
        return reject(VoiceReplayStatus::kBusy);
    }
    start_in_progress_ = true;
    start_task_ = task;
    replay_active_ = true;
    replay_stop_requested_ = false;
    replay_ = {mode, VoiceReplayStatus::kRunning};
    replay_handler_ = handler;
    const uint32_t generation = NextRealtimeVoiceGeneration(interaction_generation_);
    interaction_generation_ = generation;
    startup_.Begin(generation, esp_timer_get_time());
    speaking_interrupted_ = false;
    playback_.ClearDeadline();
    playback_.ClearFailure();
    playback_.BeginReply();
    SetPhaseLocked(VoiceAssistantPhase::kConnecting, "Voice test");
    PublishObservationLocked();
    xSemaphoreGive(mutex_);

    const bool started = StartIoTask();
    VoiceReplayStatus status = VoiceReplayStatus::kRunning;
    if (!started) {
        {
            SemaphoreLock lock(mutex_);
            status = ReplayCurrentLocked(generation) ? VoiceReplayStatus::kTaskError : VoiceReplayStatus::kCancelled;
            replay_.status = status;
        }
        FinishInteraction(VoiceAssistantPhase::kIdle, "Ready", generation);
    }
    CompleteStartAttempt(task);
    return status;
}

void VoiceAssistantService::RunPlaybackDiagnostic(uint32_t generation, VoiceReplayMode mode) {
    // Opus needs the assistant_io PSRAM stack. Neither USB nor wake_notify can host it.
    const auto run = [&]() {
        if (!StartPlaybackTask()) return VoiceReplayStatus::kTaskError;
        AudioFocusRequest request;
        request.owner = kFocusOwner;
        request.gain = AudioFocusGain::kExclusive;
        request.resume_on_release = true;
        request.release_playback_hardware = true;
        uint32_t token = 0;
        if (!audio_focus_.RequestFocus(request, token)) return VoiceReplayStatus::kFocusBusy;
        if (!audio_output_.ReserveOwner(kFocusOwner, true)) {
            audio_focus_.ReleaseFocus(token);
            return VoiceReplayStatus::kFocusBusy;
        }
        bool current;
        {
            SemaphoreLock lock(mutex_);
            current = ReplayCurrentLocked(generation);
            if (current) {
                focus_active_ = true;
                focus_token_ = token;
                SetPhaseLocked(VoiceAssistantPhase::kSpeaking, "Voice test");
                PublishObservationLocked();
            }
        }
        if (!current) {
            audio_output_.CloseForOwner(kFocusOwner);
            audio_focus_.ReleaseFocus(token);
            return VoiceReplayStatus::kCancelled;
        }
        try {
            // Clearing a deque can retain a larger block map after a stalled write.
            auto saved_queue = std::make_unique<VoicePlaybackQueue>(kMaxQueuedPlaybackFrames);
            {
                SemaphoreLock lock(mutex_);
                if (!ReplayCurrentLocked(generation)) return VoiceReplayStatus::kCancelled;
                playback_.SwapQueue(*saved_queue);
                saved_playback_queue_ = std::move(saved_queue);
            }
            return ReplayDiagnosticFrames(generation, mode);
        } catch (const std::bad_alloc&) {
            return VoiceReplayStatus::kNoMemory;
        }
    };
    auto result = run();
    if (result == VoiceReplayStatus::kComplete) {
        WaitForPlaybackIdle();
        DrainPlayback();
    }
    {
        SemaphoreLock lock(mutex_);
        if (playback_.failed()) result = VoiceReplayStatus::kOutputError;
        if (!ReplayCurrentLocked(generation)) result = VoiceReplayStatus::kCancelled;
        replay_.status = result;
    }
    FinishInteraction(VoiceAssistantPhase::kIdle, "Ready", generation);
}

VoiceReplayStatus VoiceAssistantService::ReplayDiagnosticFrames(uint32_t generation, VoiceReplayMode mode) {
    using Schedule = VoiceReplaySchedule;
    constexpr size_t kMaxPacket = 1000;
    constexpr uint32_t kRate = VoiceAssistantAudioCodec::kPlaybackSampleRate;
    constexpr uint32_t kSamples = kRate * Schedule::kFrameMs / 1000;
    std::unique_ptr<uint8_t, decltype(&heap_caps_free)> packets(
        static_cast<uint8_t*>(heap_caps_malloc(Schedule::kFrames * kMaxPacket,
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
        heap_caps_free);
    if (!packets) return VoiceReplayStatus::kNoMemory;
    std::array<uint16_t, Schedule::kFrames> sizes;
    {
        VoiceAssistantAudioCodec encoder;
        std::vector<int16_t> tone(kSamples);
        for (uint32_t i = 0; i < kSamples; ++i) {
            tone[i] = static_cast<int16_t>(1400.0F * std::sin(6.2831853F * 400.0F * i / kRate));
        }
        for (uint32_t i = 0; i < Schedule::kFrames; ++i) {
            {
                SemaphoreLock lock(mutex_);
                if (!ReplayCurrentLocked(generation)) return VoiceReplayStatus::kCancelled;
            }
            VoicePcmFrame frame;
            frame.config.frame_duration_ms = Schedule::kFrameMs;
            frame.samples = tone;
            VoiceAudioPacket packet;
            if (!encoder.Encode(std::move(frame), packet) || packet.payload.size() > kMaxPacket) {
                return VoiceReplayStatus::kEncodeError;
            }
            sizes[i] = static_cast<uint16_t>(packet.payload.size());
            std::memcpy(packets.get() + i * kMaxPacket, packet.payload.data(), sizes[i]);
        }
    }

    // Keep the receive deque local: its burst-sized allocation must not outlive the test.
    VoiceInboundEventQueue rx;
    std::array<int64_t, Schedule::kFrames> received_us;
    const int64_t start_us = esp_timer_get_time();
    uint32_t next = 0;
    while (next < Schedule::kFrames || !rx.empty()) {
        {
            SemaphoreLock lock(mutex_);
            if (!ReplayCurrentLocked(generation)) return VoiceReplayStatus::kCancelled;
            if (playback_.failed()) return VoiceReplayStatus::kOutputError;
        }
        const int64_t now_us = esp_timer_get_time();
        const uint32_t first = next;
        const size_t pending = rx.size();
        while (next < Schedule::kFrames &&
               Schedule::ArrivalMs(mode, next) * 1000 <= now_us - start_us) {
            VoiceInboundEvent event;
            event.type = VoiceInboundEventType::kAudio;
            event.audio_sequence = next;
            event.audio.sample_rate = kRate;
            event.audio.frame_duration_ms = Schedule::kFrameMs;
            const auto* data = packets.get() + next * kMaxPacket;
            event.audio.payload.assign(data, data + sizes[next]);
            received_us[next] = now_us;
            rx.Admit(std::move(event));
            ++next;
        }
        if (first != next) {
            SemaphoreLock lock(mutex_);
            if (!ReplayCurrentLocked(generation)) return VoiceReplayStatus::kCancelled;
            replay_.submitted = next;
            replay_.rx_drops += static_cast<uint32_t>(pending + (next - first) - rx.size());
            startup_.Mark(VoiceStartupMilestones::kFirstAudioRx, now_us);
        }
        VoiceInboundEvent event;
        if (!rx.Pop(event)) {
            vTaskDelay(1);
            continue;
        }
        {
            SemaphoreLock lock(mutex_);
            VoiceReplayStats::Peak(replay_.rx_queue_age_max_us,
                                   esp_timer_get_time() - received_us[event.audio_sequence]);
        }
        if (!DecodeAndQueue(std::move(event))) return VoiceReplayStatus::kDecodeError;
    }
    return VoiceReplayStatus::kComplete;
}
#endif

void VoiceAssistantService::IoTask() {
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const auto mode = replay_active_ ? replay_.mode : VoiceReplayMode::kNone;
    const uint32_t generation = startup_.generation;
    xSemaphoreGive(mutex_);
    if (mode != VoiceReplayMode::kNone) RunPlaybackDiagnostic(generation, mode);
#endif
    bool first_audio_frame_logged = false;
    int64_t refill_deadline_us = 0;
    while (true) {
        VoiceInboundEvent event;
        bool has_event = false;
        bool should_interrupt = false;
        bool should_check_reconnect = false;
        bool follow_up_timed_out = false;
        bool speaking_stalled = false;
        bool reply_overdue = false;
        bool should_rearm_follow_up = false;
        bool end_for_announce = false;
        uint32_t completed_turns = 0;
        uint32_t reconnect_interaction_generation = 0;
        int64_t reconnect_now_ms = 0;
        bool playback_failed = false;
        xSemaphoreTake(mutex_, portMAX_DELAY);
        const bool running = io_running_;
        // Leave a burst in the bounded compressed FIFO while DMA makes room
        // for another decoded frame. The uplink and interrupts must keep running.
        bool defer_audio = false;
        if (running && transport_active_ && !interrupt_pending_ && !interrupt_processing_ &&
            !speaking_interrupted_ &&
            phase_ == VoiceAssistantPhase::kSpeaking &&
            playback_.queued_frames() >= kMaxQueuedPlaybackFrames && inbound_events_.CanDeferAudio()) {
            const int64_t now_us = esp_timer_get_time();
            if (!refill_deadline_us) refill_deadline_us = now_us + kPlaybackRefillGraceUs;
            defer_audio = now_us < refill_deadline_us;
        } else {
            refill_deadline_us = 0;
        }
        if (running && playback_.TakeFailure()) {
            playback_failed = true;
        } else if (running && transport_active_ && interrupt_pending_) {
            interrupt_pending_ = false;
            interrupt_processing_ = true;
            should_interrupt = true;
        } else if (running && transport_active_ && !defer_audio && inbound_events_.Pop(event)) {
            has_event = true;
        } else if (running && transport_active_) {
            const int64_t now_ms = esp_timer_get_time() / 1000;
            follow_up_timed_out = conversation_policy_.IsFollowUpTimedOut(now_ms);
            speaking_stalled = !follow_up_timed_out && conversation_policy_.IsSpeakingStalled(now_ms);
            reply_overdue = !follow_up_timed_out && !speaking_stalled &&
                            conversation_policy_.IsReplyOverdue(now_ms);
            completed_turns = conversation_policy_.completed_turns();
            should_rearm_follow_up = !follow_up_timed_out &&
                                     follow_up_rearm_pending_ &&
                                     esp_timer_get_time() >= follow_up_rearm_not_before_us_;
            // 点歌等待推送：本轮回复说完就收尾，不再等追问，让音乐尽快接上。
            end_for_announce = deferred_announce_.seq != 0 && !announce_ &&
                               (should_rearm_follow_up ||
                                conversation_policy_.waiting_for_follow_up());
        } else if (running && !transport_active_ && reconnect_pending_) {
            reconnect_interaction_generation = interaction_generation_;
            reconnect_now_ms = esp_timer_get_time() / 1000;
            should_check_reconnect = true;
        }
        xSemaphoreGive(mutex_);

        if (!running) {
            break;
        }
        if (playback_failed) {
            MarkError("Assistant audio playback failed");
            continue;
        }
        if (should_interrupt) {
            ProcessInterrupt();
            continue;
        }
        if (has_event) {
            ProcessInbound(std::move(event));
            // A continuous downlink must not starve the microphone uplink.
            SendNextAudioFrame();
            continue;
        }
        if (should_check_reconnect) {
            if (reconnect_coordinator_.RetryDue(
                    reconnect_interaction_generation, reconnect_now_ms)) {
                ProcessReconnect(reconnect_interaction_generation);
            } else {
                vTaskDelay(kIoIdleDelay);
            }
            continue;
        }
        if (follow_up_timed_out) {
            ESP_LOGI(TAG,
                     "Follow-up window timed out after %u completed turn(s)",
                     static_cast<unsigned>(completed_turns));
            StopInteraction();
            continue;
        }
        if (speaking_stalled) {
            // 服务器发了 output.start 却不再发音频或 output.stop：不等它，结束会话并恢复唤醒。
            ESP_LOGW(TAG, "Reply stalled: no audio for %lld ms after output.start; ending session",
                     static_cast<long long>(VoiceConversationPolicy::speaking_stall_timeout_ms()));
            StopInteraction();
            continue;
        }
        if (reply_overdue) {
            // 契约 §6.1：服务端 120 s 内必须给出 output.start、error 或 session.end。
            // 设备多等 10 s 仍没有，就当服务端丢了这一轮，结束会话并恢复唤醒。
            ESP_LOGW(TAG, "Accepted turn got no output.start within %lld ms; ending session",
                     static_cast<long long>(VoiceConversationPolicy::accepted_reply_timeout_ms()));
            StopInteraction();
            continue;
        }
        if (end_for_announce) {
            ESP_LOGI(TAG, "Ending interaction for deferred announce");
            StopInteraction();
            continue;
        }
        if (should_rearm_follow_up) {
            BeginFollowUpTurn();
            continue;
        }
        if (!SendNextAudioFrame()) {
            vTaskDelay(kIoIdleDelay);
        } else if (!first_audio_frame_logged) {
            first_audio_frame_logged = true;
            ESP_LOGI(TAG,
                     "Assistant I/O first audio frame sent: stack_min_free=%u bytes",
                     static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr) *
                                           sizeof(StackType_t)));
        }
    }

    const unsigned stack_min_free = static_cast<unsigned>(
        uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t));
    ESP_LOGI(TAG,
             "Assistant I/O task stopping: stack_min_free=%u bytes",
             stack_min_free);
    xSemaphoreTake(mutex_, portMAX_DELAY);
    io_task_ = nullptr;
    InteractionCompletion completion{};
    if (stopping_ && cleanup_resources_released_) {
        completion = CompleteInteractionCleanupLocked(cleanup_generation_);
    }
    xSemaphoreGive(mutex_);
    DispatchCompletion(completion);
}

void VoiceAssistantService::HandleInbound(VoiceInboundEvent&& event) {
    if (mutex_ == nullptr) {
        return;
    }
    // A failed deque block allocation throws out of Admit; the guard still gives the lock back.
    SemaphoreLock lock(mutex_);
    const bool active = io_running_ && transport_generation_ != 0 &&
                        event.transport_generation == transport_generation_;
    if (active) {
        const bool first_audio = event.type == VoiceInboundEventType::kAudio &&
            startup_.ms[VoiceStartupMilestones::kFirstAudioRx] == VoiceStartupMilestones::kMissing;
        if (inbound_events_.Admit(std::move(event)) && first_audio) {
            startup_.Mark(VoiceStartupMilestones::kFirstAudioRx, esp_timer_get_time());
        }
    }
}

bool VoiceAssistantService::DecodeAndQueue(VoiceInboundEvent&& event) {
    const int frame_duration_ms = event.audio.frame_duration_ms;
    std::vector<int16_t> pcm;
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    // Only local packets have no transport generation.
    const int64_t started_us = !event.transport_generation ? esp_timer_get_time() : 0;
#endif
    if (audio_codec_ == nullptr || !audio_codec_->Decode(std::move(event.audio), pcm)) {
        return false;
    }
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    const int64_t decode_us = !event.transport_generation ? esp_timer_get_time() - started_us : 0;
#endif
    ++playback_.stats.audio_events;
    ++playback_.stats.decoded_frames;
    playback_.stats.decoded_pcm_bytes += pcm.size() * sizeof(int16_t);
    playback_.stats.level.Add(pcm.data(), pcm.size());
    VoicePlaybackQueue::Frame frame;
    frame.sample_rate = static_cast<uint32_t>(VoiceAssistantAudioCodec::kPlaybackSampleRate);
    frame.frame_duration_ms = frame_duration_ms;
    frame.playback_epoch = event.playback_epoch;
    frame.audio_seq = event.audio_sequence;
    frame.pcm = std::move(pcm);
    bool queued = false;
    bool dropped = false;
    {
        SemaphoreLock lock(mutex_);
        if (!stopping_ && playback_.running() && !speaking_interrupted_ && !interrupt_pending_ &&
            !interrupt_processing_ && event.transport_generation == transport_generation_) {
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
            if (replay_active_) {
                VoiceReplayStats::Peak(replay_.decode_max_us, decode_us);
                replay_.OnRefill(esp_timer_get_time(), playback_.deadline_us(), playback_.Idle());
            }
#endif
            queued = playback_.Enqueue(std::move(frame));
            dropped = !queued;
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
            if (replay_active_ && !queued) ++replay_.playback_drops;
#endif
        }
        if (queued && playback_task_ != nullptr) xTaskNotifyGive(playback_task_);
    }
    if (dropped) ESP_LOGW(TAG, "Playback queue full; dropped a TTS frame");
    return true;
}

void VoiceAssistantService::ProcessInbound(VoiceInboundEvent&& event) {
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool current = !stopping_ && io_running_ && transport_active_ &&
                         transport_generation_ != 0 &&
                         event.transport_generation == transport_generation_;
    xSemaphoreGive(mutex_);
    if (!current) {
        return;
    }
    if (event.type == VoiceInboundEventType::kSpeakingStarted ||
        event.type == VoiceInboundEventType::kSpeakingStopped ||
        event.type == VoiceInboundEventType::kAudio) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        if (stopping_ || !io_running_ || event.transport_generation != transport_generation_) {
            xSemaphoreGive(mutex_);
            return;
        }
        const uint32_t previous_epoch = playback_epoch_policy_.current_epoch();
        bool accepted = false;
        if (event.type == VoiceInboundEventType::kSpeakingStarted) {
            accepted = playback_epoch_policy_.AcceptStart(event.playback_epoch);
        } else if (event.type == VoiceInboundEventType::kSpeakingStopped) {
            accepted = playback_epoch_policy_.AcceptStop(event.playback_epoch);
        } else {
            accepted = playback_epoch_policy_.AcceptAudioOrStop(event.playback_epoch);
        }
        if (accepted && previous_epoch != playback_epoch_policy_.current_epoch()) {
            barge_in_policy_.StopPlayback();
            playback_vad_started_ = false;
            ResetPlaybackDuckStateLocked();
            recorder_.SetPlaybackActive(false);
        }
        xSemaphoreGive(mutex_);
        if (!accepted) {
            ESP_LOGD(TAG, "Discarding stale TTS event: epoch=%" PRIu32,
                     event.playback_epoch);
            return;
        }
    }
    switch (event.type) {
        case VoiceInboundEventType::kSpeakingStarted:
            xSemaphoreTake(mutex_, portMAX_DELAY);
            if (stopping_ || !io_running_ || event.transport_generation != transport_generation_) {
                xSemaphoreGive(mutex_);
                break;
            }
            conversation_policy_.OnSpeakingStarted(esp_timer_get_time() / 1000);
            display_.BeginReply(playback_epoch_policy_.current_epoch(), std::move(event.payload));
            playback_.BeginReply();
            ResetPlaybackDuckStateLocked();
            // A queued reply supersedes the previous stop's delayed listen rearm.
            follow_up_rearm_pending_ = false;
            follow_up_rearm_not_before_us_ = 0;
            speaking_interrupted_ = false;
            interrupt_was_draining_tail_ = false;
            barge_in_listening_vad_fallback_ = false;
            xSemaphoreGive(mutex_);
            StopRecorderForPlayback();
            MarkSpeaking("Speaking");
            break;
        case VoiceInboundEventType::kAudio: {
            xSemaphoreTake(mutex_, portMAX_DELAY);
            const bool discard = stopping_ || !io_running_ ||
                                 speaking_interrupted_ || phase_ != VoiceAssistantPhase::kSpeaking;
            if (!discard) {
                conversation_policy_.OnSpeakingStarted();
                conversation_policy_.OnSpeakingAudio(esp_timer_get_time() / 1000);
            }
            xSemaphoreGive(mutex_);
            if (discard) {
                ESP_LOGD(TAG, "Discarding stale TTS audio after interruption");
                break;
            }
            StopRecorderForPlayback();
            MarkSpeaking("Speaking");
            if (!DecodeAndQueue(std::move(event))) {
                MarkError("Failed to decode assistant audio");
            }
            break;
        }
        case VoiceInboundEventType::kSpeakingStopped: {
            const int64_t now_us = esp_timer_get_time();
            VoiceConversationAction action = VoiceConversationAction::kIgnore;
            VoiceBargeInPolicy::Stats barge_in_stats{};
            uint32_t audio_events = 0;
            uint32_t decoded_frames = 0;
            uint64_t decoded_pcm_bytes = 0;
            uint32_t write_failures = 0;
            double peak_dbfs = 0.0;
            double rms_dbfs = 0.0;
            bool can_play = false;
            xSemaphoreTake(mutex_, portMAX_DELAY);
            audio_events = playback_.stats.audio_events;
            decoded_frames = playback_.stats.decoded_frames;
            decoded_pcm_bytes = playback_.stats.decoded_pcm_bytes;
            write_failures = playback_.stats.write_failures;
            peak_dbfs = static_cast<double>(playback_.stats.level.PeakDbfs());
            rms_dbfs = static_cast<double>(playback_.stats.level.RmsDbfs());
            barge_in_stats = barge_in_policy_.stats();
            action = conversation_policy_.OnSpeakingStopped(now_us / 1000);
            can_play = action != VoiceConversationAction::kIgnore &&
                       !stopping_ && io_running_ && transport_active_ &&
                       event.transport_generation == transport_generation_ &&
                       phase_ == VoiceAssistantPhase::kSpeaking &&
                       !speaking_interrupted_;
            const bool tail_active = playback_.TailActive(now_us);
            if (!can_play || !tail_active) {
                barge_in_policy_.StopPlayback();
                playback_vad_started_ = false;
                ResetPlaybackDuckStateLocked();
                recorder_.SetPlaybackActive(false);
            }
            if (can_play) {
                playback_.MarkEndPending();
                if (playback_task_ != nullptr) xTaskNotifyGive(playback_task_);
            }
            xSemaphoreGive(mutex_);
            if (can_play) {
                ESP_LOGI(TAG, "Realtime voice output.stop: epoch=%" PRIu32 " reason=%s",
                         event.playback_epoch, VoiceOutputStopLabel(event.payload));
            }
            ESP_LOGI(TAG, "Playback audio stats: packets=%" PRIu32
                     " decoded_frames=%" PRIu32 " pcm_bytes=%" PRIu64
                     " write_failures=%" PRIu32 " pcm_peak_dbfs=%.1f pcm_rms_dbfs=%.1f"
                     " volume=%d",
                     audio_events, decoded_frames, decoded_pcm_bytes, write_failures,
                     peak_dbfs, rms_dbfs, audio_output_.volume());
            ESP_LOGI(TAG, "Barge-in gate stats: vad_speech_ms=%" PRIu32
                     " quiet_rejected_ms=%" PRIu32 " echo_rejected_ms=%" PRIu32,
                     barge_in_stats.vad_speech_ms, barge_in_stats.quiet_rejected_ms,
                     barge_in_stats.echo_rejected_ms);
            if (!can_play) {
                break;
            }
            // The playback task plays out the queued tail, closes the output and re-arms
            // the next turn, while barge-in remains open until the speaker actually drains.
            if (audio_codec_ != nullptr) {
                audio_codec_->ResetDecoder();
            }
            break;
        }
        case VoiceInboundEventType::kSessionFinished:
            WaitForPlaybackIdle();
            DrainPlayback();
            FinishInteraction(VoiceAssistantPhase::kIdle, "Ready");
            break;
        case VoiceInboundEventType::kTurnAccepted: {
            // 契约 §6.1：服务端已决定回答。停掉追问窗口，开始 130 s 的回复时限。
            // 播报会话没有用户轮次；回复正在播放时同样丢弃（不算错误）。
            xSemaphoreTake(mutex_, portMAX_DELAY);
            const bool accepted = !stopping_ && io_running_ && !announce_ &&
                                  event.transport_generation == transport_generation_ &&
                                  conversation_policy_.OnTurnAccepted(esp_timer_get_time() / 1000);
            if (accepted) {
                display_.AcceptTurn();
                barge_in_listening_vad_fallback_ = false;
            }
            xSemaphoreGive(mutex_);
            if (!accepted) {
                ESP_LOGD(TAG, "Dropping turn.accepted outside a user turn");
            }
            break;
        }
        case VoiceInboundEventType::kTurnProgress: {
            // 契约 §6.1：只供屏幕显示，不顺延 130 s 回复时限。设备已放弃或已开始播放的轮次直接丢弃。
            xSemaphoreTake(mutex_, portMAX_DELAY);
            const bool accepted = !stopping_ && io_running_ && !announce_ &&
                                  event.transport_generation == transport_generation_ &&
                                  conversation_policy_.waiting_for_reply();
            if (accepted) {
                display_.SetTurnProgress(event.turn_stage, std::move(event.payload));
            }
            xSemaphoreGive(mutex_);
            if (!accepted) {
                ESP_LOGD(TAG, "Dropping turn.progress outside an accepted turn");
            }
            break;
        }
        case VoiceInboundEventType::kCaption: {
            // 契约 §6.2：只排队，不显示；播放任务把对应帧真正写进扬声器时才切换字幕。
            xSemaphoreTake(mutex_, portMAX_DELAY);
            if (!stopping_ && io_running_ && !speaking_interrupted_ &&
                event.transport_generation == transport_generation_ &&
                event.playback_epoch == playback_epoch_policy_.current_epoch()) {
                display_.AddCaption(event.playback_epoch, event.caption_first_audio_seq,
                                    event.caption_last_audio_seq, std::move(event.payload));
            }
            xSemaphoreGive(mutex_);
            break;
        }
        case VoiceInboundEventType::kMcp:
            // 设备侧不再提供 MCP 工具：会话宣告 features.mcp=false，服务端发来的 MCP 消息直接丢弃。
            break;
        case VoiceInboundEventType::kError:
            if (event.failure.kind == VoiceTransportFailureKind::kNone) {
                event.failure.kind = VoiceTransportFailureKind::kProtocol;
                event.failure.code = "transport_error";
                event.failure.message = event.payload.empty()
                    ? "Voice transport failed"
                    : event.payload;
                event.failure.transport_generation = event.transport_generation;
            }
            HandleTransportFailure(std::move(event.failure));
            break;
    }
}

void VoiceAssistantService::HandleTransportFailure(VoiceTransportFailure failure) {
    if (mutex_ == nullptr) {
        return;
    }

    uint32_t interaction_generation = 0;
    uint32_t transport_generation = 0;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool current = initialized_ && !deinitializing_ && !stopping_ && io_running_ &&
                         transport_active_ && transport_generation_ != 0;
    if (current) {
        interaction_generation = interaction_generation_;
        transport_generation = transport_generation_;
    }
    xSemaphoreGive(mutex_);
    if (!current) {
        return;
    }

    if (failure.transport_generation == 0) {
        failure.transport_generation = transport_generation;
    }
    if (failure.transport_generation != transport_generation) {
        return;
    }
    if (failure.kind == VoiceTransportFailureKind::kNone) {
        failure.kind = VoiceTransportFailureKind::kProtocol;
        failure.code = "transport_error";
        failure.retryable = false;
    }
    if (failure.code.empty()) {
        failure.code = "transport_error";
    }
    if (failure.message.empty()) {
        failure.message = "Voice transport failed";
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool announce = announce_;
    xSemaphoreGive(mutex_);
    if (announce) {
        // 重连会打开普通会话；播报没送达由服务端留到下次会话。
        FinishTransportFailure(failure, interaction_generation);
        return;
    }

    const VoiceAssistantReconnectResult result = reconnect_coordinator_.HandleFailure(
        interaction_generation, failure, esp_timer_get_time() / 1000);
    if (result.outcome == VoiceAssistantReconnectOutcome::kIgnored) {
        return;
    }
    if (result.outcome == VoiceAssistantReconnectOutcome::kWaiting) {
        bool accepted = false;
        xSemaphoreTake(mutex_, portMAX_DELAY);
        if (initialized_ && !deinitializing_ && !stopping_ && io_running_ &&
            interaction_generation_ == interaction_generation &&
            transport_generation_ == transport_generation && transport_active_) {
            transport_active_ = false;
            transport_generation_ = 0;
            reconnect_pending_ = true;
            inbound_events_.Clear();
            interrupt_pending_ = false;
            interrupt_processing_ = false;
            interrupt_manual_ = false;
            interrupt_was_draining_tail_ = false;
            playback_interrupt_close_pending_ = false;
            interrupt_onset_ms_ = 0;
            speaking_interrupted_ = false;
            playback_.ClearDeadline();
            playback_epoch_policy_.Reset();
            playback_vad_started_ = false;
            ResetPlaybackDuckStateLocked();
            recorder_.SetPlaybackActive(false);
            barge_in_listening_vad_fallback_ = false;
            last_listening_speech_ = {};
            barge_in_policy_.Reset();
            vad_end_policy_.Reset();
            vad_end_sequence_ = 0;
            vad_end_epoch_ = 0;
            follow_up_rearm_pending_ = false;
            follow_up_rearm_not_before_us_ = 0;
            conversation_policy_.Reset();
            SetPhaseLocked(VoiceAssistantPhase::kConnecting, "Reconnecting");
            ClearPlaybackLocked();
            PublishObservationLocked();
            accepted = true;
        }
        xSemaphoreGive(mutex_);
        if (!accepted) {
            return;
        }

        WaitForPlaybackIdle();
        audio_output_.CloseForOwner(kFocusOwner);
        if (audio_codec_ != nullptr) {
            audio_codec_->ResetDecoder();
        }
        transport_.CloseAudioChannel();
        transport_.WaitForAudioChannelClosed();
        DiscardPendingRecorderFrames();
        ESP_LOGW(TAG, "Voice transport failed: kind=%d retry=%u delay_ms=%u",
                 static_cast<int>(failure.kind), static_cast<unsigned>(result.attempt),
                 static_cast<unsigned>(result.delay_ms));
        return;
    }

    if (result.outcome == VoiceAssistantReconnectOutcome::kCancelled) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        const bool stopping = stopping_ || !io_running_ ||
                              interaction_generation_ != interaction_generation;
        xSemaphoreGive(mutex_);
        if (stopping) {
            return;
        }
    }
    FinishTransportFailure(result.failure.kind == VoiceTransportFailureKind::kNone
                               ? transport_.last_failure() : result.failure, interaction_generation);
}

void VoiceAssistantService::ProcessReconnect(uint32_t interaction_generation) {
    if (mutex_ == nullptr) {
        return;
    }

    std::string wake_word;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool current = initialized_ && !deinitializing_ && !stopping_ && io_running_ &&
                         !transport_active_ && reconnect_pending_ &&
                         interaction_generation_ == interaction_generation;
    if (current) {
        wake_word = last_wake_word_;
    }
    xSemaphoreGive(mutex_);
    if (!current) {
        return;
    }

    DiscardPendingRecorderFrames();
    const VoiceAssistantReconnectResult result = reconnect_coordinator_.Attempt(
        interaction_generation, esp_timer_get_time() / 1000, transport_, wake_word,
        [this, interaction_generation]() {
            return IsInteractionCurrent(interaction_generation);
        }, []() {
            return esp_timer_get_time() / 1000;
        }, [this, interaction_generation](uint32_t opened_transport_generation) {
            xSemaphoreTake(mutex_, portMAX_DELAY);
            bool accepted = initialized_ && !deinitializing_ && !stopping_ &&
                                  io_running_ && !transport_active_ && reconnect_pending_ &&
                                  transport_generation_ == 0 &&
                                  interaction_generation_ == interaction_generation;
            if (accepted) {
                transport_generation_ = opened_transport_generation;
            }
            xSemaphoreGive(mutex_);
            return accepted;
        }, StartupObserver(interaction_generation));

    if (result.outcome == VoiceAssistantReconnectOutcome::kReconnected) {
        DiscardPendingRecorderFrames();
        bool committed = false;
        xSemaphoreTake(mutex_, portMAX_DELAY);
        if (initialized_ && !deinitializing_ && !stopping_ && io_running_ &&
            !transport_active_ && reconnect_pending_ &&
            interaction_generation_ == interaction_generation &&
            transport_generation_ == result.transport_generation &&
            result.transport_generation != 0) {
            transport_generation_ = result.transport_generation;
            transport_active_ = true;
            reconnect_pending_ = false;
            SetPhaseLocked(VoiceAssistantPhase::kListening, "Reconnected");
            PublishObservationLocked();
            committed = true;
        }
        xSemaphoreGive(mutex_);
        if (!committed) {
            transport_.CloseAudioChannel();
            transport_.WaitForAudioChannelClosed();
        }
        return;
    }

    if (result.outcome == VoiceAssistantReconnectOutcome::kWaiting) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        if (!stopping_ && io_running_ && reconnect_pending_ &&
            interaction_generation_ == interaction_generation) {
            transport_generation_ = 0;
            inbound_events_.Clear();
            SetPhaseLocked(VoiceAssistantPhase::kConnecting, "Reconnecting");
        }
        xSemaphoreGive(mutex_);
        return;
    }
    if (result.outcome == VoiceAssistantReconnectOutcome::kIgnored) {
        return;
    }

    if (result.outcome == VoiceAssistantReconnectOutcome::kCancelled) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        const bool stopping = stopping_ || !io_running_ ||
                              interaction_generation_ != interaction_generation;
        xSemaphoreGive(mutex_);
        if (stopping) {
            return;
        }
    }
    FinishTransportFailure(result.failure.kind == VoiceTransportFailureKind::kNone
                               ? transport_.last_failure() : result.failure, interaction_generation);
}

void VoiceAssistantService::QueueTransportFailure(VoiceTransportFailure failure) {
    if (mutex_ == nullptr) {
        return;
    }

    uint32_t transport_generation = 0;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool current = initialized_ && !deinitializing_ && !stopping_ && io_running_ &&
                         transport_active_ && transport_generation_ != 0;
    if (current) {
        transport_generation = transport_generation_;
    }
    xSemaphoreGive(mutex_);
    if (!current) {
        return;
    }

    if (failure.transport_generation == 0) {
        failure.transport_generation = transport_generation;
    }
    if (failure.transport_generation != transport_generation) {
        return;
    }
    if (failure.kind == VoiceTransportFailureKind::kNone) {
        failure.kind = VoiceTransportFailureKind::kProtocol;
        failure.code = "transport_error";
        failure.retryable = false;
    }
    if (failure.code.empty()) {
        failure.code = "transport_error";
    }
    if (failure.message.empty()) {
        failure.message = "Voice transport failed";
    }

    VoiceInboundEvent event;
    event.type = VoiceInboundEventType::kError;
    event.transport_generation = transport_generation;
    event.payload = failure.message;
    event.failure = std::move(failure);
    HandleInbound(std::move(event));
}

bool VoiceAssistantService::BeginFollowUpTurn() {
    uint32_t interaction_generation = 0;
    uint32_t transport_generation = 0;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool current = initialized_ && !deinitializing_ && !stopping_ &&
                         io_running_ && transport_active_ &&
                         phase_ == VoiceAssistantPhase::kSpeaking &&
                         follow_up_rearm_pending_ &&
                         // turn.accepted 可能在上一段回复排空前到达：它停掉了追问窗口，
                         // 但麦克风仍要重新打开，让用户能继续说。
                         (conversation_policy_.waiting_for_follow_up() ||
                          conversation_policy_.waiting_for_reply()) &&
                         !inbound_events_.HasTerminal();
    if (current) {
        interaction_generation = interaction_generation_;
        transport_generation = transport_generation_;
        follow_up_rearm_pending_ = false;
        follow_up_rearm_not_before_us_ = 0;
    }
    xSemaphoreGive(mutex_);
    if (!current) {
        return false;
    }

    bool recorder_already_active = false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    recorder_already_active = recorder_active_;
    xSemaphoreGive(mutex_);
    VoiceRecorderConfig config;
    config.frame_duration_ms = 60;
    if (!recorder_already_active && !recorder_.Start(config)) {
        FinishInteraction(
            VoiceAssistantPhase::kError, recorder_.last_error(), interaction_generation);
        return false;
    }

    bool recorder_accepted = false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    recorder_accepted = initialized_ && !deinitializing_ && !stopping_ &&
                        io_running_ && transport_active_ &&
                        interaction_generation_ == interaction_generation &&
                        transport_generation_ == transport_generation &&
                        phase_ == VoiceAssistantPhase::kSpeaking &&
                        !inbound_events_.HasTerminal();
    if (recorder_accepted) {
        recorder_active_ = true;
        PublishObservationLocked();
    }
    xSemaphoreGive(mutex_);
    if (!recorder_accepted) {
        if (!recorder_already_active) {
            recorder_.Stop();
        }
        return false;
    }

    if (!transport_.SendStartListening(
                VoiceListeningMode::kRealtime, transport_generation)) {
        HandleTransportFailure(transport_.last_failure());
        return false;
    }

    bool listening = false;
    uint32_t completed_turns = 0;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    listening = initialized_ && !deinitializing_ && !stopping_ &&
                interaction_generation_ == interaction_generation &&
                transport_generation_ == transport_generation &&
                recorder_active_ && transport_active_;
    if (listening) {
        vad_end_policy_.Reset();
        vad_end_sequence_ = 0;
        vad_end_epoch_ = 0;
        barge_in_listening_vad_fallback_ = false;
        last_listening_speech_ = {};
        conversation_policy_.OnFollowUpStarted(
            esp_timer_get_time() / 1000);
        completed_turns = conversation_policy_.completed_turns();
        SetPhaseLocked(VoiceAssistantPhase::kListening, "Listening for follow-up");
    }
    xSemaphoreGive(mutex_);
    if (!listening) {
        return false;
    }

    ESP_LOGI(TAG,
             "Follow-up listening started: completed_turns=%u timeout_ms=%u",
             static_cast<unsigned>(completed_turns),
             static_cast<unsigned>(VoiceConversationPolicy::follow_up_timeout_ms()));
    return true;
}

bool VoiceAssistantService::SendNextAudioFrame() {
    uint32_t interaction_generation = 0;
    uint32_t transport_generation = 0;
    bool transport_active = false;
    bool recording_expected = false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    interaction_generation = interaction_generation_;
    transport_generation = transport_generation_;
    transport_active = transport_active_;
    recording_expected = initialized_ && !deinitializing_ && !stopping_ && io_running_ &&
        transport_active_ && recorder_active_ &&
        (phase_ == VoiceAssistantPhase::kListening || phase_ == VoiceAssistantPhase::kSpeaking);
    xSemaphoreGive(mutex_);
    if (!transport_active || transport_generation == 0) {
        return false;
    }

    VoicePcmFrame frame;
    if (!recorder_.PopFrame(frame)) {
        if (recording_expected && !recorder_.IsRunning()) {
            FinishInteraction(VoiceAssistantPhase::kError, "Voice capture stopped unexpectedly",
                              interaction_generation, CloudDiagnosticCode::kVoiceUnavailable,
                              transport_generation);
        }
        return false;
    }

    const bool suppress_vad_events = transport_.SuppressesDeviceVadEvents(transport_generation);
    const bool device_authoritative_vad =
        !suppress_vad_events && transport_.UsesDeviceAuthoritativeVad(transport_generation);

    xSemaphoreTake(mutex_, portMAX_DELAY);
    uint32_t onset_ms = 0;
    bool send_listen_vad_start = false;
    uint32_t listen_vad_sequence = 0;
    uint32_t listen_vad_onset_ms = 0;
    const int64_t frame_now_us = esp_timer_get_time();
    const int32_t frame_age_ms = static_cast<int32_t>(
        static_cast<uint32_t>(frame_now_us / 1000) - frame.timestamp_ms);
    const bool fresh_vad = frame.vad_valid && frame_age_ms >= -30 && frame_age_ms <= 300;
    const uint32_t pcm_power = VoiceBargeInPolicy::CalculatePcmPower(
        frame.samples.data(), frame.samples.size());
    const uint32_t min_listening_speech_power = VoiceBargeInPolicy::EffectiveSpeechPower(
        VoiceBargeInPolicy::kMinimumListeningSpeechPower, frame.adc_headroom);
    const uint32_t min_speech_power = VoiceBargeInPolicy::EffectiveSpeechPower(
        VoiceBargeInPolicy::kMinimumSpeechPower, frame.adc_headroom);
    const bool effective_vad_speech =
        frame.vad_speech && pcm_power >= min_listening_speech_power;
    if (!stopping_ && phase_ == VoiceAssistantPhase::kListening && fresh_vad) {
        if (effective_vad_speech && frame.config.frame_duration_ms > 0 &&
            frame.config.frame_duration_ms <= 120) {
            const auto duration_ms = static_cast<uint8_t>(frame.config.frame_duration_ms);
            const uint32_t delta_ms = frame.timestamp_ms - last_listening_speech_.end_ms;
            const bool consecutive = last_listening_speech_.duration_ms != 0 &&
                                     delta_ms > 0 && delta_ms <= duration_ms + 30U;
            if (consecutive) {
                // Follow-up timeout measures sustained speech activity, not single-frame noise clicks.
                conversation_policy_.OnUserSpeech(esp_timer_get_time() / 1000);
            }
            status_light_.OnUserSpeech(esp_timer_get_time());
            // A short burst spanning two packets can preempt ASR before
            // turn.accepted. Only captured audio contributes to speech time.
            // Bound the onset lookback if a long weak sound precedes speech.
            const bool above_start_floor = pcm_power >= min_speech_power;
            auto& run = last_listening_speech_;
            if (!consecutive) run = {};
            run.end_ms = frame.timestamp_ms;
            run.span_ms = consecutive
                ? static_cast<uint16_t>(std::min<uint32_t>(
                    run.span_ms + delta_ms, 2 * kHybridSpeechEvidenceMs))
                : duration_ms;
            run.duration_ms = static_cast<uint8_t>(std::min<int>(
                run.duration_ms + duration_ms, kHybridSpeechEvidenceMs));
            run.above_start_floor |= above_start_floor;
            const bool fallback_start = barge_in_listening_vad_fallback_ && !suppress_vad_events &&
                !conversation_policy_.waiting_for_reply() &&
                run.duration_ms >= kHybridSpeechEvidenceMs && run.above_start_floor;
            if (!vad_end_policy_.pending() &&
                (device_authoritative_vad ? above_start_floor : fallback_start)) {
                send_listen_vad_start = true;
                listen_vad_sequence = ++vad_sequence_;
                listen_vad_onset_ms = frame.timestamp_ms -
                    (device_authoritative_vad ? duration_ms : run.span_ms);
                vad_end_sequence_ = listen_vad_sequence;
                vad_end_epoch_ = 0;
                vad_end_policy_.Start(frame.timestamp_ms);
            }
        } else {
            last_listening_speech_ = {};
        }
    } else {
        last_listening_speech_ = {};
    }
    const bool send_vad_end = !stopping_ && !send_listen_vad_start &&
        vad_end_policy_.Observe(frame.timestamp_ms, frame.config.frame_duration_ms,
                                fresh_vad, effective_vad_speech);
    const uint32_t vad_end_sequence = vad_end_sequence_;
    const uint32_t vad_end_epoch = vad_end_epoch_;
    // Keep listening, endpoint detection and uplink audio at their original levels.
    uint32_t evidence_power = pcm_power;
    if (phase_ == VoiceAssistantPhase::kSpeaking && fresh_vad && frame.adc_headroom &&
        !frame.gain_transition && frame.config.sample_rate == 16000 && frame.config.channels == 1) {
        evidence_power = VoiceBargeInPolicy::HeadroomEvidencePower(
            frame.samples.data(), frame.samples.size(), pcm_power, frame.input_power);
    }
    const bool speaking_active = !stopping_ && phase_ == VoiceAssistantPhase::kSpeaking &&
        playback_epoch_policy_.current_epoch() != 0 &&
        !vad_end_policy_.pending() &&
        !speaking_interrupted_ && !interrupt_pending_ && !interrupt_processing_;
    playback_vad_speech_active_ = speaking_active && fresh_vad && frame.vad_speech;
    playback_vad_speech_updated_us_ = playback_vad_speech_active_
        ? frame_now_us - std::max<int32_t>(0, frame_age_ms) * 1000 : 0;
    bool confirmed_barge_in_this_frame = false;
    if (speaking_active &&
        barge_in_policy_.Observe(frame.timestamp_ms, frame.config.frame_duration_ms,
                                 fresh_vad, frame.vad_speech, evidence_power, frame.input_power,
                                 onset_ms, frame.adc_headroom, frame.gain_transition)) {
        confirmed_barge_in_this_frame = true;
        interrupt_pending_ = true;
        interrupt_manual_ = false;
        interrupt_onset_ms_ = onset_ms;
        QuiescePlaybackOnInterruptConfirmLocked();
        const auto& stats = barge_in_policy_.stats();
        ESP_LOGI(TAG, "AFE VAD confirmed: onset_ms=%" PRIu32 " frame_age_ms=%" PRId32
                     " pcm_power=%" PRIu32 " input_power=%" PRIu32 " vad_speech_ms=%" PRIu32
                     " quiet_rejected_ms=%" PRIu32 " echo_rejected_ms=%" PRIu32
                     " transition_exempted_ms=%" PRIu32 " evidence_power=%" PRIu32
                     " window_pass_ms=%" PRIu32 " window_clear_ms=%" PRIu32 " window_low_loss_ms=%" PRIu32,
                 onset_ms, frame_age_ms, pcm_power, frame.input_power, stats.vad_speech_ms,
                 stats.quiet_rejected_ms, stats.echo_rejected_ms, stats.transition_exempted_ms,
                 evidence_power, stats.window_pass_ms, stats.window_clear_ms, stats.window_low_loss_ms);
    }
    xSemaphoreGive(mutex_);

    if (send_listen_vad_start) {
        if (!transport_.SendVadStart("esp-sr", listen_vad_sequence, listen_vad_onset_ms,
                                     transport_generation, 0)) {
            HandleTransportFailure(transport_.last_failure());
            return true;
        }
        ESP_LOGI(TAG, "VAD start sent: sequence=%" PRIu32 " onset_ms=%" PRIu32,
                 listen_vad_sequence, listen_vad_onset_ms);
    }
    if (send_vad_end) {
        if (!suppress_vad_events &&
            !transport_.SendVadEnd("esp-sr", vad_end_sequence, frame.timestamp_ms,
                                   transport_generation, vad_end_epoch)) {
            HandleTransportFailure(transport_.last_failure());
            return true;
        }
        if (!suppress_vad_events) {
            ESP_LOGI(TAG, "VAD end sent: sequence=%" PRIu32 " epoch=%" PRIu32,
                     vad_end_sequence, vad_end_epoch);
        }
    }

    VoiceAudioPacket packet;
    if (audio_codec_ == nullptr || !audio_codec_->Encode(std::move(frame), packet)) {
        return true;
    }
    if (!transport_.SendAudio(packet, transport_generation)) {
        if (confirmed_barge_in_this_frame) {
            const int64_t send_return_us = esp_timer_get_time();
            xSemaphoreTake(mutex_, portMAX_DELAY);
            interrupt_timing_.send_audio_return_us = send_return_us;
            xSemaphoreGive(mutex_);
        }
        HandleTransportFailure(transport_.last_failure());
    } else if (confirmed_barge_in_this_frame) {
        const int64_t send_return_us = esp_timer_get_time();
        xSemaphoreTake(mutex_, portMAX_DELAY);
        interrupt_timing_.send_audio_return_us = send_return_us;
        xSemaphoreGive(mutex_);
    }
    return true;
}

void VoiceAssistantService::PlayWakeChime() {
    // The DAC write blocks until I2S DMA accepts the frames (about 120 ms), which overlaps
    // WebSocket setup. The recorder keeps the chime in its pre-roll, where AEC removes it
    // from the uplink. Closing afterwards lets TTS open the codec at its negotiated rate.
    static const std::vector<int16_t> chime = WakeChimePcm();
    const int64_t started_us = esp_timer_get_time();
    if (!audio_output_.OpenForOwner(kFocusOwner, kChimeSampleRate, 1, 16)) {
        ESP_LOGW(TAG, "Wake chime skipped: audio output unavailable");
        return;
    }
    const bool written = audio_output_.WriteForOwner(
        kFocusOwner, chime.data(), static_cast<int>(chime.size() * sizeof(int16_t)));
    // Closing disables I2S at once; let the frames still queued in DMA play out first.
    const int64_t chime_us =
        static_cast<int64_t>(chime.size()) * 1000000 / kChimeSampleRate +
        VoicePlaybackBuffer::kDrainMarginUs;
    const int64_t remaining_us = started_us + chime_us - esp_timer_get_time();
    if (written && remaining_us > 0) {
        vTaskDelay(pdMS_TO_TICKS((remaining_us + 999) / 1000));
    }
    audio_output_.CloseForOwner(kFocusOwner);
    if (!written) {
        ESP_LOGW(TAG, "Wake chime write failed");
        return;
    }
    ESP_LOGI(TAG, "Wake chime played: elapsed_ms=%d",
             static_cast<int>((esp_timer_get_time() - started_us) / 1000));
}

void VoiceAssistantService::StopRecorderForPlayback() {
    // Keep capture alive during TTS. Rodak's server-side binary auto-capture and
    // device-VAD gate need the uplink (including pre-roll) to detect barge-in.
}

void VoiceAssistantService::ResetPlaybackDuckStateLocked() {
    playback_duck_engaged_ = false;
    playback_duck_engaged_us_ = 0;
    playback_vad_speech_active_ = false;
    playback_vad_speech_updated_us_ = 0;
    last_written_playback_epoch_ = 0;
    last_written_epoch_valid_ = false;
    playback_duck_revocation_epoch_ = recorder_.PlaybackDuckRevocationEpoch();
    playback_duck_volume_epoch_ = audio_output_.duck_ineligible_epoch();
}

void VoiceAssistantService::RecordPlaybackFrameLocked(uint32_t frame_epoch,
                                                      int frame_duration_ms,
                                                      int64_t now_us) {
    if (frame_duration_ms <= 0 || stopping_ || !io_running_ || !transport_active_ ||
        transport_generation_ == 0 || phase_ != VoiceAssistantPhase::kSpeaking ||
        speaking_interrupted_ || interrupt_pending_ || interrupt_processing_) {
        return;
    }
    const uint32_t current_epoch = playback_epoch_policy_.current_epoch();
    if (frame_epoch != current_epoch) {
        return;
    }
    // Even if output.stop already arrived for a fast burst, start barge-in when the first
    // frame reaches the speaker; PlaybackTask closes it once the queued tail finishes draining.
    if (!playback_vad_started_) {
        barge_in_policy_.StartPlayback(static_cast<uint32_t>(now_us / 1000));
        playback_vad_started_ = true;
        ESP_LOGI(TAG, "Playback started: playback_epoch=%" PRIu32, current_epoch);
        recorder_.SetPlaybackActive(true);
    }
    last_written_playback_epoch_ = frame_epoch;
    last_written_epoch_valid_ = true;
    playback_.ExtendDeadline(frame_duration_ms, now_us);
}

void VoiceAssistantService::DrainPlayback() {
    if (mutex_ == nullptr) {
        return;
    }

    xSemaphoreTake(mutex_, portMAX_DELAY);
    const int64_t deadline_us = playback_.TakeDeadline();
    xSemaphoreGive(mutex_);

    const int64_t remaining_us =
        VoicePlaybackBuffer::RemainingDrainUs(deadline_us, esp_timer_get_time());
    if (remaining_us > 0) {
        vTaskDelay(pdMS_TO_TICKS((remaining_us + 999) / 1000));
    }
}

void VoiceAssistantService::DiscardPendingRecorderFrames() {
    VoicePcmFrame frame;
    while (recorder_.PopFrame(frame)) {
    }
}

}  // namespace rodakos
