#pragma once

#include "phone_os/device_cloud_config.h"
#include "phone_os/battery_monitor.h"
#include "phone_os/light_service.h"
#include "phone_os/mqtt_credential_refresh_backoff.h"
#include "phone_os/mqtt_credential_refresh_policy.h"
#include "phone_os/mqtt_command_ledger.h"
#include "phone_os/mqtt_dispatch_handler.h"
#include "phone_os/mqtt_ota_appearance_handler.h"
#include "phone_os/mqtt_outbound_queue.h"
#include "phone_os/mqtt_shadow_effects_handler.h"
#include "phone_os/mqtt_stream_handler.h"
#include "phone_os/stream_lease.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include <esp_event.h>
#include <mqtt_client.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <freertos/timers.h>

class WiFiAdapter;

namespace rodakos {

class DeviceCloudConfigService;
class OtaUpdateService;

class UnifiedMqttService : private MqttStreamTransport {
public:
    static constexpr size_t kMaxUserInFlightCommands = 8;
    using DisplayControlReply = MqttStreamHandler::DisplayControlReply;
    using DisplayControlCallback = MqttStreamHandler::DisplayControlCallback;
    // 服务端发起播报（voice.announce）：接受时返回空串，否则返回 ACK 的 errorCode（如 busy）。
    // 只做判断与排队，不在 MQTT 线程上建立语音会话。binding_epoch 是收到该命令的 MQTT
    // 客户端接入时所用配置的 DeviceCloudConfig::binding_epoch；0 表示没有当前绑定。重放的
    // ACK 只回给同一绑定。
    using VoiceAnnounceHandler = MqttVoiceAnnounceCommand::Handler;
    UnifiedMqttService(DeviceCloudConfigService& config_service,
                       OtaUpdateService& ota_update,
                       MqttVolumeOutputBinding audio_output,
                       BatteryStateProvider* battery_provider = nullptr,
                       LightService* light_service = nullptr);
    ~UnifiedMqttService();

    bool Start();
    void Stop();
    void ReconnectAfterCredentialChange();
    // Apply a provisioning change. An active session restarts so its outbox
    // and event workers cannot cross broker or routing boundaries.
    void RequestCredentialRefresh();
#ifdef RODAKOS_RELEASE_TESTS
    // Release test: drop the MQTT transport so ESP-MQTT reconnects with a new TLS handshake,
    // while every other session (Camera, WebRTC, voice) keeps running.
    bool DropTransportForTest();
#endif
    void SetVoiceWakeService(MqttVoiceIdentityBinding voice_wake) {
        shadow_effects_.SetVoiceWake(voice_wake);
    }
    // The camera peer is injected after the camera hardware service has been
    // constructed. MQTT remains the control plane; JPEG payloads never pass
    // through MQTT.
    void SetWebRtcCameraService(MqttCameraStreamPeerBinding camera_peer) {
        stream_.SetCameraPeer(camera_peer);
    }
    void StopWebRtcCameraStream() { stream_.StopStream(false); }
    void SetWebRtcDisplayService(MqttDisplayStreamPeerBinding display_peer) {
        stream_.SetDisplayPeer(display_peer);
    }
    void SetWebRtcDisplayControlCallback(DisplayControlCallback callback) {
        stream_.SetDisplayControlCallback(std::move(callback));
    }
    void StopWebRtcDisplayStream() { stream_.StopStream(true); }
    void SetVoiceAnnounceHandler(VoiceAnnounceHandler handler) {
        voice_announce_command_.SetHandler(std::move(handler));
    }
    // Routes are fixed before the first Start(); a later or over-capacity registration fails.
    bool RegisterTopicRoute(const MqttTopicRoute& route);
    bool RegisterCommandRoute(const MqttCommandRoute& route);
    bool RegisterConnectedHook(const MqttConnectedHook& hook);
    bool RegisterDisconnectedHook(const MqttDisconnectedHook& hook);
    bool SetWiFiTrialObserver(WiFiAdapter* wifi);
    bool SetUserCommandDispatcher(const MqttUserCommandDispatcher& dispatcher);
    bool SetUserShadowContributor(const MqttUserShadowContributor& contributor);
    bool SetUserTelemetryContributor(const MqttUserTelemetryContributor& contributor);
    bool CompleteDeferredCommand(const MqttDeferredCommandToken& token, bool success,
                                 std::string_view result_json_or_error_code = {});
    void SetAppearanceService(MqttAppearanceBinding appearance);
    void SetSensorProvider(MqttSensorStateProvider* sensor_provider) {
        shadow_effects_.SetSensorProvider(sensor_provider);
    }
    void SetNodeCapabilities(const MqttNodeCapabilities& capabilities) {
        shadow_effects_.SetNodeCapabilities(capabilities);
    }
    void SetBatteryEnabled(bool enabled) { shadow_effects_.SetBatteryEnabled(enabled); }
    void RequestShadowReport();
    void RequestTelemetryPublish();
    bool IsConnected() const { return connected_.load(); }
    bool Publish(const std::string& topic, const std::string& payload);

private:
    struct ClientInstance {
        UnifiedMqttService* service = nullptr;
        esp_mqtt_client_handle_t handle = nullptr;
        uint32_t generation = 0;
        bool sdk_started = false;
        // ESP-MQTT borrows these pointers until the old task has fully exited.
        ServerTrust tls_trust;
        std::string broker_uri;
        std::string client_id;
    };

