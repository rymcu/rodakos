#include "phone_os/device_cloud_json.h"

#include "phone_os/realtime_voice_contract.h"
#include "phone_os/server_trust.h"

#include <algorithm>
#include <cstdint>
#include <cstring>

#if defined(RODAKOS_CLOUD_HAS_VOICE)
#define RODAKOS_CLOUD_ENABLE_VOICE (RODAKOS_CLOUD_HAS_VOICE != 0)
#elif defined(ESP_PLATFORM)
#define RODAKOS_CLOUD_ENABLE_VOICE 0
#else
#define RODAKOS_CLOUD_ENABLE_VOICE 1
#endif

namespace rodakos {
namespace {

constexpr int kDefaultMqttBrokerPort = 1883;

bool IsJsonWhitespace(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r';
}

}  // namespace

CloudJsonTree ParseCloudTokenBody(const std::string& body, bool& complete) {
    complete = false;
    const char* parse_end = nullptr;
    CloudJsonTree root(cJSON_ParseWithLengthOpts(body.data(), body.size(), &parse_end, 0),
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

void ObserveCloudTokenRejection(const cJSON* root, bool complete,
                                const CloudResponseCodeObserver* code_observer) {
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

int CloudResponseBusinessCode(const CloudHttpResponse& response,
                              const CloudResponseCodeObserver* code_observer) {
    bool complete = false;
    const CloudJsonTree root = code_observer != nullptr
        ? ParseCloudTokenBody(response.body, complete)
        : CloudJsonTree(cJSON_Parse(response.body.c_str()), &cJSON_Delete);
    if (!cJSON_IsObject(root.get())) return 0;
    const cJSON* code = cJSON_GetObjectItemCaseSensitive(root.get(), "code");
    const int value = cJSON_IsNumber(code) ? code->valueint : 0;
    ObserveCloudTokenRejection(root.get(), complete, code_observer);
    return value;
}

cJSON* CloudResponseData(cJSON* root, std::string& error) {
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

bool ParseCloudResponse(const CloudHttpResponse& response, cJSON*& root, cJSON*& data,
                        std::string& error,
                        const CloudResponseCodeObserver* code_observer) {
    if (response.status_code < 200 || response.status_code >= 300) {
        error = "AIoT HTTP status " + std::to_string(response.status_code);
        return false;
    }
    bool complete = false;
    root = code_observer != nullptr ? ParseCloudTokenBody(response.body, complete).release()
                                    : cJSON_Parse(response.body.c_str());
    if (root == nullptr) {
        error = "AIoT response is not JSON";
        return false;
    }
    // This may be the first successful decode when an earlier one ran out of memory.
    ObserveCloudTokenRejection(root, complete, code_observer);
    data = CloudResponseData(root, error);
    if (data == nullptr) {
        cJSON_Delete(root);
        root = nullptr;
        return false;
    }
    return true;
}

void AddCloudStringAlias(cJSON* object, const char* key, std::string& output) {
    if (!cJSON_IsObject(object)) {
        return;
    }
    const cJSON* value = cJSON_GetObjectItemCaseSensitive(object, key);
    if (cJSON_IsString(value) && value->valuestring != nullptr && output.empty()) {
        output = value->valuestring;
    }
}

void AddCloudIntAlias(cJSON* object, const char* key, int& output) {
    if (!cJSON_IsObject(object)) {
        return;
    }
    const cJSON* value = cJSON_GetObjectItemCaseSensitive(object, key);
    if (cJSON_IsNumber(value) && value->valueint > 0) {
        output = value->valueint;
    }
}

std::string CloudJsonToString(cJSON* root) {
    char* json = cJSON_PrintUnformatted(root);
    if (json == nullptr) {
        return "{}";
    }
    std::string result(json);
    cJSON_free(json);
    return result;
}

std::string SerializeCloudStringArray(const std::vector<std::string>& values) {
    cJSON* root = cJSON_CreateArray();
    if (root == nullptr) return "[]";
    for (const std::string& value : values) {
        cJSON_AddItemToArray(root, cJSON_CreateString(value.c_str()));
    }
    const std::string result = CloudJsonToString(root);
    cJSON_Delete(root);
    return result;
}

std::vector<std::string> ParseCloudStringArray(const std::string& encoded) {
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

bool DecodeCloudAiotCredentialsPayload(const cJSON* bootstrap_data,
                                       const cJSON* token_data,
                                       const std::string& origin,
                                       const std::string& fallback_mqtt_host,
                                       const std::string& fallback_device_key,
                                       DeviceCloudConfig& config,
                                       int& token_lifetime_seconds,
                                       std::string& error,
                                       CloudDiagnosticCode& diagnostic) {
    diagnostic = CloudDiagnosticCode::kRefreshFailed;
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

    auto* bootstrap_obj = const_cast<cJSON*>(bootstrap_data);
    auto* token_obj = const_cast<cJSON*>(token_data);

    AddCloudIntAlias(bootstrap_obj, "mqttPort", mqtt_port);
    AddCloudIntAlias(bootstrap_obj, "mqtt_port", mqtt_port);
    AddCloudStringAlias(bootstrap_obj, "mqttHost", mqtt_host);
    AddCloudStringAlias(bootstrap_obj, "mqtt_host", mqtt_host);
    if (mqtt_port <= 0 || mqtt_port > 65535) mqtt_port = kDefaultMqttBrokerPort;

    // Candidate parsing is read-only; the guarded persistence transaction
    // marks credentials pending before writing any cache.
    // Never let a cached token win over the candidate returned by this exchange.
    config.aiot_access_token.clear();
    config.aiot_registered = false;
    config.aiot_activated = false;
    if (token_obj == nullptr) {
        error = "AIoT pairing confirmation did not include credentials";
        return false;
    }
    AddCloudStringAlias(token_obj, "deviceToken", config.aiot_access_token);
    AddCloudStringAlias(token_obj, "accessToken", config.aiot_access_token);
    AddCloudStringAlias(token_obj, "token", config.aiot_access_token);
    AddCloudStringAlias(token_obj, "mqttToken", config.aiot_access_token);

    const cJSON* mqtt_info = cJSON_GetObjectItemCaseSensitive(token_obj, "unifiedMqtt");
    if (!cJSON_IsObject(mqtt_info)) {
        mqtt_info = cJSON_GetObjectItemCaseSensitive(token_obj, "unified_mqtt");
    }
    if (!cJSON_IsObject(mqtt_info)) {
        mqtt_info = cJSON_GetObjectItemCaseSensitive(token_obj, "mqttConnectInfo");
    }
    if (!cJSON_IsObject(mqtt_info)) {
        mqtt_info = cJSON_GetObjectItemCaseSensitive(token_obj, "mqtt_connect_info");
    }
    if (!cJSON_IsObject(mqtt_info)) {
        mqtt_info = cJSON_GetObjectItemCaseSensitive(token_obj, "mqtt");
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
            error = "Pinned server did not provide an MQTT TLS descriptor";
            return false;
        }
    }
    AddCloudStringAlias(mqtt_object, "brokerAddress", mqtt_host);
    AddCloudStringAlias(mqtt_object, "broker_address", mqtt_host);
    AddCloudStringAlias(mqtt_object, "host", mqtt_host);
    AddCloudStringAlias(mqtt_object, "address", mqtt_host);
    AddCloudIntAlias(mqtt_object, "protocolVersion", mqtt_protocol);
    AddCloudIntAlias(mqtt_object, "protocol_version", mqtt_protocol);
    AddCloudIntAlias(mqtt_object, "brokerPort", mqtt_port);
    AddCloudIntAlias(mqtt_object, "broker_port", mqtt_port);
    AddCloudIntAlias(mqtt_object, "port", mqtt_port);
    AddCloudStringAlias(mqtt_object, "username", mqtt_username);
    AddCloudStringAlias(mqtt_object, "password", mqtt_password);
    AddCloudStringAlias(mqtt_object, "httpBearerToken", mqtt_password);
    AddCloudStringAlias(mqtt_object, "http_bearer_token", mqtt_password);
    AddCloudStringAlias(mqtt_object, "deviceKey", mqtt_device_key);
    AddCloudStringAlias(mqtt_object, "device_key", mqtt_device_key);
    AddCloudStringAlias(mqtt_object, "httpBaseUrl", mqtt_http_base_url);
    AddCloudStringAlias(mqtt_object, "http_base_url", mqtt_http_base_url);
    AddCloudStringAlias(mqtt_object, "baseUrl", mqtt_http_base_url);
    AddCloudIntAlias(mqtt_object, "keepalive", mqtt_keepalive);
    cJSON* home_enabled = cJSON_GetObjectItemCaseSensitive(mqtt_object, "homeEnabled");
    if (!cJSON_IsNumber(home_enabled)) {
        home_enabled = cJSON_GetObjectItemCaseSensitive(mqtt_object, "home_enabled");
    }
    if (cJSON_IsNumber(home_enabled)) {
        mqtt_home_enabled = home_enabled->valueint != 0;
    }
    const cJSON* broker = cJSON_GetObjectItemCaseSensitive(mqtt_object, "broker");
    if (cJSON_IsObject(broker)) {
        AddCloudStringAlias(const_cast<cJSON*>(broker), "address", mqtt_host);
        AddCloudStringAlias(const_cast<cJSON*>(broker), "host", mqtt_host);
        AddCloudStringAlias(const_cast<cJSON*>(broker), "brokerAddress", mqtt_host);
        AddCloudIntAlias(const_cast<cJSON*>(broker), "port", mqtt_port);
        AddCloudIntAlias(const_cast<cJSON*>(broker), "brokerPort", mqtt_port);
    }
    const cJSON* topics = cJSON_GetObjectItemCaseSensitive(mqtt_object, "topics");
    if (!cJSON_IsObject(topics)) {
        topics = cJSON_GetObjectItemCaseSensitive(bootstrap_obj, "topics");
    }
    cJSON* topic_object = const_cast<cJSON*>(topics);
    AddCloudStringAlias(topic_object, "telemetry", telemetry_topic);
    AddCloudStringAlias(topic_object, "shadowReport", shadow_report_topic);
    AddCloudStringAlias(topic_object, "shadow_report", shadow_report_topic);
    AddCloudStringAlias(topic_object, "shadowDesired", shadow_desired_topic);
    AddCloudStringAlias(topic_object, "shadow_desired", shadow_desired_topic);
    AddCloudStringAlias(topic_object, "otaNotify", ota_notify_topic);
    AddCloudStringAlias(topic_object, "ota_notify", ota_notify_topic);
    AddCloudStringAlias(topic_object, "otaProgress", ota_progress_topic);
    AddCloudStringAlias(topic_object, "ota_progress", ota_progress_topic);
    AddCloudStringAlias(topic_object, "commands", commands_topic);
    AddCloudStringAlias(topic_object, "pcStatus", pc_status_topic);
    AddCloudStringAlias(topic_object, "pc_status", pc_status_topic);
    AddCloudStringAlias(topic_object, "inboxChanged", inbox_changed_topic);
    AddCloudStringAlias(topic_object, "inbox_changed", inbox_changed_topic);
    AddCloudStringAlias(topic_object, "homePrefix", home_prefix_topic);
    AddCloudStringAlias(topic_object, "home_prefix", home_prefix_topic);
    AddCloudStringAlias(token_obj, "activationCode", activation_code);
    AddCloudStringAlias(token_obj, "activation_code", activation_code);
    AddCloudStringAlias(token_obj, "activationMessage", activation_message);
    AddCloudStringAlias(token_obj, "activation_message", activation_message);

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

#if RODAKOS_CLOUD_ENABLE_VOICE
    const cJSON* realtime_voice = cJSON_GetObjectItemCaseSensitive(token_obj, "realtimeVoice");
    if (!cJSON_IsObject(realtime_voice)) {
        realtime_voice = cJSON_GetObjectItemCaseSensitive(token_obj, "realtime_voice");
    }
    if (!cJSON_IsObject(realtime_voice)) {
        realtime_voice = cJSON_GetObjectItemCaseSensitive(bootstrap_obj, "realtimeVoice");
    }
    if (!cJSON_IsObject(realtime_voice)) {
        realtime_voice = cJSON_GetObjectItemCaseSensitive(bootstrap_obj, "realtime_voice");
    }
    if (cJSON_IsObject(realtime_voice)) {
        RealtimeVoiceDescriptor voice_descriptor;
        std::string voice_error;
        if (!ParseRealtimeVoiceDescriptor(realtime_voice, voice_descriptor, voice_error)) {
            error = "Realtime voice descriptor is invalid";
            diagnostic = CloudDiagnosticCode::kVoiceUnavailable;
            return false;
        }
        if (!config.server_trust.empty() &&
            !IsServerTrustVoiceDestination(config.server_trust, config.provisioning_url,
                                           voice_descriptor.endpoint)) {
            error = "Realtime voice endpoint does not match the pinned server";
            diagnostic = CloudDiagnosticCode::kTrustUnavailable;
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
#endif

    const cJSON* token_lifetime = cJSON_GetObjectItemCaseSensitive(token_obj, "expiresIn");
    if (cJSON_IsNumber(token_lifetime) && token_lifetime->valuedouble > 0 &&
        token_lifetime->valuedouble <= INT32_MAX &&
        token_lifetime->valuedouble == token_lifetime->valueint) {
        token_lifetime_seconds = token_lifetime->valueint;
    }

    if (config.aiot_access_token.empty()) {
        error = "AIoT token response did not contain an access token";
        return false;
    }
    if (mqtt_host.empty()) {
        mqtt_host = fallback_mqtt_host;
    }
    if (mqtt_device_key.empty()) {
        mqtt_device_key = fallback_device_key;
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
        error = "MQTT descriptor does not match the pinned server";
        diagnostic = CloudDiagnosticCode::kTrustUnavailable;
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
    return true;
}

}  // namespace rodakos
