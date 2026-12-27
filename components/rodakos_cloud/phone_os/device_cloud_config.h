#pragma once

#include "phone_os/board_identity.h"
#include "phone_os/cloud_binding_coordinator.h"
#include "phone_os/cloud_credential_freshness.h"
#include "phone_os/cloud_credential_renewal.h"
#include "phone_os/cloud_diagnostic.h"
#include "phone_os/server_trust.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace rodakos {

// These are the external Rodak device identity values. Board Manager keeps
// its internal board name as `rymcu_bigsmart`; that build-time identifier is
// intentionally not reused as the cloud product key.
inline constexpr char kRodakBigSmartProductKey[] = "rymcu-bigsmart";
inline constexpr char kRodakAiotProtocol[] = "rodak-aiot";
inline constexpr int kRodakAiotProtocolVersion = 1;
// 首次接入的码只在内存与屏幕上；确认后落盘的申请用这个占位值，界面不能把它当配对码显示。
inline constexpr char kTrustSetupPairingCodePlaceholder[] = "trust-setup";

struct DeviceCloudConfig {
    std::string provisioning_url;
    ServerTrust server_trust;
    std::string server_connect_address;
    bool server_trust_error = false;
    bool server_trust_pending = false;
    bool server_requires_bound_identity = false;
    std::string server_authority_record;
    // Autonomous Rodak AIoT identity. These values are the source of truth for
    // MQTT/HTTP authentication and the canonical realtime voice stream.
    std::string aiot_device_secret;
    std::string aiot_access_token;
    // Monotonic freshness is deliberately never persisted across a reboot.
    int64_t aiot_token_expires_at_ms = 0;
    uint32_t cloud_generation = 0;
    // Stamp of the binding this snapshot was loaded under. Load sets it in the same critical
    // section that reads the persisted identity: nonzero only for a registered, activated,
    // settled identity outside an unbind, and 0 never matches a current binding. It advances
    // only on a binding or trust transition (unbind, pairing, explicit provisioning of a new
    // binding, server rejection or uncertain persistence); route moves, promotion, token
    // rotation and same-endpoint transport refreshes keep it. Not persisted; it only fences
    // in-memory work against a rebind.
    uint32_t binding_epoch = 0;
    // Proven binding transitions seen by the service when this snapshot was loaded. A
    // credential request carries it so a later rejection can be matched to its binding
    // without allocating or rereading NVS. Not persisted.
    uint32_t binding_revision = 0;
    bool aiot_registered = false;
    bool aiot_activated = false;
    bool aiot_pending = false;
    bool unbind_pending = false;
    bool unbind_server_acknowledged = false;
    std::string pairing_request_id;
    std::string pairing_request_token;
    std::string pairing_code;
    std::string pairing_expires_at;
    std::string pairing_status;
    std::string realtime_voice_url;
    int realtime_voice_protocol_version = 1;
    int realtime_voice_downlink_sample_rate_hz = 24000;
    int realtime_voice_downlink_frame_duration_ms = 60;
    size_t realtime_voice_max_audio_frame_bytes = 8192;
    size_t realtime_voice_max_control_bytes = 64 * 1024;
    std::vector<std::string> realtime_voice_vad_strategies;
    std::string realtime_voice_preferred_vad_strategy = "server-authoritative";
    // The descriptor lists output_caption (realtime voice contract section 6.2).
    bool realtime_voice_caption = false;
    // Per-call observation from PrepareVoiceConfig, never persisted.
    VoiceCredentialPath voice_credential_path = VoiceCredentialPath::kUnknown;
    int mqtt_protocol_version = 1;
    std::string mqtt_broker_address;
    int mqtt_broker_port = 1883;
    std::string mqtt_username;
    std::string mqtt_password;  // Also used as the OTA HTTP Bearer credential.
    int mqtt_keepalive = 240;
    std::string mqtt_device_key;
    bool mqtt_home_enabled = false;
    std::string mqtt_http_base_url;
    std::string mqtt_topic_telemetry;
    std::string mqtt_topic_shadow_report;
    std::string mqtt_topic_shadow_desired;
    std::string mqtt_topic_ota_notify;
    std::string mqtt_topic_ota_progress;
    std::string mqtt_topic_commands;
    std::string mqtt_topic_pc_status;
    // Draft message center signal (AIoT contract section 7.6). Empty unless the server lists it;
    // no fallback is derived, because a broker that does not allow it refuses the subscription.
    std::string mqtt_topic_inbox_changed;
    std::string mqtt_topic_home_prefix;
    std::string activation_code;
    std::string activation_message;
    bool has_realtime_voice_config = false;
    bool has_mqtt_config = false;
    bool has_aiot_config = false;
    bool has_activation_code = false;
    bool has_pairing_request = false;
};

