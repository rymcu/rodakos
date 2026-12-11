#pragma once

#include "phone_os/device_cloud_config.h"

#include <string>

namespace rodakos {

struct CloudAiotCommitResult {
    bool persisted = false;
    bool rollback_ok = true;
    std::string promoted_authority;
};

struct CloudProvisioningUrlCommitResult {
    ProvisioningUrlSaveResult save_result = ProvisioningUrlSaveResult::kFailedRolledBack;
    bool url_committed = false;
    bool rollback_failed = false;
    const char* error_message = nullptr;
};

// Stateless multi-namespace persistence and rollback transactions built on
// device_cloud_nvs. Caller holds DeviceCloudConfigService::config_mutex_.
CloudAiotCommitResult CommitCloudAiotCredentialsTransaction(
    const DeviceCloudConfig& previous, DeviceCloudConfig& candidate);

CloudProvisioningUrlCommitResult CommitCloudProvisioningUrlTransaction(
    const DeviceCloudConfig& previous, const std::string& provisioning_url,
    const DeviceCloudConfig& empty_config);

bool CommitCloudUnbindCleanupTransaction(const DeviceCloudConfig& current,
                                         DeviceCloudConfig& empty_out);

}  // namespace rodakos
