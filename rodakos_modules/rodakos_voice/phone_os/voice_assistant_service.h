#pragma once

#include "phone_os/audio_focus_service.h"
#include "phone_os/task-retirement.h"
#include "phone_os/voice_assistant_state.h"
#include "phone_os/voice_assistant_reconnect_coordinator.h"
#include "phone_os/voice_assistant_transport.h"
#include "phone_os/voice_conversation_policy.h"
#include "phone_os/voice_barge_in_policy.h"
#include "phone_os/voice_display_state.h"
#include "phone_os/voice_features.h"
#include "phone_os/voice_inbound_event_queue.h"
#include "phone_os/voice_playback_buffer.h"
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
#include "phone_os/voice_playback_diagnostic.h"
#endif
#include "phone_os/voice_recorder_service.h"
#include "phone_os/voice_startup_milestones.h"
#include "phone_os/voice_status_light_tracker.h"

#include <atomic>
#include <cstdint>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <type_traits>

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

namespace rodakos {

class AudioOutputService;
class VoiceAssistantAudioCodec;

// One admitted voice.announce (realtime voice §8.2). Stamped once at local admission and copied
// whole through the immediate, deferred and retry paths, so no hop re-stamps its age, its order
// or the binding it was accepted under. VoiceAnnounceAdmission owns the admission policy.
struct VoiceAnnounceRecord {
    uint32_t seq = 0;
    // DeviceCloudConfig::binding_epoch of the attached MQTT configuration whose client
    // authenticated the command; 0 never matches a current binding.
    uint32_t binding_epoch = 0;
    // Local admission order; a later accepted announce supersedes an earlier one not yet started.
    uint32_t admission = 0;
    // Device monotonic clock. Only a local discard gate; it is never sent as a server deadline.
    int64_t admitted_us = 0;
};
static_assert(std::is_trivially_copyable_v<VoiceAnnounceRecord>);

// Announce commit fence. Calls commit(context) at most once, synchronously, while holding the
// lock that serializes binding invalidation, and only while the announce's binding is still the
// live eligible one; returns whether it ran. That lock is ordered before the Assistant lock.
using VoiceAnnounceCommitFence = std::function<bool(void (*commit)(void*), void* context)>;

enum class VoiceAnnounceDeferResult {
    kUnavailable,
    kDeferred,
    // Idle now: nothing was stored and the caller queues the record itself.
    kIdle,
};

struct VoiceInterruptTimingSnapshot {
    uint32_t generation = 0;
    uint32_t playback_epoch = 0;
    bool manual = false;
    bool was_draining_tail = false;
    bool closed_by_playback_task = false;
    int64_t interrupt_confirm_us = 0;
    int64_t playback_quiesced_us = 0;
    int64_t send_audio_return_us = 0;
    int64_t interrupt_process_enter_us = 0;
    int64_t last_write_return_us = 0;
    int64_t output_close_begin_us = 0;
    int64_t output_close_return_us = 0;
    int64_t vad_start_begin_us = 0;
    int64_t vad_start_return_us = 0;
    int64_t abort_begin_us = 0;
    int64_t abort_return_us = 0;
};
static_assert(std::is_trivially_copyable_v<VoiceInterruptTimingSnapshot>);

class VoiceAssistantService final : public VoiceTurnProgressProvider {
public:
    VoiceAssistantService(AudioFocusService& audio_focus,
                          VoiceAssistantTransport& transport,
                          VoiceRecorderService& recorder,
                          AudioOutputService& audio_output);
    ~VoiceAssistantService();

    bool Init();
    void Deinit();
    // Configure once before the first interaction. Runs on the starting task after the
    // recorder starts and before the transport opens, so memory-heavy sessions can stop.
    void SetBeforeTransportCallback(std::function<void()> callback) {
        before_transport_callback_ = std::move(callback);
    }