enum class ProvisioningUrlSaveResult {
    kSaved,
    // The normalized endpoint was already active and no state was changed.
    kUnchanged,
    kFailedRolledBack,
    kStateUncertain,
};

enum class ProvisioningUrlSaveMode {
    // Preserve a working cloud identity when the effective endpoint is the same.
    kPreserveCredentials,
    // Explicit provisioning is a credential rotation boundary, even for the
    // same endpoint (for example a new serial provisioning transaction).
    kForceRefresh,
};

constexpr ProvisioningUrlSaveResult ClassifyProvisioningUrlSaveFailure(
    bool url_restored, bool realtime_voice_restored, bool mqtt_restored) {
    return url_restored && realtime_voice_restored && mqtt_restored
               ? ProvisioningUrlSaveResult::kFailedRolledBack
               : ProvisioningUrlSaveResult::kStateUncertain;
}

class DeviceCloudConfigService {
public:
    bool Load(DeviceCloudConfig& config);
    bool Refresh(DeviceCloudConfig& config);
    bool Refresh(DeviceCloudConfig& config, CloudBindingTransition* transition);
    bool PrepareVoiceConfig(DeviceCloudConfig& config,
                            const std::function<bool()>& can_continue = {},
                            CloudDiagnosticCode* failure = nullptr);
    void InvalidateAccessTokenFreshness(const std::string& rejected_token);
    // 后台在令牌到期前续期，使唤醒时的 PrepareVoiceConfig 不必走网络。只在到期窗口
    // 内、且拿得到刷新锁时才发请求；返回是否发起了续期。
    bool RenewAccessTokenIfDue();
    bool IsVoiceConfigCurrent(const DeviceCloudConfig& config) const;
    // Current binding stamp, 0 while an unbind is in progress. Takes the configuration lock;
    // safe to call from a voice open guard, which may already hold it.
    uint32_t BindingEpoch() const;
    // Only an unbound device can discard its Wi-Fi backup on DHCP success alone.
    bool WiFiTrialRequiresCloudConfirmation() const;
    // Announce commit fence: runs commit(context) synchronously under the configuration lock
    // only while binding_epoch is the live, eligible stamp, and returns whether it ran. Every
    // binding invalidation takes the same lock, so it lands wholly before or after the commit.
    // commit must be bounded local state only: it may try (never wait for) a lock ordered after
    // this one, and must not allocate, log, do I/O, join or call back into this service.
    bool RunIfBindingCurrent(uint32_t binding_epoch, void (*commit)(void*), void* context) const;
    // The callback is the MQTT admission linearization point. It may only
    // attach prepared state; no SDK calls, joins, HTTP or resource cleanup.
    bool ApplyIfMqttConfigCurrent(const DeviceCloudConfig& snapshot,
                                  const std::function<bool()>& apply);
    bool Unbind(DeviceCloudConfig& config);
    bool Unbind(DeviceCloudConfig& config, CloudBindingTransition* transition);
    ProvisioningUrlSaveResult SaveProvisioningUrl(
        const std::string& url,
        ProvisioningUrlSaveMode mode = ProvisioningUrlSaveMode::kPreserveCredentials);
    ProvisioningUrlSaveResult SaveSerialProvisioning(
        const std::string& url, const std::string& binding_nonce, std::string& binding_proof,
        const ServerTrust* server_trust = nullptr);
    // 首次接入（无 USB）：未固定服务器且未绑定时才可用。返回现有或新建的设备密钥，
    // 新建时同 USB 路径一样写入 NVS；不会替换已有身份。
    bool PrepareTrustSetupIdentity(std::string& device_secret);
    // 首次接入成功：把经 SRP 认证的 server_trust 固定为 pending authority，并写入已轮换的
    // 配对申请凭据；之后的 Refresh 用固定证书完成现有的 status → token 流程。
    // connect_address 为用户选中的数字地址，与经 mDNS 恢复的路由语义相同。
    ProvisioningUrlSaveResult SaveTrustSetup(const ServerTrust& trust, uint16_t https_port,
                                             const std::string& connect_address,
                                             const std::string& request_id,
                                             const std::string& request_token);
    // 返回 AIoT 配对与云端主题使用的稳定设备标识。
    std::string GetDeviceKey();
    std::string GetClientId();
    std::string last_error() const;
    CloudDiagnosticCode diagnostic() const;
    CloudDiagnosticState diagnostic_state() const;

