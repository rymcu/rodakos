#pragma once

#include "phone_os/cloud_diagnostic.h"
#include "phone_os/device_cloud_config.h"

#include <cJSON.h>

#include <memory>
#include <string>
#include <vector>

namespace rodakos {

struct CloudHttpResponse {
    int status_code = 0;
    std::string body;
    CloudDiagnosticCode failure = CloudDiagnosticCode::kNetworkUnavailable;
};

// Non-owning hook for the token request. It sees each HTTP status and each decoded numeric
// business code as soon as it is known, before any further fallible work on that response.
struct CloudResponseCodeObserver {
    void (*observe)(void* context, int code);
    void* context;
};

using CloudJsonTree = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;

// Decodes a token response into the same tree cJSON_Parse(body.c_str()) built, and reports
// whether that value spans the whole body apart from trailing JSON whitespace. Only a complete
// body may be classified as a rejection; the tree keeps its previous acceptance for the rest
// of the response flow.
CloudJsonTree ParseCloudTokenBody(const std::string& body, bool& complete);

// Tells the token observer about a business code only when the complete body carries exactly
// one of the rejection codes (401/403/404); a fractional, saturated or unclassified number does not.
void ObserveCloudTokenRejection(const cJSON* root, bool complete,
                                const CloudResponseCodeObserver* code_observer);

int CloudResponseBusinessCode(const CloudHttpResponse& response,
                              const CloudResponseCodeObserver* code_observer = nullptr);

cJSON* CloudResponseData(cJSON* root, std::string& error);

bool ParseCloudResponse(const CloudHttpResponse& response, cJSON*& root, cJSON*& data,
                        std::string& error,
                        const CloudResponseCodeObserver* code_observer = nullptr);

void AddCloudStringAlias(cJSON* object, const char* key, std::string& output);
void AddCloudIntAlias(cJSON* object, const char* key, int& output);
std::string CloudJsonToString(cJSON* root);
std::string SerializeCloudStringArray(const std::vector<std::string>& values);
std::vector<std::string> ParseCloudStringArray(const std::string& encoded);

// Decodes the MQTT, realtime voice, activation, and token lifetime descriptors from
// bootstrap/token JSON objects into `config` without touching NVS or service state.
bool DecodeCloudAiotCredentialsPayload(const cJSON* bootstrap_data,
                                       const cJSON* token_data,
                                       const std::string& origin,
                                       const std::string& fallback_mqtt_host,
                                       const std::string& fallback_device_key,
                                       DeviceCloudConfig& config,
                                       int& token_lifetime_seconds,
                                       std::string& error,
                                       CloudDiagnosticCode& diagnostic);

}  // namespace rodakos