    bool StartInteraction(VoiceAssistantTrigger trigger = VoiceAssistantTrigger::kManual,
                          const std::string& wake_word = "",
                          std::function<bool()> can_start = {},
                          uint32_t* started_generation = nullptr);
    void StopInteraction();
    void StopInteractionIfCurrent(uint32_t generation);
    // 服务端发起播报（rodak-realtime-voice §8.2）：只放音会话，不开麦、不发 input.start，
    // 服务端说完发 session.end 即结束。空闲才接受；会阻塞到会话建立，勿在 MQTT 线程调用。
    // claim_deadline_us（设备单调时钟）在占用、提交时复核；can_open 在占用前、凭据准备内外、
    // 申请音频焦点与建连前复核（不在服务锁内调用）。最终提交在 commit_fence 持有的绑定锁内只
    // 尝试本服务锁、不等待；争用时放开两把锁在本任务上重试，直到原截止时间。提交之后都不再检查。
    // 没有 commit_fence 时以 can_open 代替（不与绑定失效原子）。
    bool StartAnnounce(uint32_t announce_seq, int64_t claim_deadline_us = 0,
                       std::function<bool()> can_open = {},
                       VoiceAnnounceCommitFence commit_fence = {});
    // 空闲、可以马上开一个播报会话（只是快照，StartAnnounce 仍会复核）。
    bool IsIdleForAnnounce();
    // 当前交互是服务端发起的只放音播报（快照）。唤醒回调只读这一位，不复制完整状态。
    bool IsAnnouncing();
    // 一次加锁内判断：空闲则返回 kIdle、不保存；正在对话（例如语音点歌后还在播"正在播放"）
    // 则把整条记录留到这轮交互结束再交出，同一时间只留最新一条。
    VoiceAnnounceDeferResult DeferAnnounceUnlessIdle(const VoiceAnnounceRecord& record);
    // 交互清理完成后、在释放服务锁之后由完成清理的任务调用：只能登记与唤醒，不得联网、
    // 阻塞或回调本服务。Init 之前设置一次，之后不再修改。
    void SetDeferredAnnounceCallback(std::function<void(const VoiceAnnounceRecord&)> callback) {
        deferred_announce_callback_ = std::move(callback);
    }

    // Queue confirmed user speech for the I/O task; true means accepted, not sent.
    bool InterruptSpeaking();

    void MarkConnecting(const char* message = nullptr);
    void MarkListening(const char* message = nullptr);
    void MarkSpeaking(const char* message = nullptr);
    void MarkError(const std::string& message);

    // Observation only; commands still validate their current state under the service lock.
    VoiceAssistantPhase GetPhaseSnapshot();
    VoiceAssistantState GetState();
    VoiceStartupMilestones GetStartupMilestones();
    VoiceInterruptTimingSnapshot GetLastInterruptTimingSnapshot();
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    // A supplied handler receives one result, including synchronous refusals.
    VoiceReplayStatus StartPlaybackDiagnostic(VoiceReplayMode mode,
                                              VoiceReplayResultHandler handler = nullptr);
    bool RequestPlaybackDiagnosticStop();
    VoiceReplayStats GetPlaybackDiagnostic();
#endif
    // Read by the status light about 30 times a second; copies no strings.
    VoiceStatusLightSnapshot GetStatusLightSnapshot();
    // Read by the Shell voice overlay when GetVoiceDisplayRevision changes. Stage and label are
    // empty outside an accepted turn; caption is the sentence the speaker is playing now.
    VoiceTurnProgressSnapshot GetTurnProgressSnapshot() override;
    uint32_t GetVoiceDisplayRevision() override;