    using CommandPublishContext = MqttCommandContext;

    struct PendingCommandPublication {
        CommandPublishContext context;
        std::string payload;
        StreamLeasePtr stream_lease;
        bool terminal_stream_event = false;
        bool display_stream = false;
    };

    struct PendingEffectReceipt {
        uint32_t client_generation = 0;
        uint64_t connection_epoch = 0;
        std::string topic;
        std::string payload;
    };

    using OutboundQueue = MqttOutboundQueue<PendingCommandPublication, PendingEffectReceipt>;

    struct PendingConnection {
        uint32_t client_generation = 0;
        uint32_t wifi_generation = 0;
        uint64_t connection_epoch = 0;
    };

    static void NetworkEventHandler(void* arg, esp_event_base_t event_base,
                                    int32_t event_id, void* event_data);
    static void MqttEventHandler(void* arg, esp_event_base_t event_base,
                                 int32_t event_id, void* event_data);
    static void WorkerTask(void* arg);
    void WorkerLoop();
    void RunConnection();
    void RefreshCredentials();
    void OnConnected(const PendingConnection& connection);
    static void TelemetryTimerCallback(TimerHandle_t timer);

    void StartConnectionAsync();
    void HandleNetworkAddress(uint32_t address, uint32_t netmask, uint32_t gateway);
    void Connect();
    std::unique_ptr<DeviceCloudConfig> LoadMqttSnapshot();
    bool StartClient(DeviceCloudConfig& config, uint64_t route_generation);
    bool DestroyClient(std::unique_ptr<ClientInstance> client);
    bool RetireClientForRefresh();
    std::unique_ptr<ClientInstance> DetachClientLocked();
    void RetryClientReplacement();
    void BindOtaProgressPublisher();
    void ScheduleCredentialRefresh(uint32_t generation);
    void FinishCredentialRefresh();
    void MaybeScheduleTransportRecovery();
    bool IsVoiceSessionActive() const;
    bool ShouldDeferCredentialRefresh();
    bool HasClient() const;
    bool IsCurrentClientGeneration(uint32_t generation, uint64_t connection_epoch = 0) const;
    void AdvanceConnectionEpochLocked();
    void ResetEffectAuthorityLocked();
    bool PostPublicationEventLocked();
    void QueueEffectReceipt(const std::string& payload, uint32_t generation,
                            uint64_t connection_epoch);
    bool QueueCommandPublicationWithApiLock(const CommandPublishContext& context,
                                            const std::string& payload,
                                            const StreamLeasePtr& stream_lease = {},
                                            bool terminal_stream_event = false,
                                            bool display_stream = false);
    bool QueueCommandPublication(const CommandPublishContext& context,
                                 const std::string& payload,
                                 const StreamLeasePtr& stream_lease = {},
                                 bool terminal_stream_event = false,
                                 bool display_stream = false);
    void ClearDeferredAckHandoffsLocked();
    void DrainDeferredAckHandoffs();
    void DrainCommandPublications(esp_mqtt_client_handle_t event_client);
    bool IsBindingReplayCurrentLocked(MqttCommandLedger::Ticket ticket,
                                      uint32_t binding_epoch) const;
    bool IsCommandContextCurrentLocked(const MqttCommandContext& context) const override;
    bool IsEffectAuthorityActiveLocked() const override { return effect_authority_active_; }
    bool IsStreamScopeCurrentLocked(uint32_t client_generation,
                                    uint64_t connection_epoch) const override;
    bool QueueStreamPublication(const MqttCommandContext& context, const std::string& payload,
                                const StreamLeasePtr& lease, bool terminal, bool display) override {
        return QueueCommandPublication(context, payload, lease, terminal, display);
    }
    std::string CopyTopic(const std::string DeviceCloudConfig::*member) const;
    void HandleMqttEvent(esp_mqtt_event_handle_t event, uint32_t generation);
    void HandleMessage(const std::string& topic, const std::string& payload,
                       uint32_t generation, uint64_t connection_epoch);
    void SubscribeTopics();
    bool PublishWithAck(const std::string& topic, const std::string& payload);
    void PublishTelemetry();
    void PublishShadowReport(const MqttVoiceIdentityReport* voice_state = nullptr);
    void PublishChangedVoiceIdentity();
    void ApplyDesiredShadow(const std::string& payload, uint32_t generation,
                            uint64_t connection_epoch);
    void HandleCommand(const std::string& command_no, const std::string& payload,
                       const CommandPublishContext& context);

