#include "test_framework.h"
#include "../server_trust/host_runtime.h"
#include "phone_os/board_identity.h"
#include "phone_os/device_cloud_config.h"

#include <cJSON.h>

#include <string>
#include <vector>

namespace {

using rodakos::BoardIdentity;
using rodakos::DeviceCloudConfig;
using rodakos::DeviceCloudConfigService;
using rodakos::ProvisioningUrlSaveResult;
using rodakos::ResolveBoardIdentityForBoardName;

void InstallPinnedTrust(DeviceCloudConfigService& service) {
    const auto trust = trust_test::TestTrust();
    std::string proof;
    RODAK_CHECK_EQ(service.SaveSerialProvisioning(trust_test::BootstrapUrl(),
                                                  std::string(64, 'a'), proof, &trust),
                   ProvisioningUrlSaveResult::kSaved);
    RODAK_CHECK_EQ(proof.size(), 64U);
}

std::string MakeBootstrapReply(const char* product_key) {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "code", 200);
    cJSON* data = cJSON_AddObjectToObject(root, "data");
    cJSON_AddStringToObject(data, "module", "aiot");
    cJSON_AddStringToObject(data, "protocol", "rodak-aiot");
    cJSON_AddNumberToObject(data, "protocolVersion", 1);
    if (product_key != nullptr) {
        cJSON_AddStringToObject(data, "productKey", product_key);
    }
    char* encoded = cJSON_PrintUnformatted(root);
    const std::string body = encoded != nullptr ? encoded : "{}";
    cJSON_free(encoded);
    cJSON_Delete(root);
    return body;
}

std::string MakeTokenReply(const std::string& origin) {
    return R"({"code":200,"data":{"accessToken":"board-token","expiresIn":3600,"unifiedMqtt":{)"
           "\"transport\":\"mqtts\",\"broker_address\":\"" +
           trust_test::TestTrust().tls_name +
           "\",\"broker_port\":8883,\"http_base_url\":\"" + origin + "\"}}}";
}

std::string MakePairingCreateReply() {
    return R"({"code":200,"data":{"requestId":"req-board-1","requestToken":"tok-board-1",)"
           R"("pairingCode":"482910","expiresAt":"2026-12-09T00:00:00Z","status":"PENDING"}})";
}

std::string JsonField(const cJSON* object, const char* key) {
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(object, key);
    return cJSON_IsString(item) && item->valuestring != nullptr ? item->valuestring : "";
}

}  // namespace

RODAK_TEST("DeviceCloudConfigService preserves byte-identical BigSmart wire URL and payloads") {
    trust_test::Reset();
    DeviceCloudConfigService service;
    const BoardIdentity effective = service.EffectiveBoardIdentity();
    RODAK_CHECK_EQ(std::string(effective.product_key), "rymcu-bigsmart");
    RODAK_CHECK_EQ(std::string(effective.board_type), "rymcu_bigsmart");
    RODAK_CHECK_EQ(std::string(effective.device_name), "RodakOS RYMCU BigSmart");

    InstallPinnedTrust(service);
    const std::string origin = "https://" + trust_test::TestTrust().tls_name + ":9443";
    const std::string exact_bootstrap_url = trust_test::BootstrapUrl();
    trust_test::replies[exact_bootstrap_url] = {200, MakeBootstrapReply("rymcu-bigsmart"), true};
    trust_test::replies[origin + "/api/v1/aiot/devices/binding/request"] = {
        200, MakePairingCreateReply(), true};

    DeviceCloudConfig config;
    RODAK_CHECK_FALSE(service.Refresh(config));
    RODAK_CHECK_EQ(trust_test::requests.size(), 2U);
    RODAK_CHECK_EQ(trust_test::requests[0].url, exact_bootstrap_url);
    RODAK_CHECK_EQ(trust_test::requests[1].url,
                   origin + "/api/v1/aiot/devices/binding/request");

    cJSON* pairing_body = cJSON_Parse(trust_test::requests[1].body.c_str());
    RODAK_CHECK(pairing_body != nullptr);
    RODAK_CHECK_EQ(JsonField(pairing_body, "productKey"), "rymcu-bigsmart");
    RODAK_CHECK_EQ(JsonField(pairing_body, "product_key"), "rymcu-bigsmart");
    RODAK_CHECK_EQ(JsonField(pairing_body, "deviceName"), "RodakOS RYMCU BigSmart");
    RODAK_CHECK_EQ(JsonField(pairing_body, "hardwareVersion"), "rymcu_bigsmart");
    const cJSON* board = cJSON_GetObjectItemCaseSensitive(pairing_body, "board");
    RODAK_CHECK(cJSON_IsObject(board));
    RODAK_CHECK_EQ(JsonField(board, "type"), "rymcu_bigsmart");
    RODAK_CHECK_EQ(JsonField(board, "productKey"), "rymcu-bigsmart");
    cJSON_Delete(pairing_body);
}

