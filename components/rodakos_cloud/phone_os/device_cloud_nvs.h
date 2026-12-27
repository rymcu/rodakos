#pragma once

#include "phone_os/device_cloud_config.h"
#include "settings.h"

#include <functional>
#include <string>

namespace rodakos {

// Deployments should provision an explicit Rodak server URL. This reserved
// canonical placeholder deliberately does not point at a legacy service.
inline constexpr char kDefaultCloudProvisioningUrl[] =
    "https://api.rodak.local/api/v1/aiot/devices/bootstrap";

// Stateless NVS read/write primitives for the device_cloud, realtime_voice,
// unified_mqtt, and board namespaces. These functions own no locks and cache
// no state; DeviceCloudConfigService serializes calls under config_mutex_.
void ResetCloudMqttConfig(DeviceCloudConfig& config);
void ResetCloudAiotCredentials(DeviceCloudConfig& config);
void ResetCloudPairingRequest(DeviceCloudConfig& config);
bool HasCompleteCloudAiotConfig(const DeviceCloudConfig& config);
void FinalizeCloudMqttConfig(DeviceCloudConfig& config);

void LoadCloudPersistedConfig(DeviceCloudConfig& config);
bool PersistCloudAiotIdentity(const DeviceCloudConfig& config);
bool PersistCloudRealtimeVoiceConfig(const DeviceCloudConfig& config);
bool PersistCloudMqttConfig(const DeviceCloudConfig& config);

bool WriteCloudServerAuthorityRecord(const std::string& record);
bool WriteCloudPinnedServerAuthorityRecord(const std::string& record);
bool WriteCloudProvisioningUrl(const std::string& url);

SettingsStringReadStatus ReadCloudDeviceSecret(std::string& secret);
bool WriteCloudDeviceSecret(const std::string& secret);
bool ReadCloudIdentityMarkers(bool& registered, bool& activated);
bool ReadCloudUnbindPending();
std::string ReadOrCreateCloudBoardUuid(const std::function<std::string()>& generator);

}  // namespace rodakos
