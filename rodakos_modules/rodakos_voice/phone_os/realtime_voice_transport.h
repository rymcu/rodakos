#pragma once

#include "phone_os/voice_assistant_transport.h"
#include "phone_os/device_cloud_config.h"
#include "phone_os/realtime_voice_contract.h"
#include "phone_os/realtime_voice_frame_assembler.h"
#include "phone_os/realtime_voice_transport_state.h"

#include <freertos/FreeRTOS.h>
#include <freertos/event_groups.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <esp_websocket_client.h>

#include <string>

namespace rodakos {

class RodakRealtimeVoiceTransport final : public VoiceAssistantTransport {
public:
    explicit RodakRealtimeVoiceTransport(DeviceCloudConfigService& config_service);
    ~RodakRealtimeVoiceTransport() override;

    bool Start() override;
    bool PrepareInteraction(VoiceOpenGuard can_continue = {}, VoiceStartupObserver startup = {}) override;
    bool OpenAudioChannel(VoiceOpenGuard can_continue = {}, VoiceStartupObserver startup = {}) override;
    void SetSessionAnnounce(uint32_t announce_seq) override;
    void CloseAudioChannel() override;
    void WaitForAudioChannelClosed() override;
    bool IsAudioChannelOpen() const override;
    uint32_t connection_generation() const override;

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
    bool SuppressesDeviceVadEvents(uint32_t expected_generation) const override;
    bool UsesDeviceAuthoritativeVad(uint32_t expected_generation) const override;
    bool SendMcpMessage(const std::string& payload, uint32_t expected_generation) override;
    void SetInboundHandler(VoiceInboundHandler handler) override;

    const char* name() const override { return "rodak-realtime-voice"; }
    std::string last_error() const override;
    VoiceTransportFailure last_failure() const override;

private:
    bool SendVadState(const char* state, const char* source, uint32_t sequence,
                      uint32_t trigger_ms, uint32_t expected_generation, uint32_t playback_epoch);
    static void EventHandler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data);
    static void CleanupTaskEntry(void* arg);

    bool SendText(const std::string& text,
                  uint32_t expected_generation,
                  const std::string& expected_session,
                  bool require_open);
    bool SendSessionOpen(uint32_t generation);
    bool SnapshotSession(uint32_t expected_generation,
                         std::string& session_id,
                         std::string* vad_strategy = nullptr) const;
    std::string BuildSessionOpenMessage(uint32_t generation) const;
    void CleanupDetachedClient();
    void HandleDataFrame(const esp_websocket_event_data_t& data, uint32_t generation);
    // Discards any partial message and lets only |generation| (zero: none) feed the assembler,
    // so a late callback of an older connection cannot splice into or wipe a newer message.
    void RebindInboundFrame(uint32_t generation);
    // Rebinds to none only while |generation| still owns the assembler.
    void UnbindInboundFrame(uint32_t generation);
    void HandleTextFrame(const char* data, int len, uint32_t generation);
    void HandleBinaryFrame(const uint8_t* data, size_t size, uint32_t generation);
    void ParseSessionReady(const std::string& payload, uint32_t generation);
    void EmitInbound(VoiceInboundEvent&& event, uint32_t generation);
    VoiceTransportFailure SetFailure(VoiceTransportFailureKind kind,
                                     const std::string& code,
                                     const std::string& message,
                                     bool retryable,
                                     uint32_t generation = 0,
                                     VoiceTransportFailureOrigin origin =
                                         VoiceTransportFailureOrigin::kNone,
                                     bool* claimed = nullptr,
                                     CloudDiagnosticCode diagnostic = CloudDiagnosticCode::kVoiceUnavailable);
    bool ResolveLocalOperationFailure(VoiceTransportFailureKind kind,
                                      const std::string& code,
                                      const std::string& message,
                                      bool retryable,
                                      uint32_t generation);
    bool HasInboundFailure(uint32_t generation) const;
    void SetError(const std::string& message, uint32_t generation = 0);
    bool IsConnectionCurrent(uint32_t generation) const;

    DeviceCloudConfigService& config_service_;
    // Lock order: open_mutex_ -> client_mutex_ -> esp_websocket_client::lock -> event loop ->
    // mutex_. The SDK calls EventHandler with its client lock held, including from inside a
    // failing send, so mutex_ is a leaf: it never spans an SDK call, an event wait or a handler.
    // client_mutex_ stays separate because senders hold it across esp_websocket_client_send_*.
    mutable SemaphoreHandle_t mutex_ = nullptr;
    mutable SemaphoreHandle_t client_mutex_ = nullptr;
    SemaphoreHandle_t open_mutex_ = nullptr;
    EventGroupHandle_t events_ = nullptr;
    esp_websocket_client_handle_t client_ = nullptr;
    DeviceCloudConfig config_;
    bool config_prepared_ = false;
    std::string headers_;
    std::string connect_uri_;
    uint32_t session_announce_seq_ = 0;
    std::string authorization_header_;
    std::string protocol_version_header_;
    std::string device_id_header_;
    std::string client_id_header_;
    std::string session_id_;
    RealtimeVoiceSessionGate session_gate_;
    std::string last_error_ = "Not connected";
    VoiceTransportFailure last_failure_ = {
        .kind = VoiceTransportFailureKind::kConfiguration,
        .code = "not_connected",
        .message = "Not connected",
        .retryable = false,
        .transport_generation = 0,
    };
    VoiceInboundHandler inbound_handler_;
    // Guarded by mutex_, together with the generation that owns its partial message.
    RealtimeVoiceFrameAssembler inbound_assembler_;
    uint32_t inbound_frame_generation_ = 0;
    int server_sample_rate_ = 24000;
    int server_frame_duration_ms_ = 60;
    bool started_ = false;
    bool connected_ = false;
    bool channel_open_ = false;
    RealtimeVoiceCleanupState cleanup_;
    uint32_t connection_generation_ = 0;
    // session.open asked for output.caption. session.ready does not echo the request, so the
    // device keeps it and ignores output.start text for such a session.
    bool caption_requested_ = false;
    RealtimeVoiceOutboundSequencer outbound_sequencer_;
    VoiceTransportFailureArbiter failure_arbiter_;
    std::string vad_strategy_ = "server-authoritative";
};

}  // namespace rodakos