    // Without kUnsettled, the resource bits equal GetState's focus_active, transport_active and
    // recorder_active and stopping is false. kUnsettled covers recorder Init, Deinit, an
    // admitted wake or announce start, a pending reconnect and cleanup until its final phase;
    // the resource bits then show only the flags committed so far. An observation is a
    // snapshot only: it proves no assistant task retirement, reserves nothing against a later
    // start, and the transport bit is the service's committed listen state, not WebSocket
    // ownership.
    struct ResourceObservation {
        static constexpr uint32_t kFocus = 1U << 0;
        static constexpr uint32_t kTransport = 1U << 1;
        static constexpr uint32_t kRecorder = 1U << 2;
        static constexpr uint32_t kUnsettled = 1U << 3;
        uint32_t bits = 0;
        bool focus_active() const { return (bits & kFocus) != 0; }
        bool transport_active() const { return (bits & kTransport) != 0; }
        bool recorder_active() const { return (bits & kRecorder) != 0; }
        bool unsettled() const { return (bits & kUnsettled) != 0; }
    };
    // Takes no lock, so it answers while Init, a start, reconnect or cleanup holds the mutex.
    ResourceObservation ObserveResources() const;

private:
    VoiceStartupObserver StartupObserver(uint32_t generation);
    bool IdleLocked() const;
    bool AudioWorkerAllowedLocked() const;
    bool DecodeAndQueue(VoiceInboundEvent&& event);
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    bool ReplayCurrentLocked(uint32_t generation) const;
    void RunPlaybackDiagnostic(uint32_t generation, VoiceReplayMode mode);
    VoiceReplayStatus ReplayDiagnosticFrames(uint32_t generation, VoiceReplayMode mode);
    std::unique_ptr<VoicePlaybackQueue> saved_playback_queue_;
    VoiceReplayStats replay_;
    VoiceReplayResultHandler replay_handler_ = nullptr;
    bool replay_active_ = false;
    bool replay_stop_requested_ = false;
#endif
    void SetPhaseLocked(VoiceAssistantPhase phase, const char* message);
    // Called with mutex_ held after any change to the flags ObserveResources reports.
    void PublishObservationLocked(bool transition = false);
    bool IsInteractionCurrent(uint32_t generation);
    void FinishInteraction(VoiceAssistantPhase final_phase,
                           const std::string& message,
                           uint32_t expected_generation = 0,
                           CloudDiagnosticCode diagnostic = CloudDiagnosticCode::kVoiceUnavailable,
                           uint32_t expected_recording_transport_generation = 0,
                           bool local_stop = false);
    void FinishTransportFailure(const VoiceTransportFailure& failure, uint32_t expected_generation);
    struct InteractionCompletion {
        VoiceAnnounceRecord deferred{};
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
        VoiceReplayResultHandler handler = nullptr;
        VoiceReplayStats replay{};
#endif
    };
    InteractionCompletion CompleteInteractionCleanupLocked(uint32_t generation);
    void DispatchCompletion(const InteractionCompletion& completion);
    struct AnnounceCommit;
    // Runs inside the announce commit fence; see StartAnnounce.
    static void TryCommitAnnounce(void* attempt);
    void CompleteStartAttempt(TaskHandle_t task);
    void WaitForCleanupComplete(uint32_t generation);
    void ReleaseFocusIfNeeded(uint32_t token, bool should_release);
    bool OpenTransportForInteraction(VoiceAssistantTrigger trigger,
                                     const std::string& wake_word,
                                     uint32_t generation,
                                     uint32_t& transport_generation,
                                     const std::function<bool()>& can_open = {});
    bool StartRecorderForInteraction(uint32_t generation);
    void StopRecorderIfNeeded(bool should_stop);
    static void IoTaskEntry(void* arg);
    bool StartIoTask();
    void IoTask();
    static void PlaybackTaskEntry(void* arg);
    bool StartPlaybackTask();
    void PlaybackTask();
    void ClearPlaybackLocked();
    bool HasQueuedSpeakingStopLocked(uint32_t generation) const;
    void QuiescePlaybackOnInterruptConfirmLocked();
    void WaitForPlaybackIdle();
    void HandleInbound(VoiceInboundEvent&& event);
    void ProcessInbound(VoiceInboundEvent&& event);
    void HandleTransportFailure(VoiceTransportFailure failure);
    void ProcessReconnect(uint32_t interaction_generation);
    void QueueTransportFailure(VoiceTransportFailure failure);
    void ProcessInterrupt();
    bool SendNextAudioFrame();
    bool BeginFollowUpTurn();
    void StopRecorderForPlayback();
    void PlayWakeChime();
    void ResetPlaybackDuckStateLocked();
    bool RequestPlaybackDuckLocked(bool continuing, uint32_t volume_epoch);
    void RecordPlaybackFrameLocked(uint32_t frame_epoch, int frame_duration_ms, int64_t now_us);
    void DrainPlayback();
    void DiscardPendingRecorderFrames();