    static const char* DefaultProvisioningUrl();

    void SetBoardIdentityOverride(const BoardIdentity* identity);
    BoardIdentity EffectiveBoardIdentity() const;

private:
    bool CreateProvisioningBindingProof(const std::string& nonce, std::string& proof);
    bool RefreshAiot(DeviceCloudConfig& config,
                     const std::function<bool()>& can_continue = {},
                     int64_t deadline_ms = 0, bool allow_pairing = true,
                     bool* credentials_rejected = nullptr,
                     CloudDiagnosticCode* failure = nullptr);
    struct AiotRefreshContext;
    bool ExchangeAiotCredentials(AiotRefreshContext& context);
    bool PairAiotCredentials(AiotRefreshContext& context, const std::string& device_key,
                              const std::string& client_id, const std::string& firmware_version);
    bool ParseAiotCredentials(AiotRefreshContext& context);
    bool PersistAiotCredentials(AiotRefreshContext& context);
    bool RefreshWithDiscovery(DeviceCloudConfig& config);
    void SetError(const std::string& message,
                  CloudDiagnosticCode diagnostic = CloudDiagnosticCode::kRefreshFailed);
    void ObserveDiagnosticConfig(const DeviceCloudConfig& config);
    void PublishDiagnostic(CloudDiagnosticCode diagnostic) const;
    // All three require config_mutex_. SupersedeBindingLocked records a committed explicit
    // rebind or identity reset, next to its epoch advance. Uncertain persistence, a rejection
    // and a pending pairing are not proof of a successor binding and never call it.
    void AdvanceBindingEpochLocked();
    void SupersedeBindingLocked();
    uint32_t BindingStampLocked(const DeviceCloudConfig& config) const;
    // Serializes a definitive server rejection without allocating or reading NVS. Announce
    // eligibility is retired unless a proven later binding replaced the request's binding.
    // Returns whether the request still belongs to the current configuration, i.e. whether
    // the caller may report rejected credentials and start pairing.
    bool RetireRejectedBinding(uint32_t request_generation, uint32_t request_binding_revision);

    mutable std::recursive_mutex config_mutex_;
    std::mutex refresh_mutex_;
    uint32_t config_generation_ = 0;
    // Starts nonzero: a zero stamp means "no current binding".
    uint32_t binding_epoch_ = 1;
    bool binding_transition_ = false;
    // Set by a server rejection of the current identity for the rest of this boot. Every stamp
    // is 0 until a later credential transaction completes and persists (never persisted).
    bool binding_rejected_ = false;
    // Counts committed explicit rebinds and identity resets (SupersedeBindingLocked) only:
    // never a rejection, a route or transport refresh, a token rotation or uncertain
    // persistence. Load copies it beside the identity it reads, so a rejected request is
    // matched to its binding without a reread or an allocation.
    uint32_t binding_revision_ = 0;
    std::string last_error_;
    mutable CloudDiagnosticCode diagnostic_ = CloudDiagnosticCode::kUnconfigured;
    mutable uint32_t diagnostic_generation_ = 0;
    mutable bool diagnostic_initialized_ = false;
    mutable int64_t diagnostic_updated_at_ms_ = 0;
    mutable uint32_t diagnostic_revision_ = 0;
    std::string fresh_access_token_;
    CloudCredentialFreshness credential_freshness_;
    CloudCredentialRenewal credential_renewal_;
    const BoardIdentity* board_identity_override_ = nullptr;
};

}  // namespace rodakos
