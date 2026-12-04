#pragma once

#include "phone_os/device_cloud_config.h"
#include "phone_os/device_cloud_json.h"

#include <esp_http_client.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace rodakos {

inline constexpr char kCloudAiotBootstrapPath[] = "/api/v1/aiot/devices/bootstrap";

std::string CloudUrlOrigin(const std::string& url);
std::string CloudUrlHost(const std::string& origin);
std::string ResolveCloudApiUrl(const std::string& configured_url, const char* path);
std::string ResolveCloudAiotBootstrapUrl(const std::string& configured_url);
bool IsForbiddenLegacyProvisioningHost(const std::string& url);

// Stateful HTTP request runner with RAII client cleanup, cooperative cancellation/deadline
// enforcement, and immediate status_observer notification before body allocation/reads.
bool PerformCloudHttpRequest(const DeviceCloudConfig& cloud, const std::string& url,
                             esp_http_client_method_t method,
                             const std::string& body,
                             const std::string& bearer_token,
                             size_t max_response_bytes,
                             CloudHttpResponse& output,
                             std::string& error,
                             const std::function<bool()>& can_continue = {},
                             int64_t deadline_ms = 0,
                             const CloudResponseCodeObserver* status_observer = nullptr);

}  // namespace rodakos
