#include "phone_os/device_cloud_config.h"
#include "phone_os/device_pairing_policy.h"
#include "phone_os/resource_failure_injection.h"
#include "phone_os/device_pairing_protocol.h"
#include "phone_os/realtime_voice_contract.h"
#include "phone_os/serial_provisioning_protocol.h"
#include "phone_os/serial_provisioning_binding.h"
#include "phone_os/server_trust_transport.h"

#include "settings.h"

#include <cJSON.h>
#include <esp_app_desc.h>
#include <esp_chip_info.h>
#include <esp_crt_bundle.h>
#include <esp_err.h>
#include <esp_flash.h>
#include <esp_heap_caps.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_mac.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_random.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <tuple>
#include <utility>
#include <vector>

namespace rodakos {
namespace {
constexpr const char* TAG = "DeviceCloud";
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
// Deployments should provision an explicit Rodak server URL. This reserved
// canonical placeholder deliberately does not point at a legacy service.
constexpr const char* kDefaultProvisioningUrl =
    "https://api.rodak.local/api/v1/aiot/devices/bootstrap";
constexpr int kDefaultMqttBrokerPort = 1883;

int NormalizeRealtimeVoiceSampleRate(int value) {
    return (value == 8000 || value == 12000 || value == 16000 || value == 24000 ||
            value == 48000)
               ? value
               : 24000;
}

int NormalizeRealtimeVoiceFrameDuration(int value) {
    return IsSupportedRealtimeVoiceFrameDuration(value) ? value : 60;
}
constexpr int kDefaultMqttKeepalive = 240;
constexpr int kProvisioningTimeoutMs = 10000;
constexpr size_t kMaxAiotResponseBytes = 16384;

constexpr const char* kAiotBootstrapPath = "/api/v1/aiot/devices/bootstrap";
constexpr const char* kAiotTokenPath = "/api/v1/aiot/devices/auth/token";
constexpr const char* kAiotBindingRequestPath = "/api/v1/aiot/devices/binding/request";
constexpr const char* kAiotBindingStatusPrefix =
    "/api/v1/aiot/devices/binding/requests/";
constexpr const char* kAiotUnbindPath = "/api/v1/aiot/devices/binding/unbind";

struct HttpResponse {
    int status_code = 0;
    std::string body;
    CloudDiagnosticCode failure = CloudDiagnosticCode::kNetworkUnavailable;
};

// Non-owning hook for the token request. It sees each HTTP status and each decoded numeric
// business code as soon as it is known, before any further fallible work on that response.
struct ResponseCodeObserver {
    void (*observe)(void* context, int code);
    void* context;
};

using JsonTree = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;

bool IsJsonWhitespace(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r';
}

// Decodes a token response into the same tree cJSON_Parse(body.c_str()) built, and reports
// whether that value spans the whole body apart from trailing JSON whitespace. Only a complete
// body may be classified as a rejection; the tree keeps its previous acceptance for the rest
// of the response flow. cJSON skips every byte up to 0x20 as whitespace, so a complete body
// also carries no raw control byte other than JSON whitespace.
JsonTree ParseTokenBody(const std::string& body, bool& complete) {
    complete = false;
    const char* parse_end = nullptr;
    JsonTree root(cJSON_ParseWithLengthOpts(body.data(), body.size(), &parse_end, 0),
                  &cJSON_Delete);
    if (!root) return root;
    const char* const begin = body.data();
    const char* const end = begin + body.size();
    if (parse_end == nullptr || parse_end < begin || parse_end > end) {
        root.reset();
        return root;
    }
    const size_t nul = body.find('\0');
    if (nul != std::string::npos) {
        // cJSON_Parse stopped at the first NUL, so a value reaching past it never decoded.
        if (parse_end > begin + nul) root.reset();
        return root;
    }
    complete = std::all_of(parse_end, end, IsJsonWhitespace) &&
               std::none_of(begin, end, [](char ch) {
                   return static_cast<unsigned char>(ch) < 0x20 && !IsJsonWhitespace(ch);
               });
    return root;
}

// Tells the token observer about a business code only when the complete body carries exactly
// one of the rejection codes; a fractional, saturated or otherwise unclassified number does not.
void ObserveTokenRejection(const cJSON* root, bool complete,
                           const ResponseCodeObserver* code_observer) {
    if (code_observer == nullptr || !complete || !cJSON_IsObject(root)) return;
    const cJSON* code = cJSON_GetObjectItemCaseSensitive(root, "code");
    if (!cJSON_IsNumber(code)) return;
    for (const int rejection : {401, 403, 404}) {
        if (code->valuedouble == static_cast<double>(rejection)) {
            code_observer->observe(code_observer->context, rejection);
            return;
        }
    }
}

int ResponseBusinessCode(const HttpResponse& response,
                         const ResponseCodeObserver* code_observer = nullptr) {
    bool complete = false;
    const JsonTree root = code_observer != nullptr
        ? ParseTokenBody(response.body, complete)
        : JsonTree(cJSON_Parse(response.body.c_str()), &cJSON_Delete);
    if (!cJSON_IsObject(root.get())) return 0;
    const cJSON* code = cJSON_GetObjectItemCaseSensitive(root.get(), "code");
    const int value = cJSON_IsNumber(code) ? code->valueint : 0;
    ObserveTokenRejection(root.get(), complete, code_observer);
    return value;
}

std::string MacAddress() {
    uint8_t mac[6] = {};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char buffer[18];
    std::snprintf(buffer, sizeof(buffer), "%02x:%02x:%02x:%02x:%02x:%02x",
                  mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return buffer;
}

std::string GenerateUuid() {
    uint8_t uuid[16];
    esp_fill_random(uuid, sizeof(uuid));
    uuid[6] = (uuid[6] & 0x0F) | 0x40;
    uuid[8] = (uuid[8] & 0x3F) | 0x80;

    char uuid_str[37];
    std::snprintf(uuid_str, sizeof(uuid_str),
                  "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                  uuid[0], uuid[1], uuid[2], uuid[3],
                  uuid[4], uuid[5], uuid[6], uuid[7],
                  uuid[8], uuid[9], uuid[10], uuid[11],
                  uuid[12], uuid[13], uuid[14], uuid[15]);
    return uuid_str;
}

std::string GenerateDeviceSecret() {
    // The server stores only a hash of this value. Keep it printable so it can
    // be sent in JSON without an additional encoding dependency.
    uint8_t bytes[32] = {};
    esp_fill_random(bytes, sizeof(bytes));
    char secret[sizeof(bytes) * 2 + 1] = {};
    for (size_t i = 0; i < sizeof(bytes); ++i) {
        std::snprintf(secret + i * 2, 3, "%02x", bytes[i]);
    }
    return secret;
}

std::string Lowercase(std::string value) {
    for (char& ch : value) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return value;
}

bool IsExplicitAiotUrl(const std::string& url) {
    return url.size() >= std::strlen(kAiotBootstrapPath) &&
           url.ends_with(kAiotBootstrapPath);
}

std::string UrlOrigin(const std::string& url) {
    const size_t scheme_end = url.find("://");
    if (scheme_end == std::string::npos) {
        return {};
    }
    const size_t path_start = url.find('/', scheme_end + 3);
    return path_start == std::string::npos ? url : url.substr(0, path_start);
}

std::string UrlHost(const std::string& origin) {
    const size_t scheme_end = origin.find("://");
    const size_t host_start = scheme_end == std::string::npos ? 0 : scheme_end + 3;
    if (host_start >= origin.size()) {
        return {};
    }
    if (origin[host_start] == '[') {
        const size_t closing = origin.find(']', host_start + 1);
        return closing == std::string::npos ? std::string() :
               origin.substr(host_start + 1, closing - host_start - 1);
    }
    const size_t host_end = origin.find(':', host_start);
    return origin.substr(host_start, host_end == std::string::npos ? std::string::npos
                                                                    : host_end - host_start);
}

std::string ResolveApiUrl(const std::string& configured_url, const char* path) {
    if (configured_url.rfind("http://", 0) != 0 &&
        configured_url.rfind("https://", 0) != 0) {
        return {};
    }
    const std::string origin = UrlOrigin(configured_url);
    return origin.empty() ? std::string() : origin + path;
}

std::string ResolveAiotBootstrapUrl(const std::string& configured_url) {
    if (IsExplicitAiotUrl(configured_url)) {
        return configured_url;
    }
    return ResolveApiUrl(configured_url, kAiotBootstrapPath);
}

bool IsForbiddenLegacyProvisioningHost(const std::string& url) {
    const std::string host = Lowercase(UrlHost(UrlOrigin(url)));
    return host == "tenclass.net" ||
           (host.size() > std::string(".tenclass.net").size() &&
            host.ends_with(".tenclass.net"));
}

// Owns one HTTP client so that every exit, including an exception from body work after the
// status is known, releases it exactly once and in the existing close-then-cleanup order.
class HttpClientOwner {
public:
    explicit HttpClientOwner(esp_http_client_handle_t client) : client_(client) {}
    ~HttpClientOwner() { Finish(open_); }
    HttpClientOwner(const HttpClientOwner&) = delete;
    HttpClientOwner& operator=(const HttpClientOwner&) = delete;

    esp_http_client_handle_t get() const { return client_; }
    void MarkOpen() { open_ = true; }
    void Finish(bool close) {
        if (client_ == nullptr) return;
        if (close) esp_http_client_close(client_);
        esp_http_client_cleanup(client_);
        client_ = nullptr;
    }

private:
    esp_http_client_handle_t client_;
    bool open_ = false;
};

bool PerformHttpRequest(const DeviceCloudConfig& cloud, const std::string& url,
                       esp_http_client_method_t method,
                       const std::string& body,
                       const std::string& bearer_token,
                       size_t max_response_bytes,
                       HttpResponse& output,
                       std::string& error,
                       const std::function<bool()>& can_continue = {},
                       int64_t deadline_ms = 0,
                       const ResponseCodeObserver* status_observer = nullptr) {
    if (can_continue && !can_continue()) {
        output.failure = CloudDiagnosticCode::kCancelled;
        error = "AIoT HTTP request cancelled";
        return false;
    }
    if (url.empty()) {
        output.failure = CloudDiagnosticCode::kUnconfigured;
        error = "AIoT endpoint URL is empty";
        return false;
    }

    esp_http_client_config_t http_config = {};
    http_config.url = url.c_str();
    http_config.method = method;
    http_config.timeout_ms = kProvisioningTimeoutMs;
    http_config.buffer_size = 1024;
    http_config.buffer_size_tx = 1024;
    http_config.user_agent = "RodakOS/aiot";
    std::string connect_url;
    if (!ConfigureServerTrustHttp(cloud, url, http_config, &connect_url)) {
        output.failure = CloudDiagnosticCode::kTrustUnavailable;
        error = "AIoT destination does not match the installed server trust";
        return false;
    }

    HttpClientOwner owner(esp_http_client_init(&http_config));
    const esp_http_client_handle_t client = owner.get();
    if (client == nullptr) {
        output.failure = CloudDiagnosticCode::kRefreshFailed;
        error = "Failed to create AIoT HTTP client";
        return false;
    }
    if (!ConfigureServerTrustHttpHost(cloud, url, client)) {
        output.failure = CloudDiagnosticCode::kTrustUnavailable;
        owner.Finish(false);
        error = "Cannot configure AIoT logical HTTP host";
        return false;
    }
    const auto cancelled = [&]() {
        const int64_t remaining_ms = deadline_ms - esp_timer_get_time() / 1000;
        if ((!can_continue || can_continue()) && (deadline_ms == 0 || remaining_ms > 0)) {
            if (deadline_ms != 0) {
                esp_http_client_set_timeout_ms(
                    client, static_cast<int>(std::min<int64_t>(
                        kProvisioningTimeoutMs, remaining_ms)));
            }
            return false;
        }
        error = "AIoT HTTP request cancelled";
        output.failure = CloudDiagnosticCode::kCancelled;
        owner.Finish(true);
        return true;
    };
    if (cancelled()) {
        return false;
    }

    esp_http_client_set_header(client, "Accept", "application/json");
    if (method == HTTP_METHOD_POST) {
        esp_http_client_set_header(client, "Content-Type", "application/json");
    }
    if (!bearer_token.empty()) {
        const std::string authorization =
            bearer_token.rfind("Bearer ", 0) == 0 ? bearer_token : "Bearer " + bearer_token;
        esp_http_client_set_header(client, "Authorization", authorization.c_str());
    }

#ifdef RODAKOS_RELEASE_TESTS
    // Release test: one TLS connect failure on the next bootstrap/token/pairing request.
    const esp_err_t open_result = FailResource(ResourceFailure::kCloudTls)
        ? ESP_ERR_HTTP_CONNECT : esp_http_client_open(client, body.size());
#else
    const esp_err_t open_result = esp_http_client_open(client, body.size());
#endif
    if (open_result != ESP_OK) {
        error = std::string("AIoT HTTP open failed: ") + esp_err_to_name(open_result);
        owner.Finish(false);
        return false;
    }
    owner.MarkOpen();
    if (cancelled()) {
        return false;
    }

    if (!body.empty()) {
        const int written = esp_http_client_write(client, body.c_str(), body.size());
        if (written != static_cast<int>(body.size())) {
            error = written < 0 ? "AIoT HTTP request write failed"
                                : "AIoT HTTP request write incomplete";
            owner.Finish(true);
            return false;
        }
    }
    if (cancelled()) {
        return false;
    }

    if (esp_http_client_fetch_headers(client) < 0) {
        error = "AIoT HTTP response headers failed";
        owner.Finish(true);
        return false;
    }
    if (cancelled()) {
        return false;
    }

    output.status_code = esp_http_client_get_status_code(client);
    // A definitive status must not wait on the body buffer, the read, the size limit or a
    // later cancellation, any of which can still fail this request.
    if (status_observer != nullptr) {
        status_observer->observe(status_observer->context, output.status_code);
    }
    std::vector<char> response(max_response_bytes + 1, '\0');
    int read_len = 0;
    if (deadline_ms == 0) {
        read_len = esp_http_client_read_response(client, response.data(), max_response_bytes);
    } else {
        while (read_len < static_cast<int>(max_response_bytes)) {
            if (cancelled()) {
                return false;
            }
            const int received = esp_http_client_read(
                client, response.data() + read_len,
                static_cast<int>(max_response_bytes) - read_len);
            if (received < 0) {
                read_len = -1;
                break;
            }
            if (received == 0) {
                break;
            }
            read_len += received;
        }
    }
    owner.Finish(true);
    if (can_continue && !can_continue()) {
        error = "AIoT HTTP request cancelled";
        output.failure = CloudDiagnosticCode::kCancelled;
        return false;
    }
    if (read_len < 0) {
        error = "AIoT HTTP response read failed";
        return false;
    }
    output.body.assign(response.data(), static_cast<size_t>(read_len));
    if (read_len == static_cast<int>(max_response_bytes)) {
        error = "AIoT HTTP response is too large";
        output.failure = CloudDiagnosticCode::kRefreshFailed;
        return false;
    }
    return true;
}

cJSON* ResponseData(cJSON* root, std::string& error) {
    if (!cJSON_IsObject(root)) {
        error = "AIoT response is not an object";
        return nullptr;
    }
    const cJSON* code = cJSON_GetObjectItemCaseSensitive(root, "code");
    if (cJSON_IsNumber(code) && code->valueint != 200) {
        error = "AIoT server rejected the request";
        return nullptr;
    }
    cJSON* data = cJSON_GetObjectItemCaseSensitive(root, "data");
    return data != nullptr ? data : root;
}

bool ParseResponse(const HttpResponse& response, cJSON*& root, cJSON*& data,
                   std::string& error, const ResponseCodeObserver* code_observer = nullptr) {
    if (response.status_code < 200 || response.status_code >= 300) {
        error = "AIoT HTTP status " + std::to_string(response.status_code);
        return false;
    }
    bool complete = false;
    root = code_observer != nullptr ? ParseTokenBody(response.body, complete).release()
                                    : cJSON_Parse(response.body.c_str());
    if (root == nullptr) {
        error = "AIoT response is not JSON";
        return false;
    }
    // This may be the first successful decode when an earlier one ran out of memory.
    ObserveTokenRejection(root, complete, code_observer);
    data = ResponseData(root, error);
    if (data == nullptr) {
        cJSON_Delete(root);
        root = nullptr;
        return false;
    }
    return true;
}

void AddStringAlias(cJSON* object, const char* key, std::string& output) {
    if (!cJSON_IsObject(object)) {
        return;
    }
    const cJSON* value = cJSON_GetObjectItemCaseSensitive(object, key);
    if (cJSON_IsString(value) && value->valuestring != nullptr && output.empty()) {
        output = value->valuestring;
    }
}

void AddIntAlias(cJSON* object, const char* key, int& output) {
    if (!cJSON_IsObject(object)) {
        return;
    }
    const cJSON* value = cJSON_GetObjectItemCaseSensitive(object, key);
    if (cJSON_IsNumber(value) && value->valueint > 0) {
        output = value->valueint;
    }
}

std::string JsonToString(cJSON* root) {
    char* json = cJSON_PrintUnformatted(root);
    if (json == nullptr) {
        return "{}";
    }
    std::string result(json);
    cJSON_free(json);
    return result;
}

std::string SerializeStringArray(const std::vector<std::string>& values) {
    cJSON* root = cJSON_CreateArray();
    if (root == nullptr) return "[]";
    for (const std::string& value : values) {
        cJSON_AddItemToArray(root, cJSON_CreateString(value.c_str()));
    }
    const std::string result = JsonToString(root);
    cJSON_Delete(root);
    return result;
}

std::vector<std::string> ParseStringArray(const std::string& encoded) {
    std::vector<std::string> values;
    cJSON* root = cJSON_Parse(encoded.c_str());
    if (!cJSON_IsArray(root)) {
        cJSON_Delete(root);
        return values;
    }
    cJSON* item = nullptr;
    cJSON_ArrayForEach(item, root) {
        if (cJSON_IsString(item) && item->valuestring != nullptr) {
            values.emplace_back(item->valuestring);
        }
    }
    cJSON_Delete(root);
    return values;
}

void ResetMqttConfig(DeviceCloudConfig& config) {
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

void ResetAiotCredentials(DeviceCloudConfig& config) {
    config.aiot_access_token.clear();
    config.aiot_registered = false;
    config.aiot_activated = false;
    config.aiot_pending = false;
    config.has_aiot_config = false;
}

void ResetPairingRequest(DeviceCloudConfig& config) {
    config.pairing_request_id.clear();
    config.pairing_request_token.clear();
    config.pairing_code.clear();
    config.pairing_expires_at.clear();
    config.pairing_status.clear();
    config.has_pairing_request = false;
}

bool HasCompleteAiotConfig(const DeviceCloudConfig& config) {
    return !config.aiot_device_secret.empty() &&
           !config.aiot_access_token.empty() &&
           config.aiot_registered && config.aiot_activated &&
           !config.aiot_pending && config.has_mqtt_config;
}

bool PersistAiotIdentity(const DeviceCloudConfig& config) {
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

bool PersistRealtimeVoiceConfig(const DeviceCloudConfig& config) {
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
                           SerializeStringArray(config.realtime_voice_vad_strategies));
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

bool PersistMqttConfig(const DeviceCloudConfig& config) {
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

void FinalizeMqttConfig(DeviceCloudConfig& config) {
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

}  // namespace

const char* DeviceCloudConfigService::DefaultProvisioningUrl() {
    return kDefaultProvisioningUrl;
}

bool DeviceCloudConfigService::Load(DeviceCloudConfig& config) {
    std::lock_guard<std::recursive_mutex> lock(config_mutex_);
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
        config.provisioning_url = kDefaultProvisioningUrl;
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
    config.realtime_voice_vad_strategies = ParseStringArray(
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

    ResetMqttConfig(config);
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
    FinalizeMqttConfig(config);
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
    config.has_aiot_config = HasCompleteAiotConfig(config);
    config.has_realtime_voice_config = config.has_aiot_config &&
                                       !config.realtime_voice_url.empty();
    config.aiot_token_expires_at_ms = config.aiot_access_token == fresh_access_token_
        ? credential_freshness_.expires_at_ms() : 0;
    config.cloud_generation = config_generation_;
    // Derived from the identity read above in this critical section, never copied onto a
    // snapshot loaded elsewhere.
    config.binding_epoch = BindingStampLocked(config);
    config.binding_revision = binding_revision_;
    if (!diagnostic_initialized_ || diagnostic_generation_ != config_generation_) {
        ObserveDiagnosticConfig(config);
    }
    return config.has_aiot_config;
}

struct DeviceCloudConfigService::AiotRefreshContext {
    DeviceCloudConfigService& service;
    DeviceCloudConfig& config;
    const std::function<bool()>& can_continue;
    int64_t deadline_ms;
    bool allow_pairing;
    bool* credentials_rejected;
    CloudDiagnosticCode* failure;
    int64_t refresh_started_ms;
    uint32_t config_generation;
    // Binding revision of the identity snapshot this request carries (see Load).
    uint32_t binding_revision;
    std::string bootstrap_url;
    std::string origin;
    std::string error;
    std::string device_key;
    cJSON* bootstrap_root = nullptr;
    cJSON* bootstrap_data = nullptr;
    cJSON* token_root = nullptr;
    cJSON* token_data = nullptr;
    int token_lifetime_seconds = 0;

    ~AiotRefreshContext() {
        ClearToken();
        ClearBootstrap();
    }
    void ClearToken() {
        cJSON_Delete(token_root);
        token_root = nullptr;
        token_data = nullptr;
    }
    void ClearBootstrap() {
        cJSON_Delete(bootstrap_root);
        bootstrap_root = nullptr;
        bootstrap_data = nullptr;
    }
    bool Allowed() const {
        if (can_continue && !can_continue()) return false;
        std::lock_guard<std::recursive_mutex> lock(service.config_mutex_);
        return config_generation == service.config_generation_;
    }
    void Fail(const std::string& message,
              CloudDiagnosticCode code = CloudDiagnosticCode::kRefreshFailed) const {
        std::lock_guard<std::recursive_mutex> lock(service.config_mutex_);
        if (config_generation != service.config_generation_ || (can_continue && !can_continue())) {
            code = CloudDiagnosticCode::kCancelled;
        }
        if (failure != nullptr) *failure = code;
        if (config_generation == service.config_generation_) service.SetError(message, code);
    }
};

bool DeviceCloudConfigService::RefreshAiot(DeviceCloudConfig& config,
                                          const std::function<bool()>& can_continue,
                                          int64_t deadline_ms, bool allow_pairing,
                                          bool* credentials_rejected,
                                          CloudDiagnosticCode* failure) {
    if (failure != nullptr) *failure = CloudDiagnosticCode::kRefreshFailed;
    if (credentials_rejected != nullptr) *credentials_rejected = false;
    const int64_t refresh_started_ms = esp_timer_get_time() / 1000;
    uint32_t config_generation = 0;
    {
        std::lock_guard<std::recursive_mutex> lock(config_mutex_);
        config_generation = config.cloud_generation;
        // An unbind advances the generation when it starts and the binding revision when it
        // ends; a snapshot from inside that window is as superseded as an older generation.
        if (config_generation != config_generation_ ||
            config.binding_revision != binding_revision_) {
            if (failure != nullptr) *failure = CloudDiagnosticCode::kCancelled;
            last_error_ = "AIoT refresh snapshot was superseded before connection";
            return false;
        }
    }
    AiotRefreshContext context{*this, config, can_continue, deadline_ms, allow_pairing,
                               credentials_rejected, failure, refresh_started_ms,
                               config_generation, config.binding_revision, {}, {}, {}, {}};
    if (config.server_trust_error) {
        context.Fail("Server trust record is unreadable; refusing cloud access",
                     CloudDiagnosticCode::kTrustUnavailable);
        return false;
    }
    context.bootstrap_url = ResolveAiotBootstrapUrl(config.provisioning_url);
    context.origin = UrlOrigin(context.bootstrap_url);
    if (context.origin.empty()) {
        context.Fail("AIoT bootstrap URL has no valid origin");
        return false;
    }
    // Each stage must unwind before the next deep HTTP or NVS call. Keeping
    // descriptor and pairing locals here would retain their stack slots even
    // before construction. The noinline boundaries preserve that separation;
    // this task must keep its flash-safe internal stack.
    if (!ExchangeAiotCredentials(context) || !ParseAiotCredentials(context) ||
        !PersistAiotCredentials(context)) return false;
    context.ClearBootstrap();
    ESP_LOGI(TAG, "Rodak AIoT enrollment complete: device=%s broker=%s:%d",
             config.mqtt_device_key.c_str(), config.mqtt_broker_address.c_str(),
             config.mqtt_broker_port);
    {
        std::lock_guard<std::recursive_mutex> lock(config_mutex_);
        if (config.cloud_generation == config_generation_) {
            last_error_.clear();
            ObserveDiagnosticConfig(config);
        }
    }
    return true;
}

[[gnu::noinline]] bool DeviceCloudConfigService::ExchangeAiotCredentials(
    AiotRefreshContext& context) {
    auto& config = context.config;
    const auto& origin = context.origin;
    auto& error = context.error;
    auto*& bootstrap_root = context.bootstrap_root;
    auto*& bootstrap_data = context.bootstrap_data;
    auto*& token_root = context.token_root;
    auto*& token_data = context.token_data;
    const int64_t deadline_ms = context.deadline_ms;
    const bool allow_pairing = context.allow_pairing;
    const auto request_allowed = [&context]() { return context.Allowed(); };
    const auto& bootstrap_url = context.bootstrap_url;
    auto* credentials_rejected = context.credentials_rejected;
    HttpResponse bootstrap_response;
    if (!PerformHttpRequest(config, bootstrap_url, HTTP_METHOD_GET, {}, {},
                            kMaxAiotResponseBytes, bootstrap_response, error,
                            request_allowed, deadline_ms)) {
        context.Fail(error, bootstrap_response.failure);
        return false;
    }

    if (!ParseResponse(bootstrap_response, bootstrap_root, bootstrap_data, error)) {
        context.Fail(error);
        return false;
    }

    const cJSON* bootstrap_module =
        cJSON_GetObjectItemCaseSensitive(bootstrap_data, "module");
    const cJSON* bootstrap_protocol =
        cJSON_GetObjectItemCaseSensitive(bootstrap_data, "protocol");
    const cJSON* bootstrap_product =
        cJSON_GetObjectItemCaseSensitive(bootstrap_data, "productKey");
    if (!cJSON_IsString(bootstrap_product)) {
        bootstrap_product = cJSON_GetObjectItemCaseSensitive(bootstrap_data, "product_key");
    }
    if (cJSON_IsString(bootstrap_module) && bootstrap_module->valuestring != nullptr &&
        std::strcmp(bootstrap_module->valuestring, "aiot") != 0) {
        context.Fail("AIoT bootstrap module is unsupported");
        context.ClearBootstrap();
        return false;
    }
    if (cJSON_IsString(bootstrap_protocol) && bootstrap_protocol->valuestring != nullptr &&
        std::strcmp(bootstrap_protocol->valuestring, kRodakAiotProtocol) != 0) {
        context.Fail("AIoT bootstrap protocol is unsupported");
        context.ClearBootstrap();
        return false;
    }
    if (cJSON_IsString(bootstrap_product) && bootstrap_product->valuestring != nullptr &&
        std::strcmp(bootstrap_product->valuestring, kRodakBigSmartProductKey) != 0) {
        context.Fail("AIoT bootstrap product is not rymcu-bigsmart");
        context.ClearBootstrap();
        return false;
    }

    int protocol_version = 0;
    AddIntAlias(bootstrap_data, "protocolVersion", protocol_version);
    AddIntAlias(bootstrap_data, "protocol_version", protocol_version);
    if (protocol_version <= 0) {
        protocol_version = kRodakAiotProtocolVersion;
    }
    if (protocol_version != kRodakAiotProtocolVersion) {
        context.Fail("AIoT bootstrap protocol version is unsupported");
        context.ClearBootstrap();
        return false;
    }
    context.device_key = MacAddress();
    const auto& device_key = context.device_key;
    const std::string client_id = GetClientId();
    const esp_app_desc_t* app_desc = esp_app_get_description();
    const std::string firmware_version = app_desc != nullptr ? app_desc->version : "unknown";

    // A device that already completed manual pairing may rotate an expired
    // token with its persisted secret. Requiring another short-code challenge
    // for routine MQTT recovery would make token expiry strand bound devices.
    if (config.aiot_registered && config.aiot_activated &&
        !config.aiot_device_secret.empty() &&
        (!config.has_pairing_request || config.server_requires_bound_identity)) {
        cJSON* token_body = cJSON_CreateObject();
        cJSON_AddStringToObject(token_body, "protocol", kRodakAiotProtocol);
        cJSON_AddStringToObject(token_body, "productKey", kRodakBigSmartProductKey);
        cJSON_AddStringToObject(token_body, "deviceKey", device_key.c_str());
        cJSON_AddStringToObject(token_body, "credentialSecret",
                                config.aiot_device_secret.c_str());
        const std::string token_json = JsonToString(token_body);
        cJSON_Delete(token_body);

        // The eligibility decision runs inside the request, the moment a rejection code is
        // known: from the status, before the body is buffered or read, or from the first
        // successful decode of the body. Neither allocates nor reads NVS. Everything else
        // about the response keeps its existing flow.
        struct TokenRejection {
            DeviceCloudConfigService* service;
            uint32_t config_generation;
            uint32_t binding_revision;
            bool rejected;
            bool current;
        } rejection{this, context.config_generation, context.binding_revision, false, false};
        const ResponseCodeObserver rejection_observer{
            +[](void* state, int code) {
                auto& seen = *static_cast<TokenRejection*>(state);
                if (seen.rejected || (code != 401 && code != 403 && code != 404)) return;
                seen.rejected = true;
                seen.current = seen.service->RetireRejectedBinding(seen.config_generation,
                                                                   seen.binding_revision);
            },
            &rejection};
        HttpResponse token_response;
        if (!PerformHttpRequest(config, origin + kAiotTokenPath, HTTP_METHOD_POST, token_json, {},
                                kMaxAiotResponseBytes, token_response, error,
                                request_allowed, deadline_ms, &rejection_observer)) {
            context.Fail(error, token_response.failure);
            context.ClearBootstrap();
            return false;
        }
        if (!rejection.rejected) (void)ResponseBusinessCode(token_response, &rejection_observer);
        if (rejection.rejected) {
            if (!rejection.current) {
                // A response for a superseded configuration or binding says nothing about the
                // current one: it neither reports rejected credentials nor starts pairing.
                context.Fail("Rodak rejected a superseded credential request",
                             CloudDiagnosticCode::kCancelled);
                context.ClearBootstrap();
                return false;
            }
            if (credentials_rejected != nullptr) *credentials_rejected = true;
            if (!allow_pairing || !config.server_trust.empty()) {
                context.Fail("Rodak rejected device credentials; reconnect from Settings", CloudDiagnosticCode::kCredentialsRejected);
                context.ClearBootstrap();
                return false;
            }
            // The server no longer accepts this identity (for example after a
            // remote unbind). Fail closed and fall through to a new challenge.
            ResetAiotCredentials(config);
            ResetMqttConfig(config);
        } else if (!ParseResponse(token_response, token_root, token_data, error,
                                  &rejection_observer)) {
            context.Fail("AIoT token refresh failed: " + error);
            context.ClearBootstrap();
            return false;
        }
    }

    if (token_data == nullptr && !PairAiotCredentials(
            context, device_key, client_id, firmware_version)) return false;
    return true;
}

[[gnu::noinline]] bool DeviceCloudConfigService::PairAiotCredentials(
    AiotRefreshContext& context, const std::string& device_key,
    const std::string& client_id, const std::string& firmware_version) {
    auto& config = context.config;
    const auto& origin = context.origin;
    auto& error = context.error;
    auto*& token_root = context.token_root;
    auto*& token_data = context.token_data;
    const int64_t deadline_ms = context.deadline_ms;
    const bool allow_pairing = context.allow_pairing;
    const auto request_allowed = [&context]() { return context.Allowed(); };
    if (!allow_pairing) {
        context.Fail("Connect this device to Rodak in Settings first", CloudDiagnosticCode::kUnconfigured);
        context.ClearBootstrap();
        return false;
    }
    // Pairing is an explicit user-mediated gate. The device may prepare a
    // random secret and display a short code, but must not obtain cloud
    // credentials until the owner confirms that code in Rodak.
    if (config.aiot_device_secret.empty()) {
        config.aiot_device_secret = GenerateDeviceSecret();
    }
    config.aiot_pending = true;
    {
        // A pending identity has no binding stamp. Completion advances the epoch when the
        // previous identity was not settled (see PersistAiotCredentials).
        std::lock_guard<std::recursive_mutex> lock(config_mutex_);
        if (!PersistAiotIdentity(config)) {
            context.Fail("Failed to persist AIoT device secret");
            context.ClearBootstrap();
            return false;
        }
    }

    std::string pairing_status;
    if (config.pairing_request_id.empty() || config.pairing_request_token.empty()) {
        cJSON* request_body = cJSON_CreateObject();
        cJSON_AddStringToObject(request_body, "protocol", kRodakAiotProtocol);
        cJSON_AddNumberToObject(request_body, "protocolVersion", kRodakAiotProtocolVersion);
        cJSON_AddStringToObject(request_body, "productKey", kRodakBigSmartProductKey);
        cJSON_AddStringToObject(request_body, "product_key", kRodakBigSmartProductKey);
        cJSON_AddStringToObject(request_body, "deviceCode", device_key.c_str());
        cJSON_AddStringToObject(request_body, "deviceKey", device_key.c_str());
        cJSON_AddStringToObject(request_body, "deviceSecret", config.aiot_device_secret.c_str());
        cJSON_AddStringToObject(request_body, "credentialSecret", config.aiot_device_secret.c_str());
        cJSON_AddStringToObject(request_body, "deviceName", "RodakOS RYMCU BigSmart");
        cJSON_AddStringToObject(request_body, "clientId", client_id.c_str());
        cJSON_AddStringToObject(request_body, "firmwareVersion", firmware_version.c_str());
        cJSON_AddStringToObject(request_body, "hardwareVersion", "rymcu_bigsmart");
        cJSON* application = cJSON_CreateObject();
        cJSON_AddStringToObject(application, "name", "rodakos");
        cJSON_AddStringToObject(application, "version", firmware_version.c_str());
        cJSON_AddItemToObject(request_body, "application", application);
        cJSON* board = cJSON_CreateObject();
        cJSON_AddStringToObject(board, "type", "rymcu_bigsmart");
        cJSON_AddStringToObject(board, "productKey", kRodakBigSmartProductKey);
        cJSON_AddItemToObject(request_body, "board", board);
        const std::string request_json = JsonToString(request_body);
        cJSON_Delete(request_body);
        const std::string pairing_url = origin + kAiotBindingRequestPath;
        HttpResponse response;
        if (!PerformHttpRequest(config, pairing_url, HTTP_METHOD_POST, request_json, {},
                                kMaxAiotResponseBytes, response, error, request_allowed, deadline_ms)) {
            context.Fail(error, response.failure);
            context.ClearBootstrap();
            return false;
        }
        if (response.status_code < 200 || response.status_code >= 300) {
            context.Fail("AIoT pairing request failed: HTTP status " +
                     std::to_string(response.status_code));
            context.ClearBootstrap();
            return false;
        }
        DevicePairingResponse pairing_response;
        if (!ParseDevicePairingResponse(response.body,
                                        DevicePairingResponseType::kCreateRequest,
                                        pairing_response, error)) {
            context.Fail("AIoT pairing request failed: " + error);
            context.ClearBootstrap();
            return false;
        }
        config.pairing_request_id = pairing_response.request_id;
        config.pairing_request_token = pairing_response.request_token;
        config.pairing_code = pairing_response.pairing_code;
        config.pairing_expires_at = pairing_response.expires_at;
        pairing_status = pairing_response.raw_status;
    } else {
        const std::string status_url = origin + kAiotBindingStatusPrefix +
                                       config.pairing_request_id + "/status";
        HttpResponse response;
        if (!PerformHttpRequest(config, status_url, HTTP_METHOD_GET, {}, config.pairing_request_token,
                                kMaxAiotResponseBytes, response, error, request_allowed, deadline_ms)) {
            context.Fail(error, response.failure);
            context.ClearBootstrap();
            return false;
        }
        const int business_code = ResponseBusinessCode(response);
        if (response.status_code == 401 || response.status_code == 404 ||
            response.status_code == 410 || business_code == 401 ||
            business_code == 404 || business_code == 410) {
            ResetPairingRequest(config);
            bool cleared = false;
            {
                std::lock_guard<std::recursive_mutex> lock(config_mutex_);
                cleared = PersistAiotIdentity(config);
            }
            context.Fail(cleared ? "配对申请已失效，请重新发起绑定"
                             : "配对申请已失效，但本地状态清理失败");
            context.ClearBootstrap();
            return false;
        }
        if (response.status_code < 200 || response.status_code >= 300) {
            context.Fail("AIoT pairing status failed: HTTP status " +
                     std::to_string(response.status_code));
            context.ClearBootstrap();
            return false;
        }
        DevicePairingResponse pairing_response;
        if (!ParseDevicePairingResponse(response.body,
                                        DevicePairingResponseType::kStatus,
                                        pairing_response, error)) {
            context.Fail("AIoT pairing status failed: " + error);
            context.ClearBootstrap();
            return false;
        }
        pairing_status = pairing_response.raw_status;
        if (!pairing_response.expires_at.empty()) {
            config.pairing_expires_at = pairing_response.expires_at;
        }
        cJSON* root = nullptr;
        cJSON* data = nullptr;
        if (!ParseResponse(response, root, data, error)) {
            context.Fail("AIoT pairing status failed: " + error);
            context.ClearBootstrap();
            return false;
        }
        token_root = root;
        token_data = data;
    }
    if (config.pairing_request_id.empty() || config.pairing_request_token.empty() ||
        config.pairing_code.empty()) {
        ResetPairingRequest(config);
        context.Fail("AIoT pairing response is incomplete");
        context.ClearToken();
        context.ClearBootstrap();
        return false;
    }
    bool pairing_persisted = false;
    {
        std::lock_guard<std::recursive_mutex> lock(config_mutex_);
        config.pairing_status = Lowercase(pairing_status);
        config.has_pairing_request = !config.pairing_request_id.empty() &&
                                     !config.pairing_request_token.empty() &&
                                     !config.pairing_code.empty();
        if (config.has_pairing_request) {
            pairing_persisted = PersistAiotIdentity(config);
        }
    }
    if (!pairing_persisted) {
        context.Fail("Failed to persist pairing request");
        context.ClearToken();
        context.ClearBootstrap();
        return false;
    }
    const DevicePairingStatus classified_status =
        ClassifyDevicePairingStatus(config.pairing_status);
    if (!MayEnableDeviceCloud(classified_status)) {
        if (ShouldResetDevicePairingRequest(classified_status)) {
            ResetPairingRequest(config);
            bool cleared = false;
            {
                std::lock_guard<std::recursive_mutex> lock(config_mutex_);
                cleared = PersistAiotIdentity(config);
            }
            context.Fail(!cleared ? "配对终态清理失败，请重试"
                              : (classified_status == DevicePairingStatus::kRejected
                                     ? "配对申请已拒绝，请重新发起绑定"
                                     : "配对申请已过期，请重新发起绑定"));
            context.ClearToken();
            context.ClearBootstrap();
            return false;
        }
        context.Fail(config.pairing_code.empty()
                     ? "等待设备绑定确认"
                     : "等待设备绑定确认，配对码：" + config.pairing_code,
             CloudDiagnosticCode::kUnconfigured);
        context.ClearToken();
        context.ClearBootstrap();
        return false;
    }
    return true;
}

[[gnu::noinline]] bool DeviceCloudConfigService::ParseAiotCredentials(
    AiotRefreshContext& context) {
    auto& config = context.config;
    const auto& origin = context.origin;
    auto*& bootstrap_data = context.bootstrap_data;
    auto*& token_data = context.token_data;
    int mqtt_port = 0;
    std::string mqtt_host;
    int mqtt_protocol = 0;
    std::string mqtt_http_base_url;
    std::string mqtt_username;
    std::string mqtt_password;
    std::string mqtt_device_key;
    std::string telemetry_topic;
    std::string shadow_report_topic;
    std::string shadow_desired_topic;
    std::string ota_notify_topic;
    std::string ota_progress_topic;
    std::string commands_topic;
    std::string pc_status_topic;
    std::string inbox_changed_topic;
    std::string home_prefix_topic;
    int mqtt_keepalive = 0;
    bool mqtt_home_enabled = false;
    std::string activation_code;
    std::string activation_message;

    AddIntAlias(bootstrap_data, "mqttPort", mqtt_port);
    AddIntAlias(bootstrap_data, "mqtt_port", mqtt_port);
    AddStringAlias(bootstrap_data, "mqttHost", mqtt_host);
    AddStringAlias(bootstrap_data, "mqtt_host", mqtt_host);
    if (mqtt_port <= 0 || mqtt_port > 65535) mqtt_port = kDefaultMqttBrokerPort;
    if (config.aiot_device_secret.empty()) {
        config.aiot_device_secret = GenerateDeviceSecret();
    }
    // Candidate parsing is read-only; the guarded persistence transaction
    // below marks credentials pending before writing any cache.
    // Never let a cached token win over the candidate returned by this exchange.
    config.aiot_access_token.clear();
    config.aiot_registered = false;
    config.aiot_activated = false;
    if (token_data == nullptr) {
        context.Fail("AIoT pairing confirmation did not include credentials");
        context.ClearToken();
        context.ClearBootstrap();
        return false;
    }
    AddStringAlias(token_data, "deviceToken", config.aiot_access_token);
    AddStringAlias(token_data, "accessToken", config.aiot_access_token);
    AddStringAlias(token_data, "token", config.aiot_access_token);
    AddStringAlias(token_data, "mqttToken", config.aiot_access_token);

    const cJSON* mqtt_info = cJSON_GetObjectItemCaseSensitive(token_data, "unifiedMqtt");
    if (!cJSON_IsObject(mqtt_info)) {
        mqtt_info = cJSON_GetObjectItemCaseSensitive(token_data, "unified_mqtt");
    }
    if (!cJSON_IsObject(mqtt_info)) {
        mqtt_info = cJSON_GetObjectItemCaseSensitive(token_data, "mqttConnectInfo");
    }
    if (!cJSON_IsObject(mqtt_info)) {
        mqtt_info = cJSON_GetObjectItemCaseSensitive(token_data, "mqtt_connect_info");
    }
    if (!cJSON_IsObject(mqtt_info)) {
        mqtt_info = cJSON_GetObjectItemCaseSensitive(token_data, "mqtt");
    }
    if (!cJSON_IsObject(mqtt_info)) {
        mqtt_info = bootstrap_data;
    }
    cJSON* mqtt_object = const_cast<cJSON*>(mqtt_info);
    // A secure token descriptor must carry its own transport rather than
    // inheriting an old bootstrap default or a previously cached host.
    if (!config.server_trust.empty()) {
        mqtt_host.clear();
        mqtt_port = 0;
        const auto* transport = cJSON_GetObjectItemCaseSensitive(mqtt_object, "transport");
        if (!cJSON_IsString(transport) || transport->valuestring == nullptr ||
            std::strcmp(transport->valuestring, "mqtts") != 0) {
            context.Fail("Pinned server did not provide an MQTT TLS descriptor");
            context.ClearToken();
            context.ClearBootstrap();
            return false;
        }
    }
    AddStringAlias(mqtt_object, "brokerAddress", mqtt_host);
    AddStringAlias(mqtt_object, "broker_address", mqtt_host);
    AddStringAlias(mqtt_object, "host", mqtt_host);
    AddStringAlias(mqtt_object, "address", mqtt_host);
    AddIntAlias(mqtt_object, "protocolVersion", mqtt_protocol);
    AddIntAlias(mqtt_object, "protocol_version", mqtt_protocol);
    AddIntAlias(mqtt_object, "brokerPort", mqtt_port);
    AddIntAlias(mqtt_object, "broker_port", mqtt_port);
    AddIntAlias(mqtt_object, "port", mqtt_port);
    AddStringAlias(mqtt_object, "username", mqtt_username);
    AddStringAlias(mqtt_object, "password", mqtt_password);
    AddStringAlias(mqtt_object, "httpBearerToken", mqtt_password);
    AddStringAlias(mqtt_object, "http_bearer_token", mqtt_password);
    AddStringAlias(mqtt_object, "deviceKey", mqtt_device_key);
    AddStringAlias(mqtt_object, "device_key", mqtt_device_key);
    AddStringAlias(mqtt_object, "httpBaseUrl", mqtt_http_base_url);
    AddStringAlias(mqtt_object, "http_base_url", mqtt_http_base_url);
    AddStringAlias(mqtt_object, "baseUrl", mqtt_http_base_url);
    AddIntAlias(mqtt_object, "keepalive", mqtt_keepalive);
    cJSON* home_enabled = cJSON_GetObjectItemCaseSensitive(mqtt_object, "homeEnabled");
    if (!cJSON_IsNumber(home_enabled)) {
        home_enabled = cJSON_GetObjectItemCaseSensitive(mqtt_object, "home_enabled");
    }
    if (cJSON_IsNumber(home_enabled)) {
        mqtt_home_enabled = home_enabled->valueint != 0;
    }
    const cJSON* broker = cJSON_GetObjectItemCaseSensitive(mqtt_object, "broker");
    if (cJSON_IsObject(broker)) {
        AddStringAlias(const_cast<cJSON*>(broker), "address", mqtt_host);
        AddStringAlias(const_cast<cJSON*>(broker), "host", mqtt_host);
        AddStringAlias(const_cast<cJSON*>(broker), "brokerAddress", mqtt_host);
        AddIntAlias(const_cast<cJSON*>(broker), "port", mqtt_port);
        AddIntAlias(const_cast<cJSON*>(broker), "brokerPort", mqtt_port);
    }
    const cJSON* topics = cJSON_GetObjectItemCaseSensitive(mqtt_object, "topics");
    if (!cJSON_IsObject(topics)) {
        topics = cJSON_GetObjectItemCaseSensitive(bootstrap_data, "topics");
    }
    cJSON* topic_object = const_cast<cJSON*>(topics);
    AddStringAlias(topic_object, "telemetry", telemetry_topic);
    AddStringAlias(topic_object, "shadowReport", shadow_report_topic);
    AddStringAlias(topic_object, "shadow_report", shadow_report_topic);
    AddStringAlias(topic_object, "shadowDesired", shadow_desired_topic);
    AddStringAlias(topic_object, "shadow_desired", shadow_desired_topic);
    AddStringAlias(topic_object, "otaNotify", ota_notify_topic);
    AddStringAlias(topic_object, "ota_notify", ota_notify_topic);
    AddStringAlias(topic_object, "otaProgress", ota_progress_topic);
    AddStringAlias(topic_object, "ota_progress", ota_progress_topic);
    AddStringAlias(topic_object, "commands", commands_topic);
    AddStringAlias(topic_object, "pcStatus", pc_status_topic);
    AddStringAlias(topic_object, "pc_status", pc_status_topic);
    AddStringAlias(topic_object, "inboxChanged", inbox_changed_topic);
    AddStringAlias(topic_object, "inbox_changed", inbox_changed_topic);
    AddStringAlias(topic_object, "homePrefix", home_prefix_topic);
    AddStringAlias(topic_object, "home_prefix", home_prefix_topic);
    AddStringAlias(token_data, "activationCode", activation_code);
    AddStringAlias(token_data, "activation_code", activation_code);
    AddStringAlias(token_data, "activationMessage", activation_message);
    AddStringAlias(token_data, "activation_message", activation_message);

    // A missing descriptor revokes the cached voice capability on a successful
    // token refresh, even when an older response advertised it.
    config.realtime_voice_url.clear();
    config.realtime_voice_protocol_version = kRodakRealtimeVoiceProtocolVersion;
    config.realtime_voice_downlink_sample_rate_hz = 24000;
    config.realtime_voice_downlink_frame_duration_ms = 60;
    config.realtime_voice_max_audio_frame_bytes = 8192;
    config.realtime_voice_max_control_bytes = 64 * 1024;
    config.realtime_voice_vad_strategies.clear();
    config.realtime_voice_preferred_vad_strategy = kRealtimeVoiceVadServerAuthoritative;
    config.realtime_voice_caption = false;
    config.has_realtime_voice_config = false;

    // The canonical token response may advertise a realtime voice capability.
    // It is optional during the rollout so an existing MQTT-only device can
    // refresh credentials before the voice endpoint is enabled server-side.
    const cJSON* realtime_voice = cJSON_GetObjectItemCaseSensitive(token_data, "realtimeVoice");
    if (!cJSON_IsObject(realtime_voice)) {
        realtime_voice = cJSON_GetObjectItemCaseSensitive(token_data, "realtime_voice");
    }
    if (!cJSON_IsObject(realtime_voice)) {
        realtime_voice = cJSON_GetObjectItemCaseSensitive(bootstrap_data, "realtimeVoice");
    }
    if (!cJSON_IsObject(realtime_voice)) {
        realtime_voice = cJSON_GetObjectItemCaseSensitive(bootstrap_data, "realtime_voice");
    }
    if (cJSON_IsObject(realtime_voice)) {
        RealtimeVoiceDescriptor voice_descriptor;
        std::string voice_error;
        if (!ParseRealtimeVoiceDescriptor(realtime_voice, voice_descriptor, voice_error)) {
            context.Fail("Realtime voice descriptor is invalid", CloudDiagnosticCode::kVoiceUnavailable);
            context.ClearToken();
            context.ClearBootstrap();
            return false;
        }
        if (!config.server_trust.empty() &&
            !IsServerTrustVoiceDestination(config.server_trust, config.provisioning_url,
                                            voice_descriptor.endpoint)) {
            context.Fail("Realtime voice endpoint does not match the pinned server", CloudDiagnosticCode::kTrustUnavailable);
            context.ClearToken();
            context.ClearBootstrap();
            return false;
        }
        config.realtime_voice_url = voice_descriptor.endpoint;
        config.realtime_voice_protocol_version = voice_descriptor.protocol_version;
        config.realtime_voice_downlink_sample_rate_hz =
            voice_descriptor.downlink_sample_rate_hz;
        config.realtime_voice_downlink_frame_duration_ms =
            voice_descriptor.downlink_frame_duration_ms;
        config.realtime_voice_max_audio_frame_bytes =
            voice_descriptor.max_audio_frame_bytes;
        config.realtime_voice_max_control_bytes = voice_descriptor.max_control_bytes;
        config.realtime_voice_vad_strategies = voice_descriptor.vad_strategies;
        config.realtime_voice_preferred_vad_strategy =
            voice_descriptor.preferred_vad_strategy;
        config.realtime_voice_caption =
            RealtimeVoiceDescriptorOffersCaption(voice_descriptor.features);
        config.has_realtime_voice_config = true;
    }
    auto& token_lifetime_seconds = context.token_lifetime_seconds;
    const cJSON* token_lifetime = cJSON_GetObjectItemCaseSensitive(token_data, "expiresIn");
    if (cJSON_IsNumber(token_lifetime) && token_lifetime->valuedouble > 0 &&
        token_lifetime->valuedouble <= INT32_MAX &&
        token_lifetime->valuedouble == token_lifetime->valueint) {
        token_lifetime_seconds = token_lifetime->valueint;
    }
    context.ClearToken();

    if (config.aiot_access_token.empty()) {
        context.Fail("AIoT token response did not contain an access token");
        context.ClearBootstrap();
        return false;
    }
    if (mqtt_host.empty()) {
        // The descriptor may omit the broker host when HTTP and MQTT share an
        // authority. Deriving it here keeps the device usable with a custom
        // HTTP port while the MQTT port remains separately advertised.
        mqtt_host = UrlHost(origin);
    }
    if (mqtt_device_key.empty()) {
        mqtt_device_key = context.device_key;
    }
    if (mqtt_username.empty()) {
        mqtt_username = mqtt_device_key;
    }
    if (mqtt_password.empty()) {
        mqtt_password = config.aiot_access_token;
    }
    if (mqtt_http_base_url.empty()) {
        mqtt_http_base_url = origin;
    }
    if (!config.server_trust.empty() &&
        (mqtt_host != config.server_trust.tls_name || mqtt_port <= 0 || mqtt_port > 65535 ||
         ServerTrustUrlOrigin(mqtt_http_base_url) != origin)) {
        context.Fail("MQTT descriptor does not match the pinned server", CloudDiagnosticCode::kTrustUnavailable);
        context.ClearBootstrap();
        return false;
    }
    config.mqtt_protocol_version = mqtt_protocol > 0 ? mqtt_protocol : 2;
    config.mqtt_broker_address = mqtt_host;
    config.mqtt_broker_port = mqtt_port;
    config.mqtt_username = mqtt_username;
    config.mqtt_password = mqtt_password;
    config.mqtt_keepalive = mqtt_keepalive > 0 ? mqtt_keepalive : 240;
    config.mqtt_device_key = mqtt_device_key;
    config.mqtt_home_enabled = mqtt_home_enabled;
    config.mqtt_http_base_url = mqtt_http_base_url;
    config.mqtt_topic_telemetry = telemetry_topic;
    config.mqtt_topic_shadow_report = shadow_report_topic;
    config.mqtt_topic_shadow_desired = shadow_desired_topic;
    config.mqtt_topic_ota_notify = ota_notify_topic;
    config.mqtt_topic_ota_progress = ota_progress_topic;
    config.mqtt_topic_commands = commands_topic;
    config.mqtt_topic_pc_status = pc_status_topic;
    config.mqtt_topic_inbox_changed = inbox_changed_topic;
    config.mqtt_topic_home_prefix = home_prefix_topic;
    config.activation_code = activation_code;
    config.activation_message = activation_message;
    config.has_activation_code = !activation_code.empty();
    config.aiot_registered = true;
    config.aiot_activated = true;
    ResetPairingRequest(config);
    FinalizeMqttConfig(config);
    config.has_aiot_config = HasCompleteAiotConfig(config);

    return true;
}

[[gnu::noinline]] bool DeviceCloudConfigService::PersistAiotCredentials(
    AiotRefreshContext& context) {
    auto& config = context.config;
    const auto config_generation = context.config_generation;
    const auto refresh_started_ms = context.refresh_started_ms;
    const auto token_lifetime_seconds = context.token_lifetime_seconds;
    {
        std::lock_guard<std::recursive_mutex> lock(config_mutex_);
        if (config_generation != config_generation_) {
            context.Fail("AIoT provisioning endpoint changed while refresh was in progress",
                 CloudDiagnosticCode::kCancelled);
            context.ClearBootstrap();
            return false;
        }
    }

    // Persist the autonomous credentials as one guarded transaction. The
    // credentials and MQTT connection parameters live in separate NVS
    // namespaces, so restore the complete prior snapshot if either commit
    // fails or the realtime voice descriptor cache cannot be cleared.
    bool credentials_persisted = false;
    bool generation_matches = false;
    bool rollback_ok = true;
    {
        std::lock_guard<std::recursive_mutex> lock(config_mutex_);
        generation_matches = config_generation == config_generation_;
        if (generation_matches) {
            auto previous_config = std::unique_ptr<DeviceCloudConfig>(
                new (std::nothrow) DeviceCloudConfig());
            if (previous_config == nullptr) {
                context.Fail("Not enough memory to snapshot AIoT credentials");
            } else {
                Load(*previous_config);

                std::string promoted_authority;
                bool authority_ready = true;
                if (!config.server_trust.empty()) {
                    ServerAuthority authority;
                    authority.active = {config.provisioning_url, config.server_trust, true,
                                        config.server_connect_address};
                    authority_ready = EncodeServerAuthority(authority, promoted_authority);
                }

                // Mark the candidate incomplete until both namespaces have
                // committed and the pending marker is cleared below. A reset
                // between these writes is therefore rejected by Load().
                config.aiot_pending = true;
                const bool aiot_saved = authority_ready && PersistAiotIdentity(config);
                const bool mqtt_saved = aiot_saved && PersistMqttConfig(config);
                bool realtime_voice_saved = false;
                if (aiot_saved && mqtt_saved) {
                    config.aiot_pending = false;
                    realtime_voice_saved = PersistRealtimeVoiceConfig(config);
                    if (realtime_voice_saved) {
                        bool authority_saved = true;
                        if (!config.server_trust.empty()) {
                            Settings authority_settings(kCloudNamespace, true);
                            authority_saved = authority_settings.SetString(
                                kServerAuthorityKey, promoted_authority) && authority_settings.Commit();
                            if (!authority_saved) (void)authority_settings.Commit();
                        }
                        credentials_persisted = authority_saved && PersistAiotIdentity(config);
                        // A token rotation, route move or transport refresh of a settled identity
                        // keeps its binding; a newly confirmed or different identity is a new
                        // binding. A transport refresh clears the cached MQTT namespace, so an
                        // empty previous device key is not a different identity. Only this
                        // completed transaction lifts a server rejection, and it always does so
                        // with a fresh stamp (a rejected identity loads with stamp 0 above).
                        if (credentials_persisted &&
                            (previous_config->binding_epoch == 0 || binding_rejected_ ||
                             previous_config->aiot_device_secret != config.aiot_device_secret ||
                             (!previous_config->mqtt_device_key.empty() &&
                              previous_config->mqtt_device_key != config.mqtt_device_key))) {
                            AdvanceBindingEpochLocked();
                        }
                        if (credentials_persisted) binding_rejected_ = false;
                        if (credentials_persisted && !config.server_trust.empty()) {
                            if (config.server_authority_record != promoted_authority) {
                                ++config_generation_;
                            }
                            config.server_authority_record = promoted_authority;
                            config.server_trust_pending = false;
                            config.server_requires_bound_identity = true;
                            config.cloud_generation = config_generation_;
                        }
                        // The same lock covers the commit above, so this is the stamp a Load
                        // of exactly these persisted fields would derive.
                        if (credentials_persisted) config.binding_epoch = BindingStampLocked(config);
                        config.has_aiot_config = HasCompleteAiotConfig(config);
                        if (credentials_persisted) {
                            fresh_access_token_ = config.aiot_access_token;
                            credential_freshness_.ObserveRefresh(
                                true, refresh_started_ms, token_lifetime_seconds);
                            config.aiot_token_expires_at_ms =
                                credential_freshness_.expires_at_ms();
                            credential_renewal_.ObserveToken(
                                esp_timer_get_time() / 1000, config.aiot_token_expires_at_ms);
                        }
                    }
                }

                if (!credentials_persisted) {
                    bool authority_restored = true;
                    if (!previous_config->server_authority_record.empty()) {
                        Settings authority_settings(kCloudNamespace, true);
                        authority_restored = authority_settings.SetString(
                            kServerAuthorityKey, previous_config->server_authority_record) &&
                            authority_settings.Commit();
                        if (!authority_restored) (void)authority_settings.Commit();
                    }
                    const bool realtime_voice_restored =
                        PersistRealtimeVoiceConfig(*previous_config);
                    const bool aiot_restored = PersistAiotIdentity(*previous_config);
                    const bool mqtt_restored = PersistMqttConfig(*previous_config);
                    rollback_ok = authority_restored && realtime_voice_restored && aiot_restored && mqtt_restored;
                    if (!rollback_ok) {
                        ESP_LOGE(TAG, "Failed to restore cloud credentials after AIoT transaction failure");
                        AdvanceBindingEpochLocked();
                    }
                }
            }
        }
    }
    if (!credentials_persisted) {
        if (!generation_matches) {
            context.Fail("AIoT provisioning endpoint changed while refresh was in progress",
                 CloudDiagnosticCode::kCancelled);
        } else if (!rollback_ok) {
            context.Fail("AIoT credentials state is uncertain after persistence failure");
        } else {
            context.Fail("Failed to persist AIoT credentials");
        }
        context.ClearBootstrap();
        return false;
    }
    return true;
}

bool DeviceCloudConfigService::Refresh(DeviceCloudConfig& config) {
    return Refresh(config, nullptr);
}

bool DeviceCloudConfigService::Refresh(DeviceCloudConfig& config,
                                       CloudBindingTransition* transition) {
    if (transition != nullptr) *transition = {};
    uint32_t previous_binding_epoch = 0;
    bool refreshed = false;
    {
        std::lock_guard<std::mutex> refresh_lock(refresh_mutex_);
        {
            std::lock_guard<std::recursive_mutex> config_lock(config_mutex_);
            Load(config);
            previous_binding_epoch = config.binding_epoch;
            PublishDiagnostic(CloudDiagnosticCode::kRefreshing);
        }
        if (config.provisioning_url.empty()) {
            config.provisioning_url = kDefaultProvisioningUrl;
        }
        if (!IsValidSerialProvisioningBootstrapUrl(config.provisioning_url) ||
            IsForbiddenLegacyProvisioningHost(config.provisioning_url)) {
            SetError("请配置有效的 Rodak AIoT 引导地址，不支持旧语音服务地址");
            return false;
        }
        // Canonical Rodak AIoT is the only onboarding path. A missing realtime
        // voice descriptor is a capability gap, not a reason to discard MQTT
        // credentials; the next token refresh can fill it in.
        refreshed = RefreshWithDiscovery(config) && config.has_aiot_config;
    }
    if (refreshed && transition != nullptr && config.binding_epoch != 0) {
        const bool new_identity =
            previous_binding_epoch == 0 || config.binding_epoch != previous_binding_epoch;
        transition->kind = new_identity ? CloudBindingTransitionKind::kBoundNewIdentity
                                        : CloudBindingTransitionKind::kBoundSameIdentityRefresh;
        transition->binding_epoch = config.binding_epoch;
        transition->binding_revision = config.binding_revision;
    }
    return refreshed;
}

bool DeviceCloudConfigService::RefreshWithDiscovery(DeviceCloudConfig& config) {
    const auto initial_generation = config.cloud_generation;
    bool credentials_rejected = false;
    const bool allow_pairing = !config.aiot_registered || !config.aiot_activated;
    if (RefreshAiot(config, {}, 0, allow_pairing, &credentials_rejected)) return true;
    if (credentials_rejected) { Load(config); return false; }
    Load(config);
    if (config.cloud_generation != initial_generation) return false;
    if (config.server_trust.empty() || config.server_trust_error) return false;
    // A pending enrollment must keep its request on the USB-selected endpoint;
    // discovery never moves an unconfirmed pairing to a different authority.
    if (!config.aiot_registered || !config.aiot_activated) return false;
    const auto original_url = config.provisioning_url;
    const auto original_address = config.server_connect_address;
    const auto generation = config.cloud_generation;
    const auto candidates = DiscoverServerTrustRoutes(config.server_trust);
    for (const auto& route : candidates) {
        if (route.bootstrap_url == original_url && route.connect_address == original_address) continue;
        auto candidate = std::unique_ptr<DeviceCloudConfig>(new (std::nothrow) DeviceCloudConfig);
        if (candidate == nullptr) break;
        Load(*candidate);
        if (candidate->cloud_generation != generation || candidate->server_trust_error) break;
        candidate->provisioning_url = route.bootstrap_url;
        candidate->server_connect_address = route.connect_address;
        ESP_LOGI(TAG, "Verifying candidate TLS route: address=%s endpoint=%s",
                 route.connect_address.c_str(), route.bootstrap_url.c_str());
        if (RefreshAiot(*candidate, {}, esp_timer_get_time() / 1000 + 6000, false,
                        &credentials_rejected)) {
            config = std::move(*candidate);
            ESP_LOGI(TAG, "Authenticated LAN endpoint migration completed: address=%s endpoint=%s",
                     config.server_connect_address.c_str(), config.provisioning_url.c_str());
            return true;
        }
        ESP_LOGW(TAG, "Candidate route rejected: address=%s credential_rejection=%d",
                 route.connect_address.c_str(), credentials_rejected);
        if (credentials_rejected) break;
    }
    Load(config);
    return false;
}

bool DeviceCloudConfigService::PrepareVoiceConfig(
    DeviceCloudConfig& config, const std::function<bool()>& can_continue,
    CloudDiagnosticCode* failure) {
    if (failure != nullptr) *failure = CloudDiagnosticCode::kRefreshFailed;
    bool config_admitted = false;
    const auto reject = [&](const std::string& message, CloudDiagnosticCode code) {
        if (failure != nullptr) *failure = code;
        std::lock_guard<std::recursive_mutex> config_lock(config_mutex_);
        if (config_admitted && config.cloud_generation == config_generation_ &&
            code != CloudDiagnosticCode::kCancelled) SetError(message, code);
    };
    const int64_t deadline_ms = esp_timer_get_time() / 1000 + 3000;
    const auto allowed = [&]() {
        return esp_timer_get_time() / 1000 < deadline_ms &&
               (!can_continue || can_continue());
    };
    // 等锁时别的刷新（后台续期、MQTT 恢复、另一次唤醒）正在进行，它结束时会写入自己的诊断。
    // 等锁耗尽预算只说明本次没轮上，不是凭据故障：调用方得到失败，共享诊断不改写。
    bool waited_for_refresh = false;
    const auto reject_budget = [&]() {
        const bool cancelled = can_continue && !can_continue();
        if (failure != nullptr) {
            *failure = cancelled ? CloudDiagnosticCode::kCancelled : CloudDiagnosticCode::kRefreshFailed;
        }
        if (!waited_for_refresh) {
            reject("Rodak credential preparation cancelled or timed out",
                   cancelled ? CloudDiagnosticCode::kCancelled : CloudDiagnosticCode::kRefreshFailed);
        }
    };
    std::unique_lock<std::mutex> refresh_lock(refresh_mutex_, std::defer_lock);
    while (!refresh_lock.try_lock()) {
        waited_for_refresh = true;
        if (!allowed()) {
            reject_budget();
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    {
        std::lock_guard<std::recursive_mutex> config_lock(config_mutex_);
        Load(config);
        config_admitted = true;
        // 持锁的那次刷新刚换好令牌：直接使用，不因预算在等锁中用尽而作废。
        if (waited_for_refresh && config.has_aiot_config &&
            config.aiot_access_token == fresh_access_token_ &&
            !credential_freshness_.NeedsRefresh(esp_timer_get_time() / 1000) &&
            !config.server_trust_error && !config.server_trust_pending &&
            config.aiot_registered && config.aiot_activated && !config.aiot_device_secret.empty() &&
            !config.aiot_pending && !config.has_pairing_request && !config.unbind_pending &&
            (!can_continue || can_continue())) {
            ObserveDiagnosticConfig(config);
            return true;
        }
        if (!allowed()) {
            reject_budget();
            config.aiot_token_expires_at_ms = 0;
            return false;
        }
        if (config.server_trust_error || config.server_trust_pending ||
            !config.aiot_registered || !config.aiot_activated ||
            config.aiot_device_secret.empty() || config.aiot_pending ||
            config.has_pairing_request || config.unbind_pending) {
            reject("Connect this device to Rodak in Settings first",
                     config.server_trust_error ? CloudDiagnosticCode::kTrustUnavailable
                                               : CloudDiagnosticCode::kUnconfigured);
            return false;
        }
        if (config.has_aiot_config && config.aiot_access_token == fresh_access_token_ &&
            !credential_freshness_.NeedsRefresh(esp_timer_get_time() / 1000)) {
            ObserveDiagnosticConfig(config);
            return true;
        }
        PublishDiagnostic(CloudDiagnosticCode::kRefreshing);
    }
    if (!IsValidSerialProvisioningBootstrapUrl(config.provisioning_url) ||
        IsForbiddenLegacyProvisioningHost(config.provisioning_url)) {
        reject("Configure a valid Rodak AIoT bootstrap URL in Settings",
                 CloudDiagnosticCode::kUnconfigured);
        return false;
    }
    ESP_LOGI(TAG, "Refreshing expired or unverified credentials before voice connection");
    if (!allowed()) {
        reject("Rodak credential preparation cancelled or timed out",
                 can_continue && !can_continue() ? CloudDiagnosticCode::kCancelled
                                                 : CloudDiagnosticCode::kRefreshFailed);
        config.aiot_token_expires_at_ms = 0;
        return false;
    }
    CloudDiagnosticCode refresh_failure = CloudDiagnosticCode::kRefreshFailed;
    if (!RefreshAiot(config, allowed, deadline_ms, false, nullptr, &refresh_failure)) {
        std::lock_guard<std::recursive_mutex> config_lock(config_mutex_);
        if (refresh_failure == CloudDiagnosticCode::kCancelled &&
            config.cloud_generation == config_generation_ && (!can_continue || can_continue())) {
            refresh_failure = CloudDiagnosticCode::kRefreshFailed;
            SetError("Rodak credential preparation timed out", refresh_failure);
        }
        if (failure != nullptr) *failure = refresh_failure;
        if (config.cloud_generation == config_generation_) {
            credential_freshness_.ObserveRefresh(false, 0, 0);
            credential_renewal_.Clear();
        }
        config.aiot_token_expires_at_ms = 0;
        return false;
    }
    if (config.aiot_token_expires_at_ms <= esp_timer_get_time() / 1000) {
        reject("Rodak token response has no usable expiry", CloudDiagnosticCode::kCredentialsExpired);
        return false;
    }
    return config.has_aiot_config;
}

void DeviceCloudConfigService::InvalidateAccessTokenFreshness(const std::string& rejected_token) {
    std::lock_guard<std::recursive_mutex> lock(config_mutex_);
    if (fresh_access_token_ == rejected_token) {
        fresh_access_token_.clear();
        credential_freshness_.ObserveRefresh(false, 0, 0);
        credential_renewal_.Clear();
        PublishDiagnostic(CloudDiagnosticCode::kCredentialsRejected);
    }
}

bool DeviceCloudConfigService::RenewAccessTokenIfDue() {
    const int64_t now_ms = esp_timer_get_time() / 1000;
    {
        std::lock_guard<std::recursive_mutex> config_lock(config_mutex_);
        if (!credential_renewal_.Due(now_ms)) return false;
    }
    // 唤醒、OTA 或 MQTT 恢复正在刷新时让路；它们成功后会重新安排续期。
    std::unique_lock<std::mutex> refresh_lock(refresh_mutex_, std::try_to_lock);
    if (!refresh_lock.owns_lock()) return false;
    auto config = std::unique_ptr<DeviceCloudConfig>(new (std::nothrow) DeviceCloudConfig);
    if (config == nullptr) return false;
    {
        std::lock_guard<std::recursive_mutex> config_lock(config_mutex_);
        if (!credential_renewal_.Due(now_ms)) return false;
        Load(*config);
        if (config->server_trust_error || config->server_trust_pending ||
            !config->aiot_registered || !config->aiot_activated ||
            config->aiot_device_secret.empty() || config->aiot_pending ||
            config->has_pairing_request || config->unbind_pending ||
            !config->has_aiot_config || config->aiot_access_token != fresh_access_token_) {
            credential_renewal_.Clear();
            return false;
        }
    }
    if (!IsValidSerialProvisioningBootstrapUrl(config->provisioning_url) ||
        IsForbiddenLegacyProvisioningHost(config->provisioning_url)) {
        std::lock_guard<std::recursive_mutex> config_lock(config_mutex_);
        credential_renewal_.Clear();
        return false;
    }
    ESP_LOGI(TAG, "Renewing access token before expiry");
    std::string previous_error;
    CloudDiagnosticState previous_diagnostic;
    {
        std::lock_guard<std::recursive_mutex> config_lock(config_mutex_);
        previous_error = last_error_;
        previous_diagnostic = {diagnostic_, diagnostic_updated_at_ms_, diagnostic_revision_};
    }
    // 后台没有用户在等，给足两次 HTTPS 往返的时间。
    const int64_t deadline_ms = esp_timer_get_time() / 1000 + 20000;
    const auto allowed = [deadline_ms]() { return esp_timer_get_time() / 1000 < deadline_ms; };
    bool credentials_rejected = false;
    if (RefreshAiot(*config, allowed, deadline_ms, false, &credentials_rejected)) return true;
    std::lock_guard<std::recursive_mutex> config_lock(config_mutex_);
    if (credentials_rejected || config->cloud_generation != config_generation_) {
        // 服务器拒绝或配置已换代：保留诊断，交给下一次前台准备处理。
        credential_renewal_.Clear();
        return true;
    }
    // 令牌仍有效，网络失败不是用户可见的错误：恢复续期前的诊断，稍后重试。
    last_error_ = previous_error;
    diagnostic_ = previous_diagnostic.code;
    diagnostic_updated_at_ms_ = previous_diagnostic.updated_at_ms;
    diagnostic_revision_ = previous_diagnostic.revision;
    credential_renewal_.ObserveFailure(esp_timer_get_time() / 1000);
    ESP_LOGW(TAG, "Access token renewal failed; current token stays valid until expiry");
    return true;
}

bool DeviceCloudConfigService::IsVoiceConfigCurrent(const DeviceCloudConfig& config) const {
    std::lock_guard<std::recursive_mutex> lock(config_mutex_);
    return config.cloud_generation == config_generation_;
}

uint32_t DeviceCloudConfigService::BindingEpoch() const {
    std::lock_guard<std::recursive_mutex> lock(config_mutex_);
    return binding_transition_ || binding_rejected_ ? 0 : binding_epoch_;
}

bool DeviceCloudConfigService::RunIfBindingCurrent(uint32_t binding_epoch, void (*commit)(void*),
                                                   void* context) const {
    std::lock_guard<std::recursive_mutex> lock(config_mutex_);
    if (commit == nullptr || binding_epoch == 0 || binding_transition_ || binding_rejected_ ||
        binding_epoch != binding_epoch_) {
        return false;
    }
    commit(context);
    return true;
}

bool DeviceCloudConfigService::RetireRejectedBinding(uint32_t request_generation,
                                                     uint32_t request_binding_revision) {
    // Runs before any allocation or NVS read on the rejection path, so neither a transient
    // read failure nor memory pressure can leave the rejected stamp live. Both inputs were
    // captured with the request snapshot under this lock.
    std::lock_guard<std::recursive_mutex> lock(config_mutex_);
    // Only a proven later binding shows that the rejection was for a binding already gone. A
    // configuration generation change (route move, transport refresh, uncertain persistence)
    // proves nothing about the identity, so it retires announce eligibility as well.
    if (request_binding_revision != binding_revision_) return false;
    // Advancing once retires the stamp; a repeated rejection keeps the latch and the epoch.
    if (!binding_rejected_) AdvanceBindingEpochLocked();
    binding_rejected_ = true;
    return request_generation == config_generation_;
}

void DeviceCloudConfigService::AdvanceBindingEpochLocked() {
    if (++binding_epoch_ == 0) ++binding_epoch_;
}

void DeviceCloudConfigService::SupersedeBindingLocked() {
    ++binding_revision_;
}

uint32_t DeviceCloudConfigService::BindingStampLocked(const DeviceCloudConfig& config) const {
    // Every path that leaves this settled state advances the epoch under the same lock, so a
    // stamp equal to BindingEpoch() proves the persisted identity is still the stamped binding.
    const bool settled = config.aiot_registered && config.aiot_activated &&
                         !config.aiot_device_secret.empty() && !config.aiot_pending &&
                         !config.unbind_pending && !config.has_pairing_request &&
                         !config.server_trust_error;
    return settled && !binding_transition_ && !binding_rejected_ ? binding_epoch_ : 0;
}

bool DeviceCloudConfigService::ApplyIfMqttConfigCurrent(
    const DeviceCloudConfig& snapshot, const std::function<bool()>& apply) {
    auto current = std::unique_ptr<DeviceCloudConfig>(new (std::nothrow) DeviceCloudConfig);
    if (current == nullptr || !apply) return false;
    std::lock_guard<std::recursive_mutex> lock(config_mutex_);
    // Load returns AIoT completeness, not read success; legacy MQTT-only caches
    // remain valid when their separately derived MQTT and trust gates pass.
    const bool aiot_complete = Load(*current);
    if (!current->has_mqtt_config || current->unbind_pending ||
        current->server_trust_error || current->server_trust_pending ||
        (current->server_requires_bound_identity && !aiot_complete)) return false;
    // A same-authority refresh rotates the token without changing cloud_generation_.
    // Compare the credentials and routing material under the persistence lock so
    // a voice refresh cannot supersede a previously loaded MQTT snapshot at attach.
    const auto mqtt_snapshot = [](const DeviceCloudConfig& config) {
        return std::tie(config.cloud_generation, config.binding_epoch, config.provisioning_url,
            config.server_trust.version, config.server_trust.server_id,
            config.server_trust.tls_name, config.server_trust.ca_pem,
            config.server_connect_address, config.server_trust_error,
            config.server_trust_pending, config.server_requires_bound_identity,
            config.server_authority_record, config.aiot_device_secret,
            config.aiot_access_token, config.aiot_registered, config.aiot_activated,
            config.aiot_pending, config.unbind_pending, config.unbind_server_acknowledged,
            config.mqtt_protocol_version, config.mqtt_broker_address, config.mqtt_broker_port,
            config.mqtt_username, config.mqtt_password, config.mqtt_keepalive,
            config.mqtt_device_key, config.mqtt_home_enabled, config.mqtt_http_base_url,
            config.mqtt_topic_telemetry, config.mqtt_topic_shadow_report,
            config.mqtt_topic_shadow_desired, config.mqtt_topic_ota_notify,
            config.mqtt_topic_ota_progress, config.mqtt_topic_commands,
            config.mqtt_topic_pc_status, config.mqtt_topic_home_prefix, config.has_mqtt_config);
    };
    if (mqtt_snapshot(snapshot) != mqtt_snapshot(*current)) return false;
    return apply();
}

ProvisioningUrlSaveResult DeviceCloudConfigService::SaveSerialProvisioning(
    const std::string& url, const std::string& binding_nonce, std::string& binding_proof,
    const ServerTrust* server_trust) {
    binding_proof.clear();
    std::unique_lock<std::mutex> refresh_lock(refresh_mutex_, std::try_to_lock);
    if (!refresh_lock.owns_lock()) {
        SetError("Device cloud refresh is busy; retry serial provisioning");
        return ProvisioningUrlSaveResult::kFailedRolledBack;
    }
    // Keep identity proof and endpoint invalidation in the same transaction.
    // Refresh/Unbind cannot persist an old identity or erase the proved secret
    // between those steps; Settings edits also serialize on config_mutex_.
    std::lock_guard<std::recursive_mutex> config_lock(config_mutex_);
    std::string normalized;
    if (!NormalizeSerialProvisioningBootstrapUrl(url, normalized) ||
        IsForbiddenLegacyProvisioningHost(normalized)) {
        SetError("Configure a valid Rodak AIoT bootstrap URL");
        return ProvisioningUrlSaveResult::kFailedRolledBack;
    }
    auto previous = std::unique_ptr<DeviceCloudConfig>(new (std::nothrow) DeviceCloudConfig);
    if (previous == nullptr) {
        SetError("Not enough memory to snapshot USB provisioning");
        return ProvisioningUrlSaveResult::kFailedRolledBack;
    }
    Load(*previous);
    if (previous->server_trust_error) {
        SetError("Server trust record cannot be read; provisioning was not changed");
        return ProvisioningUrlSaveResult::kFailedRolledBack;
    }
    Settings identity(kCloudNamespace, false);
    const auto registered_status = identity.ReadBool(kAiotRegisteredKey, previous->aiot_registered);
    const auto activated_status = identity.ReadBool(kAiotActivatedKey, previous->aiot_activated);
    const auto readable = [](SettingsBoolReadStatus status) {
        return status == SettingsBoolReadStatus::kOk || status == SettingsBoolReadStatus::kNotFound;
    };
    if (!readable(registered_status) || !readable(activated_status) ||
        ((previous->aiot_registered || previous->aiot_activated) &&
         (previous->aiot_device_secret.empty() || !previous->aiot_registered ||
          !previous->aiot_activated))) {
        SetError("Existing device identity is unreadable; refusing to replace it");
        return ProvisioningUrlSaveResult::kFailedRolledBack;
    }
    std::string proof;
    if (!binding_nonce.empty() && !CreateProvisioningBindingProof(binding_nonce, proof)) {
        return ProvisioningUrlSaveResult::kFailedRolledBack;
    }
    const ServerTrust* requested_trust = server_trust;
    if (requested_trust == nullptr && !previous->server_trust.empty()) {
        requested_trust = &previous->server_trust;
    }
    if (requested_trust != nullptr) {
        std::string error;
        if (!ValidateServerTrust(*requested_trust, error) ||
            !IsServerTrustBootstrap(*requested_trust, normalized) ||
            (!previous->server_trust.empty() &&
             !SameServerTrust(previous->server_trust, *requested_trust))) {
            SetError("USB server trust does not match the installed authority");
            return ProvisioningUrlSaveResult::kFailedRolledBack;
        }
        ServerAuthority authority;
        if (!previous->server_authority_record.empty() &&
            !DecodeServerAuthority(previous->server_authority_record, authority, error)) {
            SetError("Server authority record cannot be decoded");
            return ProvisioningUrlSaveResult::kFailedRolledBack;
        }
        authority.pending = {normalized, *requested_trust,
            previous->aiot_registered && previous->aiot_activated, {}};
        std::string candidate;
        if (!EncodeServerAuthority(authority, candidate)) {
            SetError("Server authority candidate cannot be encoded");
            return ProvisioningUrlSaveResult::kFailedRolledBack;
        }
        Settings settings(kCloudNamespace, true);
        // The latch is deliberately committed first: interruption cannot make
        // a missing/corrupt authority silently fall back to legacy plaintext.
        if (!settings.SetBool(kServerPinnedKey, true) || !settings.Commit() ||
            !settings.SetString(kServerAuthorityKey, candidate) || !settings.Commit()) {
            (void)settings.Commit();
            ++config_generation_;
            AdvanceBindingEpochLocked();
            SetError("Server authority persistence is uncertain; cloud access blocked");
            return ProvisioningUrlSaveResult::kStateUncertain;
        }
        ++config_generation_;
        // Installing trust for the first time, or a desktop binding attempt (nonce), is a new
        // binding. Re-provisioning the installed authority without one is a transport refresh
        // of the same identity: its registered markers stay and so does the stamp.
        if (previous->server_trust.empty() || !binding_nonce.empty()) {
            AdvanceBindingEpochLocked();
            SupersedeBindingLocked();
        }
        fresh_access_token_.clear();
        credential_freshness_.ObserveRefresh(false, 0, 0);
        credential_renewal_.Clear();
        binding_proof = std::move(proof);
        last_error_.clear();
        return ProvisioningUrlSaveResult::kSaved;
    }
    const auto result = SaveProvisioningUrl(normalized, ProvisioningUrlSaveMode::kForceRefresh);
    if (result == ProvisioningUrlSaveResult::kSaved) {
        // The desktop may bind this proof to another owner even on the same endpoint.
        if (!binding_nonce.empty()) {
            AdvanceBindingEpochLocked();
            SupersedeBindingLocked();
        }
        binding_proof = std::move(proof);
    }
    return result;
}

bool DeviceCloudConfigService::PrepareTrustSetupIdentity(std::string& device_secret) {
    device_secret.clear();
    std::lock_guard<std::recursive_mutex> config_lock(config_mutex_);
    auto current = std::unique_ptr<DeviceCloudConfig>(new (std::nothrow) DeviceCloudConfig);
    if (current == nullptr) {
        SetError("Not enough memory to inspect device identity");
        return false;
    }
    Load(*current);
    if (current->server_trust_error || !current->server_trust.empty()) {
        SetError("This device already trusts a Rodak server; use USB to change it");
        return false;
    }
    if (current->aiot_registered && current->aiot_activated) {
        SetError("This device is already bound; unbind it before first setup");
        return false;
    }
    Settings settings(kCloudNamespace, true);
    std::string secret;
    const auto status = settings.ReadString(kAiotSecretKey, secret, 512);
    if (status != SettingsStringReadStatus::kOk && status != SettingsStringReadStatus::kNotFound) {
        SetError("Failed to read device identity");
        return false;
    }
    if (status == SettingsStringReadStatus::kNotFound || secret.empty()) {
        uint8_t primary_channel = 0;
        wifi_second_chan_t secondary_channel = WIFI_SECOND_CHAN_NONE;
        // esp_fill_random requires active RF entropy for a new long-term key.
        if (esp_wifi_get_home_channel(&primary_channel, &secondary_channel) != ESP_OK) {
            SetError("WiFi must be connected before first setup");
            return false;
        }
        secret = GenerateDeviceSecret();
        if (!settings.SetString(kAiotSecretKey, secret) || !settings.Commit()) {
            (void)settings.Commit();
            SetError("Failed to persist device identity");
            return false;
        }
    }
    device_secret = std::move(secret);
    last_error_.clear();
    return true;
}

ProvisioningUrlSaveResult DeviceCloudConfigService::SaveTrustSetup(
    const ServerTrust& trust, uint16_t https_port, const std::string& connect_address,
    const std::string& request_id, const std::string& request_token) {
    // Rodak 已在 /trust 中作废旧令牌，放弃保存就会丢失这次确认；未绑定设备的后台 Refresh
    // 会周期性占用此锁（尝试默认地址失败约需 10 秒），因此等待而不是立即放弃。
    std::unique_lock<std::mutex> refresh_lock(refresh_mutex_, std::defer_lock);
    const int64_t deadline_ms = esp_timer_get_time() / 1000 + 30000;
    while (!refresh_lock.try_lock()) {
        if (esp_timer_get_time() / 1000 >= deadline_ms) {
            SetError("Device cloud refresh is busy; retry first setup");
            return ProvisioningUrlSaveResult::kFailedRolledBack;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    std::lock_guard<std::recursive_mutex> config_lock(config_mutex_);
    std::string error;
    const auto route = NormalizeServerRouteAddress(connect_address);
    const std::string bootstrap = "https://" + trust.tls_name +
        (https_port == 443 ? "" : ":" + std::to_string(https_port)) +
        "/api/v1/aiot/devices/bootstrap";
    if (!ValidateServerTrust(trust, error) || !IsServerTrustBootstrap(trust, bootstrap) ||
        route.empty() || request_id.empty() || request_token.empty()) {
        SetError("First setup returned an invalid server identity");
        return ProvisioningUrlSaveResult::kFailedRolledBack;
    }
    auto previous = std::unique_ptr<DeviceCloudConfig>(new (std::nothrow) DeviceCloudConfig);
    if (previous == nullptr) {
        SetError("Not enough memory to snapshot first setup");
        return ProvisioningUrlSaveResult::kFailedRolledBack;
    }
    Load(*previous);
    // 首次接入期间如果已经经 USB 装了信任或完成了绑定，以那边为准，不覆盖
    if (previous->server_trust_error || !previous->server_trust.empty() ||
        (previous->aiot_registered && previous->aiot_activated) ||
        previous->aiot_device_secret.empty()) {
        SetError("Device identity changed during first setup; it was not applied");
        return ProvisioningUrlSaveResult::kFailedRolledBack;
    }
    ServerAuthority authority;
    authority.pending = {bootstrap, trust, false, route};
    std::string encoded;
    if (!EncodeServerAuthority(authority, encoded)) {
        SetError("Server authority candidate cannot be encoded");
        return ProvisioningUrlSaveResult::kFailedRolledBack;
    }
    // 配对申请凭据先落盘：此后即使断电，重启后也会用固定证书继续轮询这同一申请
    previous->pairing_request_id = request_id;
    previous->pairing_request_token = request_token;
    previous->pairing_code = kTrustSetupPairingCodePlaceholder;
    previous->pairing_status = "confirmed";
    previous->aiot_pending = true;
    if (!PersistAiotIdentity(*previous)) {
        AdvanceBindingEpochLocked();
        SetError("Failed to persist first setup pairing request");
        return ProvisioningUrlSaveResult::kStateUncertain;
    }
    Settings settings(kCloudNamespace, true);
    // 与 USB 路径相同：先置位固定标记，缺失或损坏的 authority 不会回退到明文
    if (!settings.SetBool(kServerPinnedKey, true) || !settings.Commit() ||
        !settings.SetString(kServerAuthorityKey, encoded) || !settings.Commit()) {
        (void)settings.Commit();
        ++config_generation_;
        AdvanceBindingEpochLocked();
        SetError("Server authority persistence is uncertain; cloud access blocked");
        return ProvisioningUrlSaveResult::kStateUncertain;
    }
    ++config_generation_;
    // First setup is only reachable while unbound; the pending pairing stamps 0 until the
    // first confirmed token. Advance anyway so nothing stamped earlier can match afterwards.
    AdvanceBindingEpochLocked();
    SupersedeBindingLocked();
    fresh_access_token_.clear();
    credential_freshness_.ObserveRefresh(false, 0, 0);
    credential_renewal_.Clear();
    last_error_.clear();
    return ProvisioningUrlSaveResult::kSaved;
}

ProvisioningUrlSaveResult DeviceCloudConfigService::SaveProvisioningUrl(
    const std::string& url, ProvisioningUrlSaveMode mode) {
    std::lock_guard<std::recursive_mutex> lock(config_mutex_);
    const std::string requested_url = url.empty() ? kDefaultProvisioningUrl : url;
    std::string provisioning_url;
    if (!NormalizeSerialProvisioningBootstrapUrl(requested_url, provisioning_url) ||
        IsForbiddenLegacyProvisioningHost(provisioning_url)) {
        last_error_ = "不支持旧语音服务地址，请配置 Rodak AIoT 引导地址";
        return ProvisioningUrlSaveResult::kFailedRolledBack;
    }
    auto previous_config = std::unique_ptr<DeviceCloudConfig>(
        new (std::nothrow) DeviceCloudConfig());
    auto empty_config = std::unique_ptr<DeviceCloudConfig>(
        new (std::nothrow) DeviceCloudConfig());
    if (previous_config == nullptr || empty_config == nullptr) {
        last_error_ = "Not enough memory to snapshot device cloud config";
        return ProvisioningUrlSaveResult::kFailedRolledBack;
    }
    Load(*previous_config);
    if (previous_config->server_trust_error || !previous_config->server_trust.empty()) {
        if (!previous_config->server_trust_error &&
            provisioning_url == previous_config->provisioning_url &&
            mode == ProvisioningUrlSaveMode::kPreserveCredentials) {
            last_error_.clear();
            return ProvisioningUrlSaveResult::kUnchanged;
        }
        SetError("Pinned server endpoints can only be changed through authenticated discovery or USB");
        return ProvisioningUrlSaveResult::kFailedRolledBack;
    }
    Settings identity_settings(kCloudNamespace, false);
    const auto identity_status = identity_settings.ReadString(
        kAiotSecretKey, previous_config->aiot_device_secret, 512);
    if (identity_status != SettingsStringReadStatus::kOk &&
        identity_status != SettingsStringReadStatus::kNotFound) {
        SetError("Failed to read device identity; provisioning was not changed");
        return ProvisioningUrlSaveResult::kFailedRolledBack;
    }
    std::string previous_url;
    const bool same_effective_url =
        NormalizeSerialProvisioningBootstrapUrl(previous_config->provisioning_url, previous_url) &&
        previous_url == provisioning_url;
    if (mode == ProvisioningUrlSaveMode::kPreserveCredentials &&
        same_effective_url) {
        last_error_.clear();
        return ProvisioningUrlSaveResult::kUnchanged;
    }
    empty_config->realtime_voice_protocol_version = 1;
    ResetMqttConfig(*empty_config);
    empty_config->aiot_device_secret = previous_config->aiot_device_secret;
    ResetAiotCredentials(*empty_config);
    // A serial provisioning refresh on the same canonical endpoint is a
    // transport refresh, not a new ownership decision. Keep the durable
    // registered/activated markers so the next bootstrap can refresh the
    // token with the persisted device secret instead of opening pairing again.
    if (mode == ProvisioningUrlSaveMode::kForceRefresh && same_effective_url &&
        previous_config->aiot_registered && previous_config->aiot_activated) {
        empty_config->aiot_registered = true;
        empty_config->aiot_activated = true;
    }

    // An explicit provisioning request is a credential-rotation boundary.
    // Invalidate cached cloud credentials even when the URL is unchanged so
    // the next boot must fetch fresh MQTT/realtime voice credentials.

    Settings settings(kCloudNamespace, true);
    const bool url_saved = settings.SetString(kProvisioningUrlKey, provisioning_url) &&
                           settings.Commit();
    if (!url_saved) {
        (void)settings.Commit();
        Settings rollback_settings(kCloudNamespace, true);
        const bool url_restored =
            rollback_settings.SetString(kProvisioningUrlKey,
                                        previous_config->provisioning_url) &&
            rollback_settings.Commit();
        if (!url_restored) {
            ESP_LOGE(TAG, "Failed to restore provisioning URL after write failure");
            AdvanceBindingEpochLocked();
        }
        last_error_ = "Failed to persist provisioning URL";
        return ClassifyProvisioningUrlSaveFailure(url_restored, true, true);
    }
    ++config_generation_;
    // The same-endpoint forced refresh of a stamped binding keeps its stamp. Any other
    // committed save advances the epoch so a later re-binding cannot reuse a stamp taken
    // before this save.
    const bool same_stamp = mode == ProvisioningUrlSaveMode::kForceRefresh &&
                            same_effective_url && previous_config->binding_epoch != 0;
    // Only the committed identity decides whether a later binding replaced this one: a save
    // that keeps the persisted secret and settled markers keeps the binding, whatever the
    // snapshot's stamp was (a transient read or a rejection latch can zero it).
    const bool identity_kept = empty_config->aiot_registered && empty_config->aiot_activated &&
                               !empty_config->aiot_device_secret.empty();

    const bool realtime_voice_cleared = PersistRealtimeVoiceConfig(*empty_config);
    const bool aiot_cleared = realtime_voice_cleared && PersistAiotIdentity(*empty_config);
    const bool mqtt_cleared = aiot_cleared && PersistMqttConfig(*empty_config);
    if (!mqtt_cleared) {
        Settings rollback_settings(kCloudNamespace, true);
        const bool url_restored =
            rollback_settings.SetString(kProvisioningUrlKey,
                                        previous_config->provisioning_url) &&
            rollback_settings.Commit();
        const bool realtime_voice_restored = PersistRealtimeVoiceConfig(*previous_config);
        const bool aiot_restored = PersistAiotIdentity(*previous_config);
        const bool mqtt_restored = PersistMqttConfig(*previous_config);
        if (!url_restored || !realtime_voice_restored || !aiot_restored || !mqtt_restored) {
            ESP_LOGE(TAG, "Failed to restore device cloud config after credential invalidation error");
            AdvanceBindingEpochLocked();
        }
        last_error_ = "Failed to invalidate cached device cloud credentials";
        return ClassifyProvisioningUrlSaveFailure(
            url_restored, realtime_voice_restored && aiot_restored, mqtt_restored);
    }
    if (!same_stamp) AdvanceBindingEpochLocked();
    if (!identity_kept) SupersedeBindingLocked();

    last_error_.clear();
    return ProvisioningUrlSaveResult::kSaved;
}

bool DeviceCloudConfigService::Unbind(DeviceCloudConfig& config) {
    return Unbind(config, nullptr);
}

bool DeviceCloudConfigService::Unbind(DeviceCloudConfig& config,
                                      CloudBindingTransition* transition) {
    if (transition != nullptr) *transition = {};
    bool binding_changed = false;
    uint32_t post_epoch = 0;
    uint32_t post_revision = 0;
    const bool result = [&]() -> bool {
        std::lock_guard<std::mutex> refresh_lock(refresh_mutex_);
        // No stamp matches while the unbind runs. A failure that changed nothing returns the same
        // binding; once the server acknowledged or local cleanup began, the old binding is gone.
        struct TransitionEnd {
            DeviceCloudConfigService& service;
            const bool& changed;
            uint32_t& out_epoch;
            uint32_t& out_revision;
            ~TransitionEnd() {
                std::lock_guard<std::recursive_mutex> lock(service.config_mutex_);
                if (changed) {
                    service.AdvanceBindingEpochLocked();
                    service.SupersedeBindingLocked();
                    out_epoch = service.binding_epoch_;
                    out_revision = service.binding_revision_;
                }
                service.binding_transition_ = false;
            }
        } transition_end{*this, binding_changed, post_epoch, post_revision};
        {
            std::lock_guard<std::recursive_mutex> lock(config_mutex_);
            ++config_generation_;
            binding_transition_ = true;
            credential_freshness_.ObserveRefresh(false, 0, 0);
            credential_renewal_.Clear();
            Load(config);
        }
        const auto initial_action = GetDeviceUnbindRecoveryAction(
            config.unbind_pending, config.unbind_server_acknowledged,
            !config.aiot_access_token.empty());
        const std::string origin = UrlOrigin(config.provisioning_url);
        if (initial_action == DeviceUnbindRecoveryAction::kAlreadyClean) {
            SetError("设备尚未完成绑定");
            return false;
        }
        if (initial_action == DeviceUnbindRecoveryAction::kRequestServer) {
            HttpResponse response;
            std::string error;
            const bool request_ok = PerformHttpRequest(config, origin + kAiotUnbindPath, HTTP_METHOD_POST,
                                                       "{}", config.aiot_access_token,
                                                       kMaxAiotResponseBytes, response, error);
            if (!request_ok) {
                SetError(error);
                return false;
            }
            if (response.status_code < 200 || response.status_code >= 300) {
                SetError("设备解绑失败：HTTP status " +
                         std::to_string(response.status_code));
                return false;
            }
            cJSON* root = nullptr;
            cJSON* data = nullptr;
            if (response.body.empty() || !ParseResponse(response, root, data, error)) {
                SetError("设备解绑失败：" +
                         (error.empty() ? std::string("响应无效") : error));
                cJSON_Delete(root);
                return false;
            }
            const cJSON* code = cJSON_GetObjectItemCaseSensitive(root, "code");
            if (!cJSON_IsNumber(code) || code->valueint != 200) {
                SetError("设备解绑失败：服务端业务响应未成功");
                cJSON_Delete(root);
                return false;
            }
            const cJSON* status = cJSON_GetObjectItemCaseSensitive(data, "status");
            if (!cJSON_IsString(status) || status->valuestring == nullptr ||
                Lowercase(status->valuestring) != "unbound") {
                SetError("设备解绑失败：服务端未确认 unbound");
                cJSON_Delete(root);
                return false;
            }
            cJSON_Delete(root);
            binding_changed = true;
            config.unbind_server_acknowledged = true;
            config.unbind_pending = true;
            {
                std::lock_guard<std::recursive_mutex> lock(config_mutex_);
                if (!PersistAiotIdentity(config)) {
                    SetError("设备解绑确认状态持久化失败");
                    return false;
                }
            }
        }

        DeviceCloudConfig empty;
        binding_changed = true;
        empty.provisioning_url = config.provisioning_url;
        empty.server_trust = config.server_trust;
        empty.server_connect_address = config.server_connect_address;
        empty.server_authority_record = config.server_authority_record;
        empty.realtime_voice_protocol_version = 1;
        ResetMqttConfig(empty);
        ResetAiotCredentials(empty);
        ResetPairingRequest(empty);
        // Make a reset during multi-namespace cleanup fail closed. Load() rejects
        // every cloud credential while this marker remains set.
        empty.aiot_pending = true;
        empty.unbind_pending = true;
        empty.unbind_server_acknowledged = true;
        const bool aiot_invalidated = PersistAiotIdentity(empty);
        const bool mqtt_cleared = aiot_invalidated && PersistMqttConfig(empty);
        const bool realtime_voice_cleared = mqtt_cleared && PersistRealtimeVoiceConfig(empty);
        bool cleanup_committed = false;
        if (realtime_voice_cleared) {
            bool authority_saved = true;
            if (!config.server_trust.empty()) {
                ServerAuthority authority;
                authority.active = {config.provisioning_url, config.server_trust, false,
                                    config.server_connect_address};
                std::string record;
                authority_saved = EncodeServerAuthority(authority, record);
                if (authority_saved) {
                    Settings settings(kCloudNamespace, true);
                    authority_saved = settings.SetString(kServerAuthorityKey, record) && settings.Commit();
                    if (!authority_saved) (void)settings.Commit();
                }
                if (authority_saved) empty.server_authority_record = record;
            }
            empty.aiot_pending = false;
            empty.unbind_pending = false;
            empty.unbind_server_acknowledged = false;
            cleanup_committed = authority_saved && PersistAiotIdentity(empty);
        }
        if (!cleanup_committed) {
            SetError("设备解绑后清理本地凭据失败");
            config = empty;
            return false;
        }
        config = empty;
        last_error_.clear();
        return true;
    }();
    // Report the authoritative transition even if local cleanup failed after server ack.
    if (binding_changed && transition != nullptr) {
        transition->kind = CloudBindingTransitionKind::kUnbound;
        transition->binding_epoch = post_epoch;
        transition->binding_revision = post_revision;
    }
    return result;
}

std::string DeviceCloudConfigService::GetClientId() {
    std::lock_guard<std::recursive_mutex> lock(config_mutex_);
    Settings settings(kBoardNamespace, true);
    std::string uuid = settings.GetString(kUuidKey, "");
    if (uuid.empty()) {
        uuid = GenerateUuid();
        settings.SetString(kUuidKey, uuid);
    }
    return uuid;
}

std::string DeviceCloudConfigService::GetDeviceKey() {
    std::lock_guard<std::recursive_mutex> lock(config_mutex_);
    return MacAddress();
}

bool DeviceCloudConfigService::CreateProvisioningBindingProof(
    const std::string& nonce, std::string& proof) {
    proof.clear();
    if (!IsValidSerialProvisioningBindingNonce(nonce)) {
        SetError("Invalid serial provisioning binding nonce");
        return false;
    }
    std::lock_guard<std::recursive_mutex> config_lock(config_mutex_);
    Settings settings(kCloudNamespace, true);
    std::string secret;
    const auto status = settings.ReadString(kAiotSecretKey, secret, 512);
    if (status != SettingsStringReadStatus::kOk &&
        status != SettingsStringReadStatus::kNotFound) {
        SetError("Failed to read serial provisioning identity");
        return false;
    }
    if (status == SettingsStringReadStatus::kNotFound || secret.empty()) {
        uint8_t primary_channel = 0;
        wifi_second_chan_t secondary_channel = WIFI_SECOND_CHAN_NONE;
        // esp_fill_random requires active RF entropy for a new long-term key.
        if (esp_wifi_get_home_channel(&primary_channel, &secondary_channel) != ESP_OK) {
            SetError("WiFi must be started before creating the provisioning identity");
            return false;
        }
        secret = GenerateDeviceSecret();
        if (!settings.SetString(kAiotSecretKey, secret) || !settings.Commit()) {
            (void)settings.Commit();
            SetError("Failed to persist serial provisioning identity");
            return false;
        }
    }
    if (!CreateSerialProvisioningBindingProof(secret, nonce, proof)) {
        SetError("Failed to create serial provisioning binding proof");
        return false;
    }
    last_error_.clear();
    return true;
}

std::string DeviceCloudConfigService::last_error() const {
    std::lock_guard<std::recursive_mutex> lock(config_mutex_);
    return last_error_;
}

CloudDiagnosticCode DeviceCloudConfigService::diagnostic() const {
    return diagnostic_state().code;
}

CloudDiagnosticState DeviceCloudConfigService::diagnostic_state() const {
    std::lock_guard<std::recursive_mutex> lock(config_mutex_);
    if (diagnostic_generation_ != config_generation_) {
        PublishDiagnostic(CloudDiagnosticCode::kUnconfigured);
        // A changed configuration revokes older voice errors immediately; its
        // next normal Load will derive the precise trust/credential condition.
        diagnostic_initialized_ = false;
    }
    if (diagnostic_ == CloudDiagnosticCode::kReady &&
        credential_freshness_.NeedsRefresh(esp_timer_get_time() / 1000)) {
        PublishDiagnostic(CloudDiagnosticCode::kCredentialsExpired);
    }
    return {diagnostic_, diagnostic_updated_at_ms_, diagnostic_revision_};
}

void DeviceCloudConfigService::ObserveDiagnosticConfig(const DeviceCloudConfig& config) {
    CloudDiagnosticCode diagnostic;
    if (config.server_trust_error) diagnostic = CloudDiagnosticCode::kTrustUnavailable;
    else if (config.server_trust_pending || config.aiot_pending || config.unbind_pending ||
             !config.aiot_registered || !config.aiot_activated || config.aiot_device_secret.empty()) {
        diagnostic = CloudDiagnosticCode::kUnconfigured;
    } else if (config.aiot_token_expires_at_ms <= esp_timer_get_time() / 1000) {
        diagnostic = CloudDiagnosticCode::kCredentialsExpired;
    } else diagnostic = config.has_realtime_voice_config ? CloudDiagnosticCode::kReady
                                                         : CloudDiagnosticCode::kVoiceUnavailable;
    PublishDiagnostic(diagnostic);
}

void DeviceCloudConfigService::PublishDiagnostic(CloudDiagnosticCode diagnostic) const {
    diagnostic_ = diagnostic;
    diagnostic_generation_ = config_generation_;
    diagnostic_initialized_ = true;
    diagnostic_updated_at_ms_ = esp_timer_get_time() / 1000;
    diagnostic_revision_ = NextCloudDiagnosticRevision();
}

void DeviceCloudConfigService::SetError(const std::string& message, CloudDiagnosticCode diagnostic) {
    std::lock_guard<std::recursive_mutex> lock(config_mutex_);
    last_error_ = message;
    PublishDiagnostic(diagnostic);
    ESP_LOGW(TAG, "%s", CloudDiagnosticTitle(diagnostic));
}

}  // namespace rodakos
