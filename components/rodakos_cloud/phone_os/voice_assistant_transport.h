#pragma once

#include "phone_os/cloud_diagnostic.h"
#include "phone_os/voice_turn_progress.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace rodakos {

const char* VoiceOutputStopLabel(const std::string& reason);

enum class VoiceListeningMode {
    kAutoStop,
    kManualStop,
    kRealtime,
};

enum class VoiceAbortReason {
    kNone,
    kWakeWordDetected,
    kVadDetected,
};

struct VoiceAudioPacket {
    int sample_rate = 0;
    int frame_duration_ms = 0;
    uint32_t timestamp_ms = 0;
    std::vector<uint8_t> payload;
};

enum class VoiceInboundEventType {
    kSpeakingStarted,
    kAudio,
    kSpeakingStopped,
    kSessionFinished,
    kMcp,
    kError,
    // turn.accepted (contract section 6.1): the server will answer the current utterance.
    kTurnAccepted,
    // turn.progress (contract section 6.1): a step of the accepted turn started. The stage is in
    // turn_stage and the optional display label in payload.
    kTurnProgress,
    // output.caption (contract section 6.2): payload is the text spoken by RAV1 frames
    // caption_first_audio_seq..caption_last_audio_seq of playback_epoch.
    kCaption,
};

enum class VoiceTransportFailureKind {
    kNone,
    kConfiguration,
    kAuthentication,
    kProtocol,
    kNetwork,
    kTimeout,
    kSend,
    kResource,
    kCancelled,
    kServer,
};

struct VoiceTransportFailure {
    VoiceTransportFailureKind kind = VoiceTransportFailureKind::kNone;
    std::string code;
    std::string message;
    bool retryable = false;
    uint32_t transport_generation = 0;
    CloudDiagnosticCode diagnostic = CloudDiagnosticCode::kVoiceUnavailable;
};

inline CloudDiagnosticCode VoiceFailureDiagnostic(const VoiceTransportFailure& failure) {
    if (failure.code == "access_token_expired") return CloudDiagnosticCode::kCredentialsExpired;
    if (failure.code == "credential_refresh_failed") return failure.diagnostic;
    // Allocation failures before any network I/O; lock timeouts stay generic.
    if (failure.kind == VoiceTransportFailureKind::kResource &&
        (failure.code == "websocket_start_failed" || failure.code == "websocket_client_create_failed")) {
        return CloudDiagnosticCode::kDeviceMemoryLow;
    }
    switch (failure.kind) {
        case VoiceTransportFailureKind::kAuthentication: return CloudDiagnosticCode::kCredentialsRejected;
        case VoiceTransportFailureKind::kNetwork:
        case VoiceTransportFailureKind::kTimeout:
        case VoiceTransportFailureKind::kSend: return CloudDiagnosticCode::kNetworkUnavailable;
        case VoiceTransportFailureKind::kCancelled: return CloudDiagnosticCode::kCancelled;
        case VoiceTransportFailureKind::kConfiguration: return CloudDiagnosticCode::kUnconfigured;
        default: return CloudDiagnosticCode::kVoiceUnavailable;
    }
}

enum class VoiceTransportFailureOrigin {
    kNone,
    kLocalOperation,
    kInbound,
};

class VoiceTransportFailureArbiter {
public:
    void Reset(uint32_t transport_generation);
    bool Claim(const VoiceTransportFailure& failure, VoiceTransportFailureOrigin origin);

    bool HasClaim(uint32_t transport_generation) const;
    bool HasInboundClaim(uint32_t transport_generation) const;
    const VoiceTransportFailure& failure() const { return failure_; }

private:
    uint32_t transport_generation_ = 0;
    VoiceTransportFailureOrigin origin_ = VoiceTransportFailureOrigin::kNone;
    VoiceTransportFailure failure_;
};

VoiceTransportFailure ClassifyVoiceWebsocketCloseFailure(
    int close_code, uint32_t transport_generation);
VoiceTransportFailure ClassifyVoiceWebsocketErrorFailure(
    int http_status_code, bool pong_timeout, uint32_t transport_generation);

struct VoiceInboundEvent {
    VoiceInboundEventType type = VoiceInboundEventType::kError;
    uint32_t transport_generation = 0;
    uint32_t playback_epoch = 0;
    VoiceAudioPacket audio;
    std::string payload;
    VoiceTransportFailure failure;
    VoiceTurnStage turn_stage = VoiceTurnStage::kNone;
    // kAudio: the RAV1 sequence of the frame.
    uint32_t audio_sequence = 0;
    // kCaption: the frame range of the text. kSpeakingStarted: both zero, and payload holds the
    // optional output.start text of a session without output.caption.
    uint32_t caption_first_audio_seq = 0;
    uint32_t caption_last_audio_seq = 0;
};

using VoiceInboundHandler = std::function<void(VoiceInboundEvent&&)>;
using VoiceOpenGuard = std::function<bool()>;