    DeviceCloudConfigService& config_service_;
    // Its effect ledgers are guarded by mqtt_mutex_, like the command ledger.
    MqttShadowEffectsHandler shadow_effects_;
    MqttCommandLedger command_ledger_;
    // Binding stamp each completed binding-scoped command was admitted under, keyed by its
    // ledger ticket. Fixed at the ledger's capacity and guarded by mqtt_mutex_; a replay whose
    // entry is gone or whose binding is no longer attached fails closed.
    struct BindingReplayScope {
        MqttCommandLedger::Ticket ticket;
        uint32_t binding_epoch = 0;
    };
    std::array<BindingReplayScope, MqttCommandLedger::kCapacity> binding_replay_scopes_{};
    size_t next_binding_replay_scope_ = 0;
    struct InFlightCommandSlot {
        bool active = false;
        MqttCommandLedger::Ticket ticket;
        CommandPublishContext context;
        uint32_t binding_epoch = 0;
        bool binding_scoped_replay = false;
        bool is_user_command = false;
    };
    std::array<InFlightCommandSlot, MqttCommandLedger::kCapacity> in_flight_commands_{};
    struct DeferredAckHandoff {
        CommandPublishContext context;
        std::string payload;
    };
    std::array<DeferredAckHandoff, MqttOutboundQueueLimits::kMaxPublications>
        deferred_ack_handoffs_{};
    size_t deferred_ack_handoff_head_ = 0;
    size_t deferred_ack_handoff_count_ = 0;
    size_t deferred_ack_handoff_bytes_ = 0;
    MqttDispatchTable dispatch_;
    MqttUserCommandDispatcher user_command_dispatcher_{};
    MqttVoiceAnnounceCommand voice_announce_command_;
    DeviceCloudConfig config_;
    uint32_t mqtt_sdk_stack_min_free_ = UINT32_MAX;
    esp_mqtt_client_handle_t client_ = nullptr;
    std::unique_ptr<ClientInstance> client_instance_;
    // A failed stop is not proof of task exit. Keep its callback/TLS storage
    // alive even when the host test's esp_restart() stub returns.
    std::unique_ptr<ClientInstance> failed_client_;
    std::atomic<bool> client_lifecycle_failed_{false};
    esp_event_handler_instance_t ip_event_instance_ = nullptr;
    TimerHandle_t telemetry_timer_ = nullptr;
    StaticSemaphore_t publish_ack_semaphore_storage_ = {};
    SemaphoreHandle_t publish_ack_semaphore_ = nullptr;
    std::mutex reliable_publish_mutex_;
    std::recursive_mutex lifecycle_mutex_;
    std::mutex client_api_mutex_;
    mutable std::mutex mqtt_mutex_;
    MqttOtaAppearanceHandler ota_appearance_;
    // Its leases and control gate sample are guarded by mqtt_mutex_.
    MqttStreamHandler stream_;
    uint32_t client_generation_ = 0;
    uint64_t connection_epoch_ = 0;
    bool effect_authority_active_ = false;
    // Guarded by mqtt_mutex_. Its shared wakeup belongs to the SDK client's
    // lifetime, not an epoch or credential generation.
    OutboundQueue outbound_;
    // Guarded by mqtt_mutex_.
    MqttReliablePublishTracker reliable_publish_;
    std::atomic<bool> started_{false};
    std::atomic<bool> connecting_{false};
    std::atomic<bool> connected_{false};
    std::atomic<bool> reset_scheduled_{false};
    std::atomic<bool> force_refresh_{false};
    MqttTransportRecoveryPolicy transport_recovery_;
    bool transport_refresh_scheduled_ = false;
    // Guarded by mqtt_mutex_.
    MqttNetworkRouteState network_route_;
    uint32_t auth_refresh_generation_ = 0;
    std::unique_ptr<DeviceCloudConfig> pending_credential_config_;
    // Owned by the worker task; Stop() resets it only after the worker exits.
    MqttCredentialRefreshBackoff credential_refresh_;
    struct PendingMessage {
        uint32_t client_generation;
        uint64_t connection_epoch;
        std::string topic;
        std::string payload;
    };
    struct MessageAssembly {
        bool active = false;
        uint32_t client_generation = 0;
        uint64_t connection_epoch = 0;
        size_t total_length = 0;
        std::string topic;
        std::string payload;
    };
    MessageAssembly message_assembly_;
    QueueHandle_t message_queue_ = nullptr;
    TaskHandle_t worker_ = nullptr;
    std::atomic<bool> worker_running_{false};
    std::atomic<bool> telemetry_pending_{false};
    std::atomic<bool> shadow_report_pending_{false};
    bool disconnected_pending_ = false;
    WiFiAdapter* wifi_trial_observer_ = nullptr;
    PendingConnection pending_connection_;
};

}  // namespace rodakos