    AudioFocusService& audio_focus_;
    VoiceAssistantTransport& transport_;
    VoiceRecorderService& recorder_;
    AudioOutputService& audio_output_;
    std::unique_ptr<VoiceAssistantAudioCodec> audio_codec_;
    std::function<void()> before_transport_callback_;
    SemaphoreHandle_t mutex_ = nullptr;
    TaskRetirementOwner io_retirement_owner_;
    TaskRetirementTicket io_retirement_;
    TaskHandle_t io_task_ = nullptr;
    bool io_running_ = false;
    // Speaker writes block on codec DMA for about one frame each. They run on their own
    // task so the I/O task keeps the microphone uplink and barge-in detection real-time.
    TaskRetirementOwner playback_retirement_owner_;
    TaskRetirementTicket playback_retirement_;
    TaskHandle_t playback_task_ = nullptr;
    VoicePlaybackBuffer playback_;
    int64_t follow_up_rearm_not_before_us_ = 0;
    VoiceInboundEventQueue inbound_events_;
    bool initialized_ = false;
    bool deinitializing_ = false;
    uint32_t deinitialization_generation_ = 0;
    bool focus_active_ = false;
    bool transport_active_ = false;
    bool recorder_active_ = false;
    bool follow_up_rearm_pending_ = false;
    bool speaking_interrupted_ = false;
    bool interrupt_pending_ = false;
    bool interrupt_processing_ = false;
    bool interrupt_manual_ = false;
    bool interrupt_was_draining_tail_ = false;
    bool playback_interrupt_close_pending_ = false;
    bool playback_closing_ = false;
    bool stopping_ = false;
    // 当前交互是服务端发起的只放音播报：不录音、不续轮、断线不重连。
    bool announce_ = false;
    VoiceAnnounceRecord deferred_announce_{};
    std::function<void(const VoiceAnnounceRecord&)> deferred_announce_callback_;
    bool start_in_progress_ = false;
    bool cleanup_resources_released_ = false;
    bool reconnect_pending_ = false;
    // Written only under mutex_ by release stores; read by ObserveResources' acquire load
    // without it. No other atomic operation may touch it; see the asserts in ObserveResources.
    std::atomic<uint32_t> observation_{0};
    uint32_t focus_token_ = 0;
    uint32_t transport_generation_ = 0;
    uint32_t vad_sequence_ = 0;
    uint32_t interrupt_onset_ms_ = 0;
    uint32_t vad_end_sequence_ = 0;
    uint32_t vad_end_epoch_ = 0;
    uint32_t interaction_generation_ = 0;
    VoiceStartupMilestones startup_;
    VoiceInterruptTimingSnapshot interrupt_timing_{};
    uint32_t cleanup_generation_ = 0;
    TaskHandle_t start_task_ = nullptr;
    // The interaction cleanup in progress while stopping_; cleanup_generation_ names it and
    // cleanup_resources_released_ marks its resource stage. That flag stays outside so it packs
    // with the other flags instead of padding this struct.
    struct CleanupState {
        TaskHandle_t task = nullptr;
        std::string message = "Ready";
        VoiceAssistantPhase final_phase = VoiceAssistantPhase::kIdle;
        CloudDiagnosticCode diagnostic = CloudDiagnosticCode::kReady;
    };
    CleanupState cleanup_;
    VoiceConversationPolicy conversation_policy_;
    VoiceBargeInPolicy barge_in_policy_;
    VoiceVadEndPolicy vad_end_policy_;
    VoicePlaybackEpochPolicy playback_epoch_policy_;
    VoiceAssistantReconnectCoordinator reconnect_coordinator_;
    bool playback_vad_started_ = false;
    bool playback_duck_engaged_ = false;
    bool playback_vad_speech_active_ = false;
    int64_t playback_duck_engaged_us_ = 0;
    int64_t playback_vad_speech_updated_us_ = 0;
    uint32_t playback_duck_revocation_epoch_ = 0;
    uint32_t playback_duck_volume_epoch_ = 0;
    uint32_t last_written_playback_epoch_ = 0;
    bool last_written_epoch_valid_ = false;
    // A hybrid-fallback barge-in entered listening without input.start. If the server drops
    // that utterance as an empty recognition, only a device vad:start/end pair can open the
    // next turn; turn.accepted, output.start or a real input.start ends this fallback.
    bool barge_in_listening_vad_fallback_ = false;
    struct ListeningSpeechRun {
        uint32_t end_ms = 0;
        uint16_t span_ms = 0;
        uint8_t duration_ms = 0;
        bool above_start_floor = false;
    } last_listening_speech_;
    VoiceStatusLightTracker status_light_;
    VoiceDisplayState display_;
    VoiceAssistantPhase phase_ = VoiceAssistantPhase::kIdle;
    VoiceAssistantTrigger trigger_ = VoiceAssistantTrigger::kManual;
    std::string message_ = "Ready";
    CloudDiagnosticCode diagnostic_ = CloudDiagnosticCode::kReady;
    int64_t diagnostic_at_ms_ = 0;
    uint32_t diagnostic_revision_ = 0;
    std::string last_wake_word_;
};

}  // namespace rodakos
