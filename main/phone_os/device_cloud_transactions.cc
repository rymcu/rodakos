#include "phone_os/device_cloud_transactions.h"

#include "phone_os/device_cloud_nvs.h"
#include "phone_os/server_trust.h"

#include <esp_log.h>

namespace rodakos {
namespace {
constexpr const char* TAG = "DeviceCloud";
}  // namespace

CloudAiotCommitResult CommitCloudAiotCredentialsTransaction(
    const DeviceCloudConfig& previous, DeviceCloudConfig& candidate) {
    CloudAiotCommitResult result;
    bool authority_ready = true;
    if (!candidate.server_trust.empty()) {
        ServerAuthority authority;
        authority.active = {candidate.provisioning_url, candidate.server_trust, true,
                            candidate.server_connect_address};
        authority_ready = EncodeServerAuthority(authority, result.promoted_authority);
    }

    // Mark the candidate incomplete until both namespaces have committed and
    // the pending marker is cleared below. A reset between writes is rejected by Load().
    candidate.aiot_pending = true;
    const bool aiot_saved = authority_ready && PersistCloudAiotIdentity(candidate);
    const bool mqtt_saved = aiot_saved && PersistCloudMqttConfig(candidate);
    if (aiot_saved && mqtt_saved) {
        candidate.aiot_pending = false;
        const bool realtime_voice_saved = PersistCloudRealtimeVoiceConfig(candidate);
        if (realtime_voice_saved) {
            bool authority_saved = true;
            if (!candidate.server_trust.empty()) {
                authority_saved = WriteCloudServerAuthorityRecord(result.promoted_authority);
            }
            result.persisted = authority_saved && PersistCloudAiotIdentity(candidate);
        }
    }

    if (!result.persisted) {
        bool authority_restored = true;
        if (!previous.server_authority_record.empty()) {
            authority_restored = WriteCloudServerAuthorityRecord(previous.server_authority_record);
        }
        const bool realtime_voice_restored = PersistCloudRealtimeVoiceConfig(previous);
        const bool aiot_restored = PersistCloudAiotIdentity(previous);
        const bool mqtt_restored = PersistCloudMqttConfig(previous);
        result.rollback_ok =
            authority_restored && realtime_voice_restored && aiot_restored && mqtt_restored;
        if (!result.rollback_ok) {
            ESP_LOGE(TAG, "Failed to restore cloud credentials after AIoT transaction failure");
        }
    }
    return result;
}

CloudProvisioningUrlCommitResult CommitCloudProvisioningUrlTransaction(
    const DeviceCloudConfig& previous, const std::string& provisioning_url,
    const DeviceCloudConfig& empty_config) {
    CloudProvisioningUrlCommitResult result;
    const bool url_saved = WriteCloudProvisioningUrl(provisioning_url);
    if (!url_saved) {
        const bool url_restored = WriteCloudProvisioningUrl(previous.provisioning_url);
        if (!url_restored) {
            ESP_LOGE(TAG, "Failed to restore provisioning URL after write failure");
            result.rollback_failed = true;
        }
        result.error_message = "Failed to persist provisioning URL";
        result.save_result = ClassifyProvisioningUrlSaveFailure(url_restored, true, true);
        return result;
    }

    result.url_committed = true;
    const bool realtime_voice_cleared = PersistCloudRealtimeVoiceConfig(empty_config);
    const bool aiot_cleared = realtime_voice_cleared && PersistCloudAiotIdentity(empty_config);
    const bool mqtt_cleared = aiot_cleared && PersistCloudMqttConfig(empty_config);
    if (!mqtt_cleared) {
        const bool url_restored = WriteCloudProvisioningUrl(previous.provisioning_url);
        const bool realtime_voice_restored = PersistCloudRealtimeVoiceConfig(previous);
        const bool aiot_restored = PersistCloudAiotIdentity(previous);
        const bool mqtt_restored = PersistCloudMqttConfig(previous);
        if (!url_restored || !realtime_voice_restored || !aiot_restored || !mqtt_restored) {
            ESP_LOGE(TAG, "Failed to restore device cloud config after credential invalidation error");
            result.rollback_failed = true;
        }
        result.error_message = "Failed to invalidate cached device cloud credentials";
        result.save_result = ClassifyProvisioningUrlSaveFailure(
            url_restored, realtime_voice_restored && aiot_restored, mqtt_restored);
        return result;
    }

    result.save_result = ProvisioningUrlSaveResult::kSaved;
    return result;
}

bool CommitCloudUnbindCleanupTransaction(const DeviceCloudConfig& current,
                                         DeviceCloudConfig& empty_out) {
    empty_out = DeviceCloudConfig{};
    empty_out.provisioning_url = current.provisioning_url;
    empty_out.server_trust = current.server_trust;
    empty_out.server_connect_address = current.server_connect_address;
    empty_out.server_authority_record = current.server_authority_record;
    empty_out.realtime_voice_protocol_version = 1;
    ResetCloudMqttConfig(empty_out);
    ResetCloudAiotCredentials(empty_out);
    ResetCloudPairingRequest(empty_out);
    // Make a reset during multi-namespace cleanup fail closed. Load() rejects
    // every cloud credential while this marker remains set.
    empty_out.aiot_pending = true;
    empty_out.unbind_pending = true;
    empty_out.unbind_server_acknowledged = true;

    const bool aiot_invalidated = PersistCloudAiotIdentity(empty_out);
    const bool mqtt_cleared = aiot_invalidated && PersistCloudMqttConfig(empty_out);
    const bool realtime_voice_cleared =
        mqtt_cleared && PersistCloudRealtimeVoiceConfig(empty_out);
    if (!realtime_voice_cleared) {
        return false;
    }

    bool authority_saved = true;
    if (!current.server_trust.empty()) {
        ServerAuthority authority;
        authority.active = {current.provisioning_url, current.server_trust, false,
                            current.server_connect_address};
        std::string record;
        authority_saved = EncodeServerAuthority(authority, record);
        if (authority_saved) {
            authority_saved = WriteCloudServerAuthorityRecord(record);
        }
        if (authority_saved) empty_out.server_authority_record = record;
    }
    empty_out.aiot_pending = false;
    empty_out.unbind_pending = false;
    empty_out.unbind_server_acknowledged = false;
    return authority_saved && PersistCloudAiotIdentity(empty_out);
}

}  // namespace rodakos
