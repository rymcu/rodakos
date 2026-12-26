#include "phone_os/device_cloud_nvs.h"

#include "phone_os/device_cloud_json.h"
#include "phone_os/realtime_voice_contract.h"
#include "phone_os/resource_failure_injection.h"
#include "phone_os/server_trust.h"

#include <nvs.h>

#include <algorithm>
#include <cstdint>

namespace rodakos {
namespace {

constexpr const char* kCloudNamespace = "device_cloud";
constexpr const char* kRealtimeVoiceNamespace = "realtime_voice";
constexpr const char* kMqttNamespace = "unified_mqtt";
constexpr const char* kBoardNamespace = "board";
constexpr const char* kProvisioningUrlKey = "prov_url";
constexpr const char* kServerAuthorityKey = "server_auth";
constexpr const char* kServerPinnedKey = "server_pinned";
constexpr const char* kCachedAuthorityKey = "server_key";
constexpr char kRealtimeVoiceEndpointKey[] = "endpoint";
constexpr char kRealtimeVoiceProtocolVersionKey[] = "protocol_ver";
constexpr char kRealtimeVoiceDownlinkSampleRateKey[] = "downlink_hz";
constexpr char kRealtimeVoiceDownlinkFrameDurationKey[] = "downlink_ms";
constexpr char kRealtimeVoiceMaxAudioFrameKey[] = "max_audio_bytes";
constexpr char kRealtimeVoiceMaxControlKey[] = "max_ctrl_bytes";
constexpr char kRealtimeVoiceVadStrategiesKey[] = "vad_strategies";
constexpr char kRealtimeVoicePreferredVadStrategyKey[] = "preferred_vad";
constexpr char kRealtimeVoiceCaptionKey[] = "caption";
static_assert(sizeof(kRealtimeVoiceEndpointKey) <= NVS_KEY_NAME_MAX_SIZE &&
              sizeof(kRealtimeVoiceProtocolVersionKey) <= NVS_KEY_NAME_MAX_SIZE &&
              sizeof(kRealtimeVoiceDownlinkSampleRateKey) <= NVS_KEY_NAME_MAX_SIZE &&
              sizeof(kRealtimeVoiceDownlinkFrameDurationKey) <= NVS_KEY_NAME_MAX_SIZE &&
              sizeof(kRealtimeVoiceMaxAudioFrameKey) <= NVS_KEY_NAME_MAX_SIZE &&
              sizeof(kRealtimeVoiceMaxControlKey) <= NVS_KEY_NAME_MAX_SIZE &&
              sizeof(kRealtimeVoiceVadStrategiesKey) <= NVS_KEY_NAME_MAX_SIZE &&
              sizeof(kRealtimeVoicePreferredVadStrategyKey) <= NVS_KEY_NAME_MAX_SIZE &&
              sizeof(kRealtimeVoiceCaptionKey) <= NVS_KEY_NAME_MAX_SIZE,
              "Realtime voice NVS keys exceed the NVS name limit");
constexpr const char* kUuidKey = "uuid";
constexpr const char* kAiotSecretKey = "device_secret";
constexpr const char* kAiotTokenKey = "access_token";
constexpr const char* kAiotRegisteredKey = "registered";
constexpr const char* kAiotActivatedKey = "activated";
constexpr const char* kAiotPendingKey = "pending";
constexpr const char* kUnbindPendingKey = "unbind_pending";
constexpr const char* kUnbindAckKey = "unbind_ack";
constexpr const char* kPairingRequestIdKey = "pair_req_id";
constexpr const char* kPairingRequestTokenKey = "pair_req_token";
constexpr const char* kPairingCodeKey = "pair_code";
constexpr const char* kPairingExpiresAtKey = "pair_expires";
constexpr const char* kPairingStatusKey = "pair_status";
constexpr const char* kMqttProtocolVersionKey = "protocol_ver";
constexpr const char* kMqttBrokerAddressKey = "broker_address";
constexpr const char* kMqttBrokerPortKey = "broker_port";
constexpr const char* kMqttUsernameKey = "username";
constexpr const char* kMqttPasswordKey = "password";
constexpr const char* kMqttKeepaliveKey = "keepalive";
constexpr const char* kMqttDeviceKey = "device_key";
constexpr const char* kMqttHomeEnabledKey = "home_enabled";
constexpr const char* kMqttHttpBaseUrlKey = "http_base_url";
constexpr const char* kMqttTelemetryTopicKey = "telemetry";
constexpr const char* kMqttShadowReportTopicKey = "shadow_report";
constexpr const char* kMqttShadowDesiredTopicKey = "shadow_desired";
constexpr const char* kMqttOtaNotifyTopicKey = "ota_notify";
constexpr const char* kMqttOtaProgressTopicKey = "ota_progress";
constexpr const char* kMqttCommandsTopicKey = "commands";
constexpr const char* kMqttPcStatusTopicKey = "pc_status";
constexpr const char* kMqttInboxChangedTopicKey = "inbox_changed";
constexpr const char* kMqttHomePrefixTopicKey = "home_prefix";

constexpr int kDefaultMqttBrokerPort = 1883;
constexpr int kDefaultMqttKeepalive = 240;

int NormalizeRealtimeVoiceSampleRate(int value) {
    return (value == 8000 || value == 12000 || value == 16000 || value == 24000 ||
            value == 48000)
               ? value
               : 24000;
}

int NormalizeRealtimeVoiceFrameDuration(int value) {
    return IsSupportedRealtimeVoiceFrameDuration(value) ? value : 60;
}

void FillMqttTopicFallbacks(DeviceCloudConfig& config) {
    if (config.mqtt_device_key.empty()) {
        return;
    }
    const std::string prefix = "devices/" + config.mqtt_device_key;
    if (config.mqtt_topic_telemetry.empty()) {
        config.mqtt_topic_telemetry = prefix + "/telemetry";
    }
    if (config.mqtt_topic_shadow_report.empty()) {
        config.mqtt_topic_shadow_report = prefix + "/shadow/report";
    }
    if (config.mqtt_topic_shadow_desired.empty()) {
        config.mqtt_topic_shadow_desired = prefix + "/shadow/desired";
    }
    if (config.mqtt_topic_ota_notify.empty()) {
        config.mqtt_topic_ota_notify = prefix + "/ota/notify";
    }
    if (config.mqtt_topic_ota_progress.empty()) {
        config.mqtt_topic_ota_progress = prefix + "/ota/progress";
    }
    if (config.mqtt_topic_commands.empty()) {
        config.mqtt_topic_commands = prefix + "/commands/+";
    }
    if (config.mqtt_topic_pc_status.empty()) {
        config.mqtt_topic_pc_status = prefix + "/pc_status";
    }
}

}  // namespace

void ResetCloudMqttConfig(DeviceCloudConfig& config) {
    config.mqtt_protocol_version = 1;
    config.mqtt_broker_address.clear();
    config.mqtt_broker_port = kDefaultMqttBrokerPort;
    config.mqtt_username.clear();
    config.mqtt_password.clear();
    config.mqtt_keepalive = kDefaultMqttKeepalive;
    config.mqtt_device_key.clear();
    config.mqtt_home_enabled = false;
    config.mqtt_http_base_url.clear();
    config.mqtt_topic_telemetry.clear();
    config.mqtt_topic_shadow_report.clear();
    config.mqtt_topic_shadow_desired.clear();
    config.mqtt_topic_ota_notify.clear();
    config.mqtt_topic_ota_progress.clear();
    config.mqtt_topic_commands.clear();
    config.mqtt_topic_pc_status.clear();
    config.mqtt_topic_inbox_changed.clear();
    config.mqtt_topic_home_prefix.clear();
    config.has_mqtt_config = false;
    config.has_aiot_config = false;
}

void ResetCloudAiotCredentials(DeviceCloudConfig& config) {
    config.aiot_access_token.clear();
    config.aiot_registered = false;
    config.aiot_activated = false;
    config.aiot_pending = false;
    config.has_aiot_config = false;
}

void ResetCloudPairingRequest(DeviceCloudConfig& config) {
    config.pairing_request_id.clear();
    config.pairing_request_token.clear();
    config.pairing_code.clear();
    config.pairing_expires_at.clear();
    config.pairing_status.clear();
    config.has_pairing_request = false;
}

bool HasCompleteCloudAiotConfig(const DeviceCloudConfig& config) {
    return !config.aiot_device_secret.empty() &&
           !config.aiot_access_token.empty() &&
           config.aiot_registered && config.aiot_activated &&
           !config.aiot_pending && config.has_mqtt_config;
}

void FinalizeCloudMqttConfig(DeviceCloudConfig& config) {
    if (config.mqtt_protocol_version <= 0) {
        config.mqtt_protocol_version = 1;
    }
    if (config.mqtt_broker_port <= 0 || config.mqtt_broker_port > 65535) {
        config.mqtt_broker_port = kDefaultMqttBrokerPort;
    }
    if (config.mqtt_keepalive <= 0) {
        config.mqtt_keepalive = kDefaultMqttKeepalive;
    }
    FillMqttTopicFallbacks(config);
    config.has_mqtt_config = !config.mqtt_broker_address.empty() &&
                             !config.mqtt_username.empty() &&
                             !config.mqtt_password.empty() &&
                             !config.mqtt_device_key.empty();
}

bool PersistCloudAiotIdentity(const DeviceCloudConfig& config) {
    Settings settings(kCloudNamespace, true);
    // Separate full expressions let temporary NVS keys release their stack slots.
    bool written = settings.SetString(kAiotSecretKey, config.aiot_device_secret);
    written = written && settings.SetString(kAiotTokenKey, config.aiot_access_token);
    written = written && settings.SetBool(kAiotRegisteredKey, config.aiot_registered);
    written = written && settings.SetBool(kAiotActivatedKey, config.aiot_activated);
    written = written && settings.SetBool(kAiotPendingKey, config.aiot_pending);
    written = written && settings.SetBool(kUnbindPendingKey, config.unbind_pending);
    written = written && settings.SetBool(kUnbindAckKey, config.unbind_server_acknowledged);
    written = written && settings.SetString(kPairingRequestIdKey, config.pairing_request_id);
    written = written && settings.SetString(kPairingRequestTokenKey, config.pairing_request_token);
    written = written && settings.SetString(kPairingCodeKey, config.pairing_code);
    written = written && settings.SetString(kPairingExpiresAtKey, config.pairing_expires_at);
    written = written && settings.SetString(kPairingStatusKey, config.pairing_status);
    if (!written || !settings.Commit()) {
        (void)settings.Commit();
        return false;
    }
    return true;
}

bool PersistCloudRealtimeVoiceConfig(const DeviceCloudConfig& config) {
    Settings settings(kRealtimeVoiceNamespace, true);
    // Separate full expressions let temporary NVS keys release their stack slots.
    bool written = settings.SetString(kRealtimeVoiceEndpointKey, config.realtime_voice_url);
    written = written && settings.SetInt(kRealtimeVoiceProtocolVersionKey,
                                         config.realtime_voice_protocol_version);
    written = written && settings.SetInt(kRealtimeVoiceDownlinkSampleRateKey,
                                         config.realtime_voice_downlink_sample_rate_hz);
    written = written && settings.SetInt(kRealtimeVoiceDownlinkFrameDurationKey,
                                         config.realtime_voice_downlink_frame_duration_ms);
    written = written && settings.SetInt(kRealtimeVoiceMaxAudioFrameKey,
                                         static_cast<int32_t>(config.realtime_voice_max_audio_frame_bytes));
    written = written && settings.SetInt(kRealtimeVoiceMaxControlKey,
                                         static_cast<int32_t>(config.realtime_voice_max_control_bytes));
    written = written && settings.SetString(kRealtimeVoiceVadStrategiesKey,
                                            SerializeCloudStringArray(config.realtime_voice_vad_strategies));
    written = written && settings.SetString(kRealtimeVoicePreferredVadStrategyKey,
                                            config.realtime_voice_preferred_vad_strategy);
    written = written && settings.SetBool(kRealtimeVoiceCaptionKey, config.realtime_voice_caption);
    if (!written || !settings.Commit()) {
        // NVSHandleSimple may have applied an earlier field before reporting
        // an error. Mark the handle settled before the destructor and let the
        // caller restore its snapshot through a fresh handle.
        (void)settings.Commit();
        return false;
    }
    return true;
}

bool PersistCloudMqttConfig(const DeviceCloudConfig& config) {
    Settings settings(kMqttNamespace, true);
    // Separate full expressions let temporary NVS keys release their stack slots.
    bool written = settings.SetString(kCachedAuthorityKey,
                                      ServerAuthorityKey({config.provisioning_url, config.server_trust,
                                                          false, config.server_connect_address}));
    written = written && settings.SetInt(kMqttProtocolVersionKey, config.mqtt_protocol_version);
    written = written && settings.SetString(kMqttBrokerAddressKey, config.mqtt_broker_address);
    written = written && settings.SetInt(kMqttBrokerPortKey, config.mqtt_broker_port);
    written = written && settings.SetString(kMqttUsernameKey, config.mqtt_username);
    written = written && settings.SetString(kMqttPasswordKey, config.mqtt_password);
    written = written && settings.SetInt(kMqttKeepaliveKey, config.mqtt_keepalive);
    written = written && settings.SetString(kMqttDeviceKey, config.mqtt_device_key);
    written = written && settings.SetBool(kMqttHomeEnabledKey, config.mqtt_home_enabled);
    written = written && settings.SetString(kMqttHttpBaseUrlKey, config.mqtt_http_base_url);
    written = written && settings.SetString(kMqttTelemetryTopicKey, config.mqtt_topic_telemetry);
    written = written && settings.SetString(kMqttShadowReportTopicKey, config.mqtt_topic_shadow_report);
    written = written && settings.SetString(kMqttShadowDesiredTopicKey, config.mqtt_topic_shadow_desired);
    written = written && settings.SetString(kMqttOtaNotifyTopicKey, config.mqtt_topic_ota_notify);
    written = written && settings.SetString(kMqttOtaProgressTopicKey, config.mqtt_topic_ota_progress);
    written = written && settings.SetString(kMqttCommandsTopicKey, config.mqtt_topic_commands);
    written = written && settings.SetString(kMqttPcStatusTopicKey, config.mqtt_topic_pc_status);
    written = written && settings.SetString(kMqttInboxChangedTopicKey, config.mqtt_topic_inbox_changed);
    written = written && settings.SetString(kMqttHomePrefixTopicKey, config.mqtt_topic_home_prefix);
    // Release test: the MQTT keys are already on flash, but the save reports failure, so the
    // caller must restore its whole snapshot (ESP-IDF 6 NVS writes on nvs_set_*).
    if (written && FailResource(ResourceFailure::kCloudPersist)) {
        written = false;
    }
    if (!written || !settings.Commit()) {
        (void)settings.Commit();
        return false;
    }
    return true;
}

void LoadCloudPersistedConfig(DeviceCloudConfig& config) {
    Settings cloud_settings(kCloudNamespace, false);
    config.aiot_device_secret = cloud_settings.GetString(kAiotSecretKey, "");
    config.aiot_access_token = cloud_settings.GetString(kAiotTokenKey, "");
    config.aiot_registered = cloud_settings.GetBool(kAiotRegisteredKey, false);
    config.aiot_activated = cloud_settings.GetBool(kAiotActivatedKey, false);
    config.aiot_pending = cloud_settings.GetBool(kAiotPendingKey, false);
    config.unbind_pending = cloud_settings.GetBool(kUnbindPendingKey, false);
    config.unbind_server_acknowledged = cloud_settings.GetBool(kUnbindAckKey, false);
    config.pairing_request_id = cloud_settings.GetString(kPairingRequestIdKey, "");
    config.pairing_request_token = cloud_settings.GetString(kPairingRequestTokenKey, "");
    config.pairing_code = cloud_settings.GetString(kPairingCodeKey, "");
    config.pairing_expires_at = cloud_settings.GetString(kPairingExpiresAtKey, "");
    config.pairing_status = cloud_settings.GetString(kPairingStatusKey, "");
    config.has_pairing_request = !config.pairing_request_id.empty() &&
                                 !config.pairing_request_token.empty() &&
                                 !config.pairing_code.empty();
    config.provisioning_url = cloud_settings.GetString(kProvisioningUrlKey, "");
    if (config.provisioning_url.empty()) {
        config.provisioning_url = kDefaultCloudProvisioningUrl;
    }

    config.server_trust = {};
    config.server_connect_address.clear();
    config.server_trust_error = false;
    config.server_trust_pending = false;
    config.server_requires_bound_identity = false;
    config.server_authority_record.clear();
    const auto authority_status = cloud_settings.ReadString(
        kServerAuthorityKey, config.server_authority_record, kServerAuthorityMaxRecordBytes);
    bool pin_required = false;
    const auto pin_status = cloud_settings.ReadBool(kServerPinnedKey, pin_required);
    if (pin_status != SettingsBoolReadStatus::kOk &&
        pin_status != SettingsBoolReadStatus::kNotFound) config.server_trust_error = true;
    if (pin_required && authority_status == SettingsStringReadStatus::kNotFound) {
        config.server_trust_error = true;
    }
    if (authority_status != SettingsStringReadStatus::kNotFound) {
        ServerAuthority authority;
        std::string error;
        config.server_trust_error = config.server_trust_error ||
            authority_status != SettingsStringReadStatus::kOk ||
            !DecodeServerAuthority(config.server_authority_record, authority, error);
        if (!config.server_trust_error) {
            config.server_trust_pending = !authority.pending.trust.empty();
            const auto& endpoint = config.server_trust_pending ? authority.pending : authority.active;
            config.server_trust = endpoint.trust;
            config.server_connect_address = endpoint.connect_address;
            config.provisioning_url = endpoint.bootstrap_url;
            config.server_requires_bound_identity = endpoint.requires_bound_identity;
            const auto secret_status = cloud_settings.ReadString(
                kAiotSecretKey, config.aiot_device_secret, 512);
            const auto registered_status = cloud_settings.ReadBool(kAiotRegisteredKey,
                                                                   config.aiot_registered);
            const auto activated_status = cloud_settings.ReadBool(kAiotActivatedKey,
                                                                  config.aiot_activated);
            const auto readable_string = secret_status == SettingsStringReadStatus::kOk ||
                (!endpoint.requires_bound_identity && secret_status == SettingsStringReadStatus::kNotFound);
            const auto readable_bool = [&](SettingsBoolReadStatus status) {
                return status == SettingsBoolReadStatus::kOk ||
                    (!endpoint.requires_bound_identity && status == SettingsBoolReadStatus::kNotFound);
            };
            config.server_trust_error = !readable_string || !readable_bool(registered_status) ||
                !readable_bool(activated_status) ||
                (endpoint.requires_bound_identity && (config.aiot_device_secret.empty() ||
                 !config.aiot_registered || !config.aiot_activated));
            const auto read_transaction_flag = [&](const char* key, bool& value) {
                const auto status = cloud_settings.ReadBool(key, value);
                if (status != SettingsBoolReadStatus::kOk &&
                    !(authority.active.trust.empty() &&
                      status == SettingsBoolReadStatus::kNotFound)) {
                    config.server_trust_error = true;
                }
            };
            read_transaction_flag(kAiotPendingKey, config.aiot_pending);
            read_transaction_flag(kUnbindPendingKey, config.unbind_pending);
            read_transaction_flag(kUnbindAckKey, config.unbind_server_acknowledged);
        }
    }

    Settings realtime_voice_settings(kRealtimeVoiceNamespace, false);
    config.realtime_voice_url =
        realtime_voice_settings.GetString(kRealtimeVoiceEndpointKey, "");
    config.realtime_voice_protocol_version = realtime_voice_settings.GetInt(
        kRealtimeVoiceProtocolVersionKey, kRodakRealtimeVoiceProtocolVersion);
    config.realtime_voice_downlink_sample_rate_hz = realtime_voice_settings.GetInt(
        kRealtimeVoiceDownlinkSampleRateKey, 24000);
    config.realtime_voice_downlink_frame_duration_ms = realtime_voice_settings.GetInt(
        kRealtimeVoiceDownlinkFrameDurationKey, 60);
    config.realtime_voice_downlink_sample_rate_hz = NormalizeRealtimeVoiceSampleRate(
        config.realtime_voice_downlink_sample_rate_hz);
    config.realtime_voice_downlink_frame_duration_ms = NormalizeRealtimeVoiceFrameDuration(
        config.realtime_voice_downlink_frame_duration_ms);
    config.realtime_voice_max_audio_frame_bytes = static_cast<size_t>(
        std::clamp<int32_t>(realtime_voice_settings.GetInt(kRealtimeVoiceMaxAudioFrameKey, 8192),
                            1, 64 * 1024));
    config.realtime_voice_max_control_bytes = static_cast<size_t>(
        std::clamp<int32_t>(realtime_voice_settings.GetInt(kRealtimeVoiceMaxControlKey, 64 * 1024),
                            1, 256 * 1024));
    config.realtime_voice_vad_strategies = ParseCloudStringArray(
        realtime_voice_settings.GetString(kRealtimeVoiceVadStrategiesKey, "[]"));
    config.realtime_voice_preferred_vad_strategy = realtime_voice_settings.GetString(
        kRealtimeVoicePreferredVadStrategyKey, kRealtimeVoiceVadServerAuthoritative);
    config.realtime_voice_caption = realtime_voice_settings.GetBool(kRealtimeVoiceCaptionKey, false);
    if (!IsRealtimeVoiceVadStrategy(config.realtime_voice_preferred_vad_strategy)) {
        config.realtime_voice_preferred_vad_strategy = kRealtimeVoiceVadServerAuthoritative;
    }
    config.realtime_voice_vad_strategies.erase(
        std::remove_if(config.realtime_voice_vad_strategies.begin(),
                       config.realtime_voice_vad_strategies.end(),
                       [](const std::string& value) {
                           return !IsRealtimeVoiceVadStrategy(value);
                       }),
        config.realtime_voice_vad_strategies.end());
    if (config.realtime_voice_vad_strategies.empty() ||
        std::find(config.realtime_voice_vad_strategies.begin(),
                  config.realtime_voice_vad_strategies.end(),
                  config.realtime_voice_preferred_vad_strategy) ==
            config.realtime_voice_vad_strategies.end()) {
        config.realtime_voice_vad_strategies.clear();
        config.realtime_voice_preferred_vad_strategy = kRealtimeVoiceVadServerAuthoritative;
    }
    if (config.realtime_voice_protocol_version <= 0) {
        config.realtime_voice_protocol_version = kRodakRealtimeVoiceProtocolVersion;
    }

    ResetCloudMqttConfig(config);
    Settings mqtt_settings(kMqttNamespace, false);
    config.mqtt_protocol_version = mqtt_settings.GetInt(kMqttProtocolVersionKey, 1);
    config.mqtt_broker_address = mqtt_settings.GetString(kMqttBrokerAddressKey, "");
    config.mqtt_broker_port = mqtt_settings.GetInt(kMqttBrokerPortKey, kDefaultMqttBrokerPort);
    config.mqtt_username = mqtt_settings.GetString(kMqttUsernameKey, "");
    config.mqtt_password = mqtt_settings.GetString(kMqttPasswordKey, "");
    config.mqtt_keepalive = mqtt_settings.GetInt(kMqttKeepaliveKey, kDefaultMqttKeepalive);
    config.mqtt_device_key = mqtt_settings.GetString(kMqttDeviceKey, "");
    config.mqtt_home_enabled = mqtt_settings.GetBool(kMqttHomeEnabledKey, false);
    config.mqtt_http_base_url = mqtt_settings.GetString(kMqttHttpBaseUrlKey, "");
    config.mqtt_topic_telemetry = mqtt_settings.GetString(kMqttTelemetryTopicKey, "");
    config.mqtt_topic_shadow_report = mqtt_settings.GetString(kMqttShadowReportTopicKey, "");
    config.mqtt_topic_shadow_desired = mqtt_settings.GetString(kMqttShadowDesiredTopicKey, "");
    config.mqtt_topic_ota_notify = mqtt_settings.GetString(kMqttOtaNotifyTopicKey, "");
    config.mqtt_topic_ota_progress = mqtt_settings.GetString(kMqttOtaProgressTopicKey, "");
    config.mqtt_topic_commands = mqtt_settings.GetString(kMqttCommandsTopicKey, "");
    config.mqtt_topic_pc_status = mqtt_settings.GetString(kMqttPcStatusTopicKey, "");
    config.mqtt_topic_inbox_changed = mqtt_settings.GetString(kMqttInboxChangedTopicKey, "");
    config.mqtt_topic_home_prefix = mqtt_settings.GetString(kMqttHomePrefixTopicKey, "");
    FinalizeCloudMqttConfig(config);
    // A pending AIoT transaction may have written a new MQTT namespace before
    // power was lost. Do not let a boot-time service consume that candidate;
    // the next refresh must establish a complete pair again.
    if (config.aiot_pending) {
        config.has_mqtt_config = false;
        // A partially committed pairing or unbind transaction must fail
        // closed across every cloud transport.
    }
    if (!config.server_trust.empty()) {
        std::string cached_authority;
        const auto cache_status = mqtt_settings.ReadString(kCachedAuthorityKey, cached_authority, 512);
        const bool matching_cache = cache_status == SettingsStringReadStatus::kOk &&
            cached_authority == ServerAuthorityKey({config.provisioning_url, config.server_trust,
                                                    false, config.server_connect_address});
        if (!matching_cache || config.server_trust_pending ||
            config.mqtt_broker_address != config.server_trust.tls_name ||
            ServerTrustUrlOrigin(config.mqtt_http_base_url) !=
                ServerTrustUrlOrigin(config.provisioning_url)) config.has_mqtt_config = false;
        if (!config.realtime_voice_url.empty() &&
            !IsServerTrustVoiceDestination(config.server_trust, config.provisioning_url,
                                           config.realtime_voice_url)) {
            config.realtime_voice_url.clear();
        }
    }
    if (config.server_trust_error) config.has_mqtt_config = false;
    config.has_aiot_config = HasCompleteCloudAiotConfig(config);
    config.has_realtime_voice_config = config.has_aiot_config &&
                                       !config.realtime_voice_url.empty();
}

bool WriteCloudServerAuthorityRecord(const std::string& record) {
    Settings settings(kCloudNamespace, true);
    const bool saved = settings.SetString(kServerAuthorityKey, record) && settings.Commit();
    if (!saved) (void)settings.Commit();
    return saved;
}

bool WriteCloudPinnedServerAuthorityRecord(const std::string& record) {
    Settings settings(kCloudNamespace, true);
    // The latch is deliberately committed first: interruption cannot make
    // a missing/corrupt authority silently fall back to legacy plaintext.
    const bool saved = settings.SetBool(kServerPinnedKey, true) && settings.Commit() &&
                       settings.SetString(kServerAuthorityKey, record) && settings.Commit();
    if (!saved) (void)settings.Commit();
    return saved;
}

bool WriteCloudProvisioningUrl(const std::string& url) {
    Settings settings(kCloudNamespace, true);
    const bool saved = settings.SetString(kProvisioningUrlKey, url) && settings.Commit();
    if (!saved) (void)settings.Commit();
    return saved;
}

SettingsStringReadStatus ReadCloudDeviceSecret(std::string& secret) {
    Settings settings(kCloudNamespace, false);
    return settings.ReadString(kAiotSecretKey, secret, 512);
}

bool WriteCloudDeviceSecret(const std::string& secret) {
    Settings settings(kCloudNamespace, true);
    const bool saved = settings.SetString(kAiotSecretKey, secret) && settings.Commit();
    if (!saved) (void)settings.Commit();
    return saved;
}

bool ReadCloudIdentityMarkers(bool& registered, bool& activated) {
    Settings identity(kCloudNamespace, false);
    const auto registered_status = identity.ReadBool(kAiotRegisteredKey, registered);
    const auto activated_status = identity.ReadBool(kAiotActivatedKey, activated);
    const auto readable = [](SettingsBoolReadStatus status) {
        return status == SettingsBoolReadStatus::kOk || status == SettingsBoolReadStatus::kNotFound;
    };
    return readable(registered_status) && readable(activated_status);
}

bool ReadCloudUnbindPending() {
    Settings settings(kCloudNamespace, false);
    bool unbind_pending = false;
    return settings.ReadBool(kUnbindPendingKey, unbind_pending) == SettingsBoolReadStatus::kOk &&
           unbind_pending;
}

std::string ReadOrCreateCloudBoardUuid(const std::function<std::string()>& generator) {
    Settings settings(kBoardNamespace, true);
    std::string uuid = settings.GetString(kUuidKey, "");
    if (uuid.empty() && generator) {
        uuid = generator();
        settings.SetString(kUuidKey, uuid);
    }
    return uuid;
}

}  // namespace rodakos