// Synchronous on the opening task only. Never retained by a WebSocket callback.
struct VoiceStartupObserver {
    enum class Stage { kCredentialReady, kTransportConnected, kSessionReady };
    void* context = nullptr;
    uint32_t interaction = 0;
    void (*record)(void*, uint32_t, Stage, uint32_t, VoiceCredentialPath) = nullptr;

    void Mark(Stage stage, uint32_t connection, VoiceCredentialPath path = VoiceCredentialPath::kUnknown) const {
        if (record) record(context, interaction, stage, connection, path);
    }
};

class VoiceAssistantTransport {
public:
    virtual ~VoiceAssistantTransport() = default;

    virtual bool Start() = 0;
    virtual bool PrepareInteraction(VoiceOpenGuard can_continue = {}, VoiceStartupObserver = {}) {
        return !can_continue || can_continue();
    }
    virtual bool OpenAudioChannel(VoiceOpenGuard can_continue = {}, VoiceStartupObserver = {}) = 0;
    // 下一次 OpenAudioChannel 打开服务端发起播报的只放音会话；0 表示普通会话。
    virtual void SetSessionAnnounce(uint32_t announce_seq) { (void)announce_seq; }
    virtual void CloseAudioChannel() = 0;
    virtual void WaitForAudioChannelClosed() = 0;
    virtual bool IsAudioChannelOpen() const = 0;
    virtual uint32_t connection_generation() const = 0;

    virtual bool SendAudio(const VoiceAudioPacket& packet, uint32_t expected_generation) = 0;
    virtual bool SendStartListening(VoiceListeningMode mode, uint32_t expected_generation) = 0;
    virtual bool SendStopListening(uint32_t expected_generation) = 0;
    virtual bool SendSessionEnd(uint32_t expected_generation) = 0;
    virtual bool SendWakeWordDetected(const std::string& wake_word,
                                      uint32_t expected_generation) = 0;
    virtual bool SendAbortSpeaking(VoiceAbortReason reason, uint32_t expected_generation,
                                  uint32_t playback_epoch = 0) = 0;
    virtual bool SendVadStart(const char* source, uint32_t sequence,
                              uint32_t trigger_ms, uint32_t expected_generation,
                              uint32_t playback_epoch = 0) = 0;
    virtual bool SendVadEnd(const char* source, uint32_t sequence,
                            uint32_t trigger_ms, uint32_t expected_generation,
                            uint32_t playback_epoch = 0) = 0;
    virtual bool SuppressesDeviceVadEvents(uint32_t expected_generation) const {
        (void)expected_generation;
        return false;
    }
    virtual bool UsesDeviceAuthoritativeVad(uint32_t expected_generation) const {
        (void)expected_generation;
        return false;
    }
    virtual bool SendMcpMessage(const std::string& payload, uint32_t expected_generation) = 0;
    virtual void SetInboundHandler(VoiceInboundHandler handler) = 0;

    virtual const char* name() const = 0;
    virtual std::string last_error() const = 0;
    virtual VoiceTransportFailure last_failure() const = 0;
};

class NoopVoiceAssistantTransport final : public VoiceAssistantTransport {
public:
    bool Start() override;
    bool OpenAudioChannel(VoiceOpenGuard can_continue = {}, VoiceStartupObserver = {}) override;
    void CloseAudioChannel() override;
    void WaitForAudioChannelClosed() override;
    bool IsAudioChannelOpen() const override;
    uint32_t connection_generation() const override { return 0; }

    bool SendAudio(const VoiceAudioPacket& packet, uint32_t expected_generation) override;
    bool SendStartListening(VoiceListeningMode mode, uint32_t expected_generation) override;
    bool SendStopListening(uint32_t expected_generation) override;
    bool SendSessionEnd(uint32_t expected_generation) override;
    bool SendWakeWordDetected(const std::string& wake_word,
                              uint32_t expected_generation) override;
    bool SendAbortSpeaking(VoiceAbortReason reason, uint32_t expected_generation,
                          uint32_t playback_epoch = 0) override;
    bool SendVadStart(const char* source, uint32_t sequence,
                      uint32_t trigger_ms, uint32_t expected_generation,
                      uint32_t playback_epoch = 0) override;
    bool SendVadEnd(const char* source, uint32_t sequence,
                    uint32_t trigger_ms, uint32_t expected_generation,
                    uint32_t playback_epoch = 0) override;
    bool SendMcpMessage(const std::string& payload, uint32_t expected_generation) override;
    void SetInboundHandler(VoiceInboundHandler handler) override;

    const char* name() const override { return "offline"; }
    std::string last_error() const override { return "Voice transport not configured"; }
    VoiceTransportFailure last_failure() const override { return last_failure_; }

private:
    bool Reject(const char* operation, uint32_t transport_generation = 0);

    VoiceTransportFailure last_failure_;
};

}  // namespace rodakos