RODAK_TEST("DeviceCloudConfigService sends parameterized BoardIdentity across DevKit boards") {
    const std::vector<BoardIdentity> boards = {
        ResolveBoardIdentityForBoardName("rymcu_esp32_devkitc", "ota_ab"),
        ResolveBoardIdentityForBoardName("rymcu_esp32c3_devkitm_1", "ota_ab"),
        ResolveBoardIdentityForBoardName("rymcu_esp32s3_devkitc_1", "ota_ab"),
    };

    for (const BoardIdentity& identity : boards) {
        trust_test::Reset();
        DeviceCloudConfigService service;
        service.SetBoardIdentityOverride(&identity);

        InstallPinnedTrust(service);
        const std::string origin = "https://" + trust_test::TestTrust().tls_name + ":9443";
        const std::string expected_bootstrap_url =
            trust_test::BootstrapUrl() + "?productKey=" + identity.product_key;

        // 1. Pairing request with omitted productKey in bootstrap response succeeds.
        trust_test::replies[expected_bootstrap_url] = {200, MakeBootstrapReply(nullptr), true};
        trust_test::replies[origin + "/api/v1/aiot/devices/binding/request"] = {
            200, MakePairingCreateReply(), true};

        DeviceCloudConfig pairing_config;
        RODAK_CHECK_FALSE(service.Refresh(pairing_config));
        RODAK_CHECK_EQ(trust_test::requests.size(), 2U);
        RODAK_CHECK_EQ(trust_test::requests[0].url, expected_bootstrap_url);

        cJSON* pairing_json = cJSON_Parse(trust_test::requests[1].body.c_str());
        RODAK_CHECK(pairing_json != nullptr);
        RODAK_CHECK_EQ(JsonField(pairing_json, "productKey"), identity.product_key);
        RODAK_CHECK_EQ(JsonField(pairing_json, "product_key"), identity.product_key);
        RODAK_CHECK_EQ(JsonField(pairing_json, "deviceName"), identity.device_name);
        RODAK_CHECK_EQ(JsonField(pairing_json, "hardwareVersion"), identity.hardware_version);
        const cJSON* board = cJSON_GetObjectItemCaseSensitive(pairing_json, "board");
        RODAK_CHECK(cJSON_IsObject(board));
        RODAK_CHECK_EQ(JsonField(board, "type"), identity.board_type);
        RODAK_CHECK_EQ(JsonField(board, "productKey"), identity.product_key);
        cJSON_Delete(pairing_json);

        // 2. Bound token exchange with matching productKey in bootstrap response succeeds.
        trust_test::Reset();
        trust_test::SeedBoundLegacy();
        DeviceCloudConfigService bound_service;
        bound_service.SetBoardIdentityOverride(&identity);
        InstallPinnedTrust(bound_service);

        trust_test::replies[expected_bootstrap_url] = {
            200, MakeBootstrapReply(identity.product_key), true};
        trust_test::replies[origin + "/api/v1/aiot/devices/auth/token"] = {
            200, MakeTokenReply(origin), true};

        DeviceCloudConfig bound_config;
        RODAK_CHECK(bound_service.Refresh(bound_config));
        RODAK_CHECK(bound_config.has_mqtt_config);
        RODAK_CHECK_EQ(trust_test::requests.size(), 2U);
        RODAK_CHECK_EQ(trust_test::requests[0].url, expected_bootstrap_url);
        RODAK_CHECK_EQ(trust_test::requests[1].url, origin + "/api/v1/aiot/devices/auth/token");

        cJSON* token_json = cJSON_Parse(trust_test::requests[1].body.c_str());
        RODAK_CHECK(token_json != nullptr);
        RODAK_CHECK_EQ(JsonField(token_json, "productKey"), identity.product_key);
        cJSON_Delete(token_json);

        // 3. Mismatched productKey in bootstrap response fails closed before token exchange.
        trust_test::requests.clear();
        trust_test::replies[expected_bootstrap_url] = {
            200, MakeBootstrapReply("rymcu-bigsmart"), true};
        DeviceCloudConfig rejected_config;
        RODAK_CHECK_FALSE(bound_service.Refresh(rejected_config));
        RODAK_CHECK_EQ(trust_test::requests.size(), 1U);
    }
}
