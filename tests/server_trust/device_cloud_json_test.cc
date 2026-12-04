#include "test_framework.h"

#include "phone_os/device_cloud_json.h"

#include <string>
#include <vector>

namespace {

struct ObservedCodes {
    std::vector<int> codes;
    static void Observe(void* ctx, int code) {
        static_cast<ObservedCodes*>(ctx)->codes.push_back(code);
    }
};

}  // namespace

RODAK_TEST("ParseCloudTokenBody distinguishes complete JSON from trailing garbage, NUL, and raw controls") {
    bool complete = false;
    auto tree = rodakos::ParseCloudTokenBody("{\"code\":401} \r\n\t", complete);
    RODAK_CHECK(tree != nullptr);
    RODAK_CHECK(complete);

    tree = rodakos::ParseCloudTokenBody("{\"code\":401} trailing", complete);
    RODAK_CHECK(tree != nullptr);
    RODAK_CHECK_FALSE(complete);

    std::string with_nul("{\"code\":401}");
    with_nul.push_back('\0');
    with_nul += "extra";
    tree = rodakos::ParseCloudTokenBody(with_nul, complete);
    RODAK_CHECK(tree != nullptr);
    RODAK_CHECK_FALSE(complete);

    std::string with_ctrl("{\"code\":401}");
    with_ctrl.push_back('\x07');
    tree = rodakos::ParseCloudTokenBody(with_ctrl, complete);
    RODAK_CHECK(tree != nullptr);
    RODAK_CHECK_FALSE(complete);
}

RODAK_TEST("CloudResponseBusinessCode notifies observer only for exact complete 401/403/404 codes") {
    ObservedCodes observed;
    const rodakos::CloudResponseCodeObserver observer{&ObservedCodes::Observe, &observed};

    rodakos::CloudHttpResponse exact{200, "{\"code\":403}", rodakos::CloudDiagnosticCode::kRefreshFailed};
    RODAK_CHECK_EQ(rodakos::CloudResponseBusinessCode(exact, &observer), 403);
    RODAK_CHECK_EQ(observed.codes.size(), 1U);
    RODAK_CHECK_EQ(observed.codes[0], 403);

    rodakos::CloudHttpResponse fractional{200, "{\"code\":401.5}", rodakos::CloudDiagnosticCode::kRefreshFailed};
    (void)rodakos::CloudResponseBusinessCode(fractional, &observer);
    RODAK_CHECK_EQ(observed.codes.size(), 1U);

    rodakos::CloudHttpResponse incomplete{200, "{\"code\":404}!", rodakos::CloudDiagnosticCode::kRefreshFailed};
    RODAK_CHECK_EQ(rodakos::CloudResponseBusinessCode(incomplete, &observer), 404);
    RODAK_CHECK_EQ(observed.codes.size(), 1U);
}

RODAK_TEST("DecodeCloudAiotCredentialsPayload decodes MQTT, topics, and expiresIn cleanly") {
    cJSON* bootstrap = cJSON_Parse("{\"mqttHost\":\"boot.local\",\"mqttPort\":1884}");
    cJSON* token = cJSON_Parse(
        "{\"accessToken\":\"tok-1\",\"expiresIn\":600,"
        "\"unifiedMqtt\":{\"brokerPort\":1885,\"deviceKey\":\"dev-1\",\"homeEnabled\":1,"
        "\"topics\":{\"inboxChanged\":\"devices/dev-1/inbox\"}}}");
    RODAK_CHECK(bootstrap != nullptr && token != nullptr);

    rodakos::DeviceCloudConfig config;
    int lifetime = 0;
    std::string error;
    rodakos::CloudDiagnosticCode diagnostic = rodakos::CloudDiagnosticCode::kUnconfigured;
    RODAK_CHECK(rodakos::DecodeCloudAiotCredentialsPayload(
        bootstrap, token, "http://api.local:8080", "api.local", "fallback-dev",
        config, lifetime, error, diagnostic));
    RODAK_CHECK_EQ(config.aiot_access_token, std::string("tok-1"));
    RODAK_CHECK_EQ(lifetime, 600);
    RODAK_CHECK_EQ(config.mqtt_broker_address, std::string("boot.local"));
    RODAK_CHECK_EQ(config.mqtt_broker_port, 1885);
    RODAK_CHECK_EQ(config.mqtt_device_key, std::string("dev-1"));
    RODAK_CHECK(config.mqtt_home_enabled);
    RODAK_CHECK_EQ(config.mqtt_topic_inbox_changed, std::string("devices/dev-1/inbox"));
    RODAK_CHECK_EQ(config.mqtt_http_base_url, std::string("http://api.local:8080"));

    cJSON_Delete(token);
    cJSON_Delete(bootstrap);
}
