#include "service_fixture.h"
#include "../server_trust/host_runtime.h"
#include "phone_os/voice_wake_service.h"
#include "phone_os/server_trust_transport.h"

#include <atomic>
#include <mutex>
#include <vector>
#include <chrono>
#include <condition_variable>
#include <future>
#include <limits>
#include <arpa/inet.h>

namespace {
using rodakos::DeviceCloudConfig;

void RotateToken(const std::string& token, bool include_voice = false) {
    trust_test::RespondBound();
    const auto url = rodakos::ServerTrustUrlOrigin(trust_test::BootstrapUrl()) +
                     "/api/v1/aiot/devices/auth/token";
    auto* root = cJSON_Parse(trust_test::replies[url].body.c_str());
    auto* data = cJSON_GetObjectItemCaseSensitive(root, "data");
    cJSON_ReplaceItemInObjectCaseSensitive(data, "accessToken", cJSON_CreateString(token.c_str()));
    if (include_voice) {
        auto* voice = cJSON_Parse(R"({"schema":"rodak-realtime-voice/v1","protocol":"rodak-realtime-voice",
            "protocolVersion":1,"transport":"websocket","authMode":"device-token",
            "uplink":{"codec":"opus","sampleRateHz":16000,"channels":1,"frameDurationMs":60},
            "downlink":{"codec":"opus","sampleRateHz":24000,"channels":1,"frameDurationMs":60},
            "limits":{"maxAudioFrameBytes":8192,"maxControlBytes":65536},"features":[],
            "capabilities":["session","audio-input","audio-output"],
            "events":["session.open","session.ready","input.start","input.stop","wake.detected",
                      "playback.abort","vad","output.start","output.stop","session.end","mcp","error"]})");
        const auto endpoint = "wss://" + trust_test::TestTrust().tls_name + ":9443/voice";
        cJSON_AddStringToObject(voice, "endpoint", endpoint.c_str());
        cJSON_AddItemToObject(data, "realtimeVoice", voice);
    }
    char* json = cJSON_PrintUnformatted(root);
    trust_test::replies[url].body = json;
    cJSON_free(json); cJSON_Delete(root);
}

struct Fixture {
    explicit Fixture(bool pin = true) {
        trust_test::Reset();
        trust_test::SeedBoundLegacy();
        const auto trust = trust_test::TestTrust();
        std::string proof;
        if (pin) {
            RODAK_CHECK_EQ(cloud.SaveSerialProvisioning(trust_test::BootstrapUrl(),
                std::string(64, 'a'), proof, &trust), rodakos::ProvisioningUrlSaveResult::kSaved);
        }
        trust_test::RespondBound();
        mqtt.SetVoiceWakeService(&voice);
    }
    ~Fixture() {
        mqtt_host::SetSdkHook({});
        mqtt.Stop();
        mqtt_host::JoinWorkers();
        trust_test::on_http_open = {};
    }
    void Start() {
        RODAK_CHECK(mqtt.Start());
        RODAK_CHECK(mqtt_host::WaitUntil([&] { return mqtt.IsConnected(); }));
    }
    void SetVoice(bool active) {
        auto state = voice.GetState();
        state.status = active ? rodakos::VoiceWakeStatus::kAssistantActive
                              : rodakos::VoiceWakeStatus::kDisabled;
        voice.SetState(state);
    }
    void Barrier(const DeviceCloudConfig& config) {
        mqtt_host::Message("devices/" + config.mqtt_device_key + "/commands/host-barrier", "ping");
        RODAK_CHECK(mqtt_host::WaitWorkerProcessed(mqtt_host::LastQueuedMessage()));
    }
    mqtt_host::ResetGuard reset;
    rodakos::DeviceCloudConfigService cloud;
    rodakos::OtaUpdateService ota;
    rodakos::AudioOutputService output;
    rodakos::VoiceWakeService voice;
    rodakos::UnifiedMqttService mqtt{cloud, ota, &output};
};

void StationRoute(const char* address, const char* gateway, bool notify = true) {
    if (notify) mqtt_host::GotIp(inet_addr(address), inet_addr("255.255.255.0"), inet_addr(gateway));
    else mqtt_host::SetStationRoute(inet_addr(address), inet_addr("255.255.255.0"), inet_addr(gateway));
}

void OfferRoute(const std::string& address) {
    const auto trust = trust_test::TestTrust();
    trust_test::replies.clear();
    trust_test::discoveries = {{trust.tls_name, trust.server_id, "1", 9443, {address}}};
    trust_test::RespondBoundAt(address);
}

void CheckBoundIdentity(const DeviceCloudConfig& before, const DeviceCloudConfig& after) {
    RODAK_CHECK_EQ(after.aiot_device_secret, before.aiot_device_secret);
    RODAK_CHECK_EQ(after.mqtt_device_key, before.mqtt_device_key);
    RODAK_CHECK_EQ(after.server_trust.server_id, before.server_trust.server_id);
    RODAK_CHECK_EQ(after.server_trust.ca_pem, before.server_trust.ca_pem);
    RODAK_CHECK(after.aiot_registered && after.aiot_activated);
    RODAK_CHECK_FALSE(after.has_pairing_request || after.unbind_pending || after.server_trust_pending);
    for (const auto& request : trust_test::requests) {
        RODAK_CHECK(request.url.find("binding/request") == std::string::npos);
        if (!request.body.empty()) RODAK_CHECK(request.tls_verified);
    }
}
}

RODAK_TEST("MQTT GOT_IP authenticates a numeric LAN route while the old SDK is still connected") {
    Fixture f;
    StationRoute("192.168.137.20", "192.168.137.1", false);
    f.Start();
    auto* original = mqtt_host::CurrentClient();
    DeviceCloudConfig before;
    RODAK_CHECK(f.cloud.Load(before));
    trust_test::requests.clear();
    OfferRoute("192.168.50.9");
    RODAK_CHECK(f.mqtt.IsConnected());
    StationRoute("192.168.50.20", "192.168.50.1");
    RODAK_CHECK(mqtt_host::WaitUntil([&] {
        return mqtt_host::Restarts() != 0 ||
            (mqtt_host::CurrentClient() != original && f.mqtt.IsConnected());
    }));
    RODAK_CHECK_EQ(mqtt_host::Restarts(), 0U);
    const auto tls = mqtt_host::BrokerTls();
    DeviceCloudConfig after;
    RODAK_CHECK(f.cloud.Load(after));
    f.mqtt.Stop();
    mqtt_host::JoinWorkers();
    RODAK_CHECK_EQ(mqtt_host::ClientSnapshots().size(), 2U);
    RODAK_CHECK(mqtt_host::ClientSnapshots().front().destroyed);
    RODAK_CHECK_EQ(after.server_connect_address, "192.168.50.9");
    RODAK_CHECK_EQ(after.provisioning_url, before.provisioning_url);
    RODAK_CHECK(after.cloud_generation > before.cloud_generation);
    RODAK_CHECK_EQ(tls.uri, "mqtts://192.168.50.9:8883");
    RODAK_CHECK_EQ(tls.common_name, before.server_trust.tls_name);
    RODAK_CHECK_EQ(tls.certificate, before.server_trust.ca_pem);
    RODAK_CHECK_EQ(trust_test::discovery_calls, 1U);
    CheckBoundIdentity(before, after);
    rodakos::DeviceCloudConfigService rebooted;
    DeviceCloudConfig persisted;
    RODAK_CHECK(rebooted.Load(persisted));
    RODAK_CHECK_EQ(persisted.server_connect_address, after.server_connect_address);
}

RODAK_TEST("MQTT GOT_IP during real token HTTP discovers the latest LAN before SDK attachment") {
    Fixture f;
    StationRoute("192.168.137.20", "192.168.137.1", false);
    f.Start();
    auto* original = mqtt_host::CurrentClient();
    DeviceCloudConfig before;
    RODAK_CHECK(f.cloud.Load(before));
    trust_test::requests.clear();
    OfferRoute("192.168.50.9");
    const auto changed_again = std::make_shared<std::atomic<bool>>(false);
    trust_test::on_http_open = [changed_again](const auto& url) {
        if (url != "https://192.168.50.9:9443/api/v1/aiot/devices/auth/token" ||
            changed_again->exchange(true)) return;
        OfferRoute("192.168.60.9");
        StationRoute("192.168.60.20", "192.168.60.1");
    };
    StationRoute("192.168.50.20", "192.168.50.1");
    RODAK_CHECK(mqtt_host::WaitUntil([&] {
        return mqtt_host::Restarts() != 0 ||
            (mqtt_host::CurrentClient() != original && f.mqtt.IsConnected());
    }));
    RODAK_CHECK_EQ(mqtt_host::Restarts(), 0U);
    const auto tls = mqtt_host::BrokerTls();
    f.mqtt.Stop();
    mqtt_host::JoinWorkers();
    DeviceCloudConfig after;
    RODAK_CHECK(f.cloud.Load(after));
    RODAK_CHECK(changed_again->load());
    RODAK_CHECK_EQ(after.server_connect_address, "192.168.60.9");
    RODAK_CHECK_EQ(tls.uri, "mqtts://192.168.60.9:8883");
    RODAK_CHECK_EQ(mqtt_host::ClientSnapshots().size(), 2U);
    RODAK_CHECK_EQ(trust_test::discovery_calls, 2U);
    CheckBoundIdentity(before, after);
}

RODAK_TEST("MQTT GOT_IP keeps the bound client on route TLS credential or persistence failure") {
    for (const std::string failure : {"tls", "credentials", "persistence"}) {
        Fixture f;
        StationRoute("192.168.137.20", "192.168.137.1", false);
        f.Start();
        auto* original = mqtt_host::CurrentClient();
        DeviceCloudConfig before;
        RODAK_CHECK(f.cloud.Load(before));
        trust_test::requests.clear();
        OfferRoute("192.168.50.9");
        const std::string token_url = "https://192.168.50.9:9443/api/v1/aiot/devices/auth/token";
        if (failure == "tls") trust_test::replies[token_url].tls_ok = false;
        if (failure == "credentials") {
            trust_test::replies[token_url] = {401, R"({"code":401})"};
            trust_test::discoveries.front().addresses.push_back("192.168.50.10");
            trust_test::RespondBoundAt("192.168.50.10");
        }
        if (failure == "persistence") {
            trust_test::write_error_key = "device_cloud/server_auth";
            trust_test::write_error_remaining = 1;
        }
        const auto discovered = std::make_shared<std::atomic<bool>>(false);
        trust_test::on_discovery = [discovered] { *discovered = true; };
        StationRoute("192.168.50.20", "192.168.50.1");
        RODAK_CHECK(mqtt_host::WaitUntil([&] { return discovered->load(); }));
        f.Barrier(before);
        RODAK_CHECK_EQ(mqtt_host::CurrentClient(), original);
        RODAK_CHECK(f.mqtt.IsConnected());
        f.mqtt.Stop();
        mqtt_host::JoinWorkers();
        RODAK_CHECK_EQ(mqtt_host::Restarts(), 0U);
        RODAK_CHECK_EQ(mqtt_host::ClientSnapshots().size(), 1U);
        DeviceCloudConfig after;
        RODAK_CHECK(f.cloud.Load(after));
        RODAK_CHECK_EQ(after.server_connect_address, before.server_connect_address);
        RODAK_CHECK_EQ(after.server_authority_record, before.server_authority_record);
        RODAK_CHECK_EQ(after.mqtt_password, before.mqtt_password);
        CheckBoundIdentity(before, after);
        unsigned candidate_token_requests = 0;
        for (const auto& request : trust_test::requests) {
            if (request.url == token_url) {
                ++candidate_token_requests;
                RODAK_CHECK_EQ(request.tls_verified, failure != "tls");
                RODAK_CHECK_EQ(request.body.empty(), failure == "tls");
            }
            if (failure == "credentials")
                RODAK_CHECK(request.url.find("192.168.50.10") == std::string::npos);
        }
        RODAK_CHECK_EQ(candidate_token_requests, 1U);
        if (failure == "persistence") RODAK_CHECK_EQ(trust_test::write_error_remaining, 0U);
    }
}

RODAK_TEST("MQTT reloads a real cloud rotation made while its refreshed credentials are deferred") {
    Fixture f;
    f.Start();
    auto* original = mqtt_host::CurrentClient();
    RotateToken("mqtt-first-rotation");
    trust_test::on_http_open = [&](const auto& url) {
        if (url.find("/auth/token") != std::string::npos) f.SetVoice(true);
    };
    mqtt_host::Disconnect();
    mqtt_host::RejectCredentials();
    RODAK_CHECK(mqtt_host::WaitUntil([&] {
        DeviceCloudConfig snapshot;
        return f.cloud.Load(snapshot) && snapshot.mqtt_password == "mqtt-first-rotation";
    }));
    RotateToken("voice-newer-rotation", true);
    f.cloud.InvalidateAccessTokenFreshness("mqtt-first-rotation");
    DeviceCloudConfig newer;
    RODAK_CHECK(f.cloud.PrepareVoiceConfig(newer));
    f.SetVoice(false);
    RODAK_CHECK(mqtt_host::WaitUntil([&] {
        return mqtt_host::Restarts() != 0 ||
            (mqtt_host::CurrentClient() != original && f.mqtt.IsConnected());
    }));
    RODAK_CHECK_EQ(mqtt_host::Restarts(), 0U);
    RODAK_CHECK_EQ(mqtt_host::ClientSnapshots().back().credential, "voice-newer-rotation");
    RODAK_CHECK_EQ(newer.aiot_device_secret, "existing-device-secret");
}

RODAK_TEST("MQTT admission rejects a real same generation rotation after SDK initialization begins") {
    Fixture f;
    f.Start();
    auto* original = mqtt_host::CurrentClient();
    DeviceCloudConfig before;
    RODAK_CHECK(f.cloud.Load(before));
    RotateToken("superseded-before-attach");
    std::atomic<bool> refreshed{false};
    std::atomic<unsigned> init_calls{0};
    uint32_t newer_generation = 0;
    mqtt_host::SetSdkHook([&](mqtt_host::SdkOperation operation, auto*) {
        if (operation != mqtt_host::SdkOperation::kInit || ++init_calls != 1) return;
        RotateToken("latest-at-attach", true);
        f.cloud.InvalidateAccessTokenFreshness("superseded-before-attach");
        auto voice = std::async(std::launch::async, [&] {
            DeviceCloudConfig newer;
            const bool result = f.cloud.PrepareVoiceConfig(newer);
            newer_generation = newer.cloud_generation;
            return result;
        });
        refreshed = voice.get();
    });
    mqtt_host::Disconnect();
    mqtt_host::RejectCredentials();
    RODAK_CHECK(mqtt_host::WaitUntil([&] {
        const auto clients = mqtt_host::ClientSnapshots();
        return mqtt_host::Restarts() != 0 ||
            (!clients.empty() && clients.back().connected && mqtt_host::CurrentClient() != original);
    }));
    RODAK_CHECK_EQ(mqtt_host::Restarts(), 0U);
    RODAK_CHECK(refreshed);
    RODAK_CHECK_EQ(newer_generation, before.cloud_generation);
    RODAK_CHECK(mqtt_host::CurrentClient() != original);
    const auto clients = mqtt_host::ClientSnapshots();
    RODAK_CHECK_EQ(clients.back().credential, "latest-at-attach");
    const auto events = mqtt_host::LifecycleEvents();
    bool rejected_candidate = false;
    for (const auto& client : clients) {
        if (client.credential != "superseded-before-attach") continue;
        rejected_candidate = true;
        RODAK_CHECK(client.destroyed);
        for (const auto& event : events) {
            RODAK_CHECK(event.client_id != client.id || event.action != "start");
        }
    }
    RODAK_CHECK(rejected_candidate);
}

RODAK_TEST("MQTT cannot attach credentials after real USB provisioning invalidates the loaded generation") {
    Fixture f;
    f.Start();
    RotateToken("cancelled-by-new-generation");
    std::atomic<bool> replaced{false};
    std::atomic<unsigned> init_calls{0};
    mqtt_host::SetSdkHook([&](mqtt_host::SdkOperation operation, auto*) {
        if (operation != mqtt_host::SdkOperation::kInit || ++init_calls != 1) return;
        const auto trust = trust_test::TestTrust();
        std::string proof;
        replaced = f.cloud.SaveSerialProvisioning(trust_test::BootstrapUrl(9555), "", proof,
            &trust) == rodakos::ProvisioningUrlSaveResult::kSaved;
    });
    mqtt_host::Disconnect();
    mqtt_host::RejectCredentials();
    RODAK_CHECK(mqtt_host::WaitUntil([&] {
        const auto clients = mqtt_host::ClientSnapshots();
        return mqtt_host::Restarts() != 0 || (replaced && clients.size() >= 2 &&
            (clients.back().destroyed || clients.back().connected));
    }));
    RODAK_CHECK(replaced);
    const auto events = mqtt_host::LifecycleEvents();
    for (const auto& client : mqtt_host::ClientSnapshots()) {
        if (client.credential != "cancelled-by-new-generation") continue;
        RODAK_CHECK(client.destroyed);
        for (const auto& event : events) {
            RODAK_CHECK(event.client_id != client.id || event.action != "start");
        }
    }
    DeviceCloudConfig current;
    RODAK_CHECK_FALSE(f.cloud.Load(current));
    RODAK_CHECK(current.server_trust_pending);
    RODAK_CHECK_EQ(current.provisioning_url, trust_test::BootstrapUrl(9555));
}

RODAK_TEST("MQTT retains its old client when real credential persistence or rollback fails") {
    for (bool rollback_fails : {false, true}) {
        Fixture f;
        f.Start();
        auto* original = mqtt_host::CurrentClient();
        RotateToken("never-persisted");
        trust_test::write_error_key = "unified_mqtt/password";
        if (!rollback_fails) trust_test::write_error_remaining = 1;
        mqtt_host::Disconnect();
        mqtt_host::RejectCredentials();
        RODAK_CHECK(mqtt_host::WaitUntil([&] {
            return f.cloud.last_error().find("persist") != std::string::npos;
        }));
        RODAK_CHECK_EQ(mqtt_host::Restarts(), 0U);
        RODAK_CHECK_EQ(mqtt_host::CurrentClient(), original);
        RODAK_CHECK_EQ(mqtt_host::ClientSnapshots().size(), 1U);
        DeviceCloudConfig current;
        RODAK_CHECK(f.cloud.Load(current));
        RODAK_CHECK_EQ(current.mqtt_password, "new-token");
        RODAK_CHECK_EQ(current.aiot_device_secret, "existing-device-secret");
    }
}

RODAK_TEST("MQTT starts a real legacy MQTT only cache when AIoT Load is incomplete") {
    Fixture f(false);
    trust_test::strings.erase("device_cloud/access_token");
    trust_test::strings.erase("device_cloud/device_secret");
    trust_test::strings["unified_mqtt/broker_address"] = "192.168.137.1";
    trust_test::strings["unified_mqtt/username"] = "legacy-device";
    trust_test::strings["unified_mqtt/password"] = "legacy-mqtt-token";
    trust_test::strings["unified_mqtt/device_key"] = "legacy-device";
    DeviceCloudConfig legacy;
    RODAK_CHECK_FALSE(f.cloud.Load(legacy));
    RODAK_CHECK(legacy.has_mqtt_config);
    f.Start();
    RODAK_CHECK_EQ(mqtt_host::ClientSnapshots().back().credential, "legacy-mqtt-token");
    RODAK_CHECK_EQ(mqtt_host::Restarts(), 0U);
}

RODAK_TEST("MQTT refuses a real pinned cache that requires missing AIoT credentials") {
    Fixture f;
    DeviceCloudConfig activated;
    RODAK_CHECK(f.cloud.Refresh(activated));
    trust_test::strings.erase("device_cloud/access_token");
    trust_test::replies.clear();
    DeviceCloudConfig incomplete;
    RODAK_CHECK_FALSE(f.cloud.Load(incomplete));
    RODAK_CHECK(incomplete.has_mqtt_config);
    RODAK_CHECK(incomplete.server_requires_bound_identity);
    RODAK_CHECK(f.mqtt.Start());
    RODAK_CHECK(mqtt_host::WaitUntil([&] { return !f.cloud.last_error().empty(); }));
    f.mqtt.Stop();
    mqtt_host::JoinWorkers();
    RODAK_CHECK(mqtt_host::ClientSnapshots().empty());
    RODAK_CHECK_EQ(mqtt_host::Restarts(), 0U);
}

namespace {
struct AnnounceEpochs {
    std::mutex mutex;
    std::vector<uint32_t> epochs;
    void Install(rodakos::UnifiedMqttService& mqtt) {
        mqtt.SetVoiceAnnounceHandler([this](uint32_t, bool, uint32_t epoch) {
            std::lock_guard<std::mutex> lock(mutex);
            epochs.push_back(epoch);
            return std::string();
        });
    }
    uint32_t Last() {
        std::lock_guard<std::mutex> lock(mutex);
        return epochs.empty() ? 0 : epochs.back();
    }
    size_t Count() {
        std::lock_guard<std::mutex> lock(mutex);
        return epochs.size();
    }
};

uint32_t AnnounceThrough(Fixture& f, AnnounceEpochs& probe, const DeviceCloudConfig& config,
                         const std::string& command_no) {
    const size_t before = probe.Count();
    mqtt_host::Message("devices/" + config.mqtt_device_key + "/commands/" + command_no,
                       R"({"command":"voice.announce","announceSeq":5})");
    f.Barrier(config);
    RODAK_CHECK_EQ(probe.Count(), before + 1);
    return probe.Last();
}
}

RODAK_TEST("Real cloud binding epoch survives route moves token rotation and reconnects") {
    Fixture f;
    AnnounceEpochs probe;
    probe.Install(f.mqtt);
    StationRoute("192.168.137.20", "192.168.137.1", false);
    f.Start();
    DeviceCloudConfig before;
    RODAK_CHECK(f.cloud.Load(before));
    const uint32_t epoch = f.cloud.BindingEpoch();
    RODAK_CHECK_EQ(before.binding_epoch, epoch);
    RODAK_CHECK_EQ(AnnounceThrough(f, probe, before, "epoch-initial"), epoch);

    // An authenticated LAN route move advances cloud_generation but is the same binding.
    auto* original = mqtt_host::CurrentClient();
    OfferRoute("192.168.50.9");
    StationRoute("192.168.50.20", "192.168.50.1");
    RODAK_CHECK(mqtt_host::WaitUntil([&] {
        return mqtt_host::CurrentClient() != original && f.mqtt.IsConnected();
    }));
    DeviceCloudConfig moved;
    RODAK_CHECK(f.cloud.Load(moved));
    RODAK_CHECK(moved.cloud_generation > before.cloud_generation);
    RODAK_CHECK_EQ(moved.binding_epoch, epoch);
    RODAK_CHECK_EQ(AnnounceThrough(f, probe, moved, "epoch-route"), epoch);

    // Same-identity token rotation and a plain transport reconnect keep it too.
    auto* routed = mqtt_host::CurrentClient();
    RotateToken("rotated-token");
    trust_test::RespondBoundAt("192.168.50.9");
    mqtt_host::Disconnect();
    mqtt_host::RejectCredentials();
    RODAK_CHECK(mqtt_host::WaitUntil([&] {
        return mqtt_host::CurrentClient() != routed && f.mqtt.IsConnected();
    }));
    mqtt_host::Disconnect();
    mqtt_host::Connect();
    RODAK_CHECK(mqtt_host::WaitUntil([&] { return f.mqtt.IsConnected(); }));
    DeviceCloudConfig rotated;
    RODAK_CHECK(f.cloud.Load(rotated));
    RODAK_CHECK_EQ(f.cloud.BindingEpoch(), epoch);
    RODAK_CHECK_EQ(AnnounceThrough(f, probe, rotated, "epoch-rotated"), epoch);
}

RODAK_TEST("Real cloud unbind and same-identity rebind each advance the binding epoch") {
    Fixture f;
    DeviceCloudConfig bound;
    RODAK_CHECK(f.cloud.Refresh(bound));
    const uint32_t first = f.cloud.BindingEpoch();
    RODAK_CHECK_EQ(bound.binding_epoch, first);
    const auto origin = rodakos::ServerTrustUrlOrigin(trust_test::BootstrapUrl());
    trust_test::replies[origin + "/api/v1/aiot/devices/binding/unbind"] = {200,
        R"({"code":200,"data":{"status":"unbound"}})"};
    DeviceCloudConfig unbound;
    RODAK_CHECK(f.cloud.Unbind(unbound));
    const uint32_t after_unbind = f.cloud.BindingEpoch();
    RODAK_CHECK(after_unbind != first);
    // Unbind clears the local identity. Model the server binding the same secret and device key
    // again: only the epoch distinguishes the new binding from the old one.
    RODAK_CHECK(unbound.aiot_device_secret.empty());
    trust_test::strings["device_cloud/device_secret"] = bound.aiot_device_secret;
    trust_test::booleans["device_cloud/registered"] = true;
    trust_test::booleans["device_cloud/activated"] = true;
    const auto trust = trust_test::TestTrust();
    std::string proof;
    // The explicit rebind is a desktop binding attempt, which carries a nonce.
    const auto saved = f.cloud.SaveSerialProvisioning(trust_test::BootstrapUrl(), std::string(64, 'c'),
                                                      proof, &trust);
    if (saved != rodakos::ProvisioningUrlSaveResult::kSaved) std::cerr << f.cloud.last_error() << std::endl;
    RODAK_CHECK(saved == rodakos::ProvisioningUrlSaveResult::kSaved);
    trust_test::RespondBound();
    DeviceCloudConfig rebound;
    RODAK_CHECK(f.cloud.Refresh(rebound));
    RODAK_CHECK_EQ(rebound.aiot_device_secret, bound.aiot_device_secret);
    RODAK_CHECK_EQ(rebound.mqtt_device_key, bound.mqtt_device_key);
    RODAK_CHECK(f.cloud.BindingEpoch() != first);
    RODAK_CHECK(f.cloud.BindingEpoch() != after_unbind);
    RODAK_CHECK_EQ(rebound.binding_epoch, f.cloud.BindingEpoch());
}

RODAK_TEST("Real cloud MQTT attach fence rejects a snapshot from before a USB reprovisioning") {
    Fixture f;
    AnnounceEpochs probe;
    probe.Install(f.mqtt);
    f.Start();
    DeviceCloudConfig before;
    RODAK_CHECK(f.cloud.Load(before));
    const uint32_t first = f.cloud.BindingEpoch();
    RODAK_CHECK_EQ(AnnounceThrough(f, probe, before, "fence-before"), first);
    // USB reprovisioning of the same identity lands while a replacement client initializes.
    std::atomic<unsigned> init_calls{0};
    std::atomic<bool> replaced{false};
    mqtt_host::SetSdkHook([&](mqtt_host::SdkOperation operation, auto*) {
        if (operation != mqtt_host::SdkOperation::kInit || ++init_calls != 1) return;
        const auto trust = trust_test::TestTrust();
        std::string proof;
        replaced = f.cloud.SaveSerialProvisioning(trust_test::BootstrapUrl(), "", proof, &trust) ==
                   rodakos::ProvisioningUrlSaveResult::kSaved;
        trust_test::RespondBound();
    });
    RotateToken("pre-rebind-token");
    mqtt_host::Disconnect();
    mqtt_host::RejectCredentials();
    RODAK_CHECK(mqtt_host::WaitUntil([&] {
        const auto clients = mqtt_host::ClientSnapshots();
        return mqtt_host::Restarts() != 0 || (replaced && clients.size() >= 2 &&
            (clients.back().destroyed || clients.back().connected));
    }));
    mqtt_host::SetSdkHook({});
    RODAK_CHECK(replaced);
    const auto events = mqtt_host::LifecycleEvents();
    bool rejected_candidate = false;
    for (const auto& client : mqtt_host::ClientSnapshots()) {
        if (client.credential != "pre-rebind-token") continue;
        rejected_candidate = true;
        RODAK_CHECK(client.destroyed);
        for (const auto& event : events) {
            RODAK_CHECK(event.client_id != client.id || event.action != "start");
        }
    }
    RODAK_CHECK(rejected_candidate);
    // A nonce-less USB re-provisioning of the installed authority is a transport refresh: the
    // generation fence still rejects the stale candidate, but the binding stays.
    RODAK_CHECK_EQ(f.cloud.BindingEpoch(), first);
    RODAK_CHECK(mqtt_host::CurrentClient() == nullptr ||
                mqtt_host::ClientSnapshots().back().credential != "pre-rebind-token");
    RODAK_CHECK_EQ(probe.Count(), size_t{1});
}

RODAK_TEST("Real cloud server credential rejection advances the binding epoch") {
    Fixture f;
    DeviceCloudConfig bound;
    RODAK_CHECK(f.cloud.Refresh(bound));
    const uint32_t first = f.cloud.BindingEpoch();
    const auto origin = rodakos::ServerTrustUrlOrigin(trust_test::BootstrapUrl());
    trust_test::replies[origin + "/api/v1/aiot/devices/auth/token"] = {401, R"({"code":401})"};
    DeviceCloudConfig rejected;
    RODAK_CHECK_FALSE(f.cloud.Refresh(rejected));
    RODAK_CHECK(f.cloud.BindingEpoch() != first);
}

RODAK_TEST("Real cloud stamp is derived with the loaded identity and is zero while unsettled") {
    Fixture f;
    DeviceCloudConfig bound;
    RODAK_CHECK(f.cloud.Refresh(bound));
    const uint32_t epoch = f.cloud.BindingEpoch();
    RODAK_CHECK(epoch != 0);
    RODAK_CHECK_EQ(bound.binding_epoch, epoch);
    // An identity read in a pending or unbinding state never carries the current stamp.
    trust_test::booleans["device_cloud/pending"] = true;
    DeviceCloudConfig pending;
    f.cloud.Load(pending);
    RODAK_CHECK_EQ(pending.binding_epoch, 0u);
    trust_test::booleans["device_cloud/pending"] = false;
    trust_test::booleans["device_cloud/unbind_pending"] = true;
    DeviceCloudConfig unbinding;
    f.cloud.Load(unbinding);
    RODAK_CHECK_EQ(unbinding.binding_epoch, 0u);
    trust_test::booleans["device_cloud/unbind_pending"] = false;
    DeviceCloudConfig settled;
    f.cloud.Load(settled);
    RODAK_CHECK_EQ(settled.binding_epoch, epoch);
}

RODAK_TEST("Real cloud unbind exposes no binding while running and a failed request keeps it") {
    Fixture f;
    DeviceCloudConfig bound;
    RODAK_CHECK(f.cloud.Refresh(bound));
    const uint32_t epoch = f.cloud.BindingEpoch();
    const auto origin = rodakos::ServerTrustUrlOrigin(trust_test::BootstrapUrl());
    uint32_t during = epoch;
    DeviceCloudConfig observed;
    trust_test::on_http_open = [&](const std::string& url) {
        if (url.find("/binding/unbind") == std::string::npos) return;
        during = f.cloud.BindingEpoch();
        f.cloud.Load(observed);
    };
    // The server refuses: nothing changed, so the same binding is still current afterwards.
    trust_test::replies[origin + "/api/v1/aiot/devices/binding/unbind"] = {500, R"({"code":500})"};
    DeviceCloudConfig failed;
    RODAK_CHECK_FALSE(f.cloud.Unbind(failed));
    RODAK_CHECK_EQ(during, 0u);
    RODAK_CHECK_EQ(observed.binding_epoch, 0u);
    RODAK_CHECK_EQ(f.cloud.BindingEpoch(), epoch);
    // Acknowledged unbind ends the binding even when local cleanup later succeeds.
    trust_test::replies[origin + "/api/v1/aiot/devices/binding/unbind"] = {200,
        R"({"code":200,"data":{"status":"unbound"}})"};
    DeviceCloudConfig unbound;
    RODAK_CHECK(f.cloud.Unbind(unbound));
    trust_test::on_http_open = {};
    RODAK_CHECK(f.cloud.BindingEpoch() != epoch);
    RODAK_CHECK_EQ(unbound.binding_epoch, 0u);
}

RODAK_TEST("Real cloud revocation during MQTT attach leaves no client stamped with a stale binding") {
    Fixture f;
    AnnounceEpochs probe;
    probe.Install(f.mqtt);
    f.Start();
    DeviceCloudConfig before;
    RODAK_CHECK(f.cloud.Load(before));
    const uint32_t first = f.cloud.BindingEpoch();
    const auto origin = rodakos::ServerTrustUrlOrigin(trust_test::BootstrapUrl());
    trust_test::replies[origin + "/api/v1/aiot/devices/binding/unbind"] = {200,
        R"({"code":200,"data":{"status":"unbound"}})"};
    // Revocation lands while a replacement client initializes, between its snapshot and attach.
    std::atomic<unsigned> init_calls{0};
    std::atomic<bool> revoked{false};
    mqtt_host::SetSdkHook([&](mqtt_host::SdkOperation operation, auto*) {
        if (operation != mqtt_host::SdkOperation::kInit || ++init_calls != 1) return;
        DeviceCloudConfig unbound;
        revoked = f.cloud.Unbind(unbound);
    });
    RotateToken("pre-revoke-token");
    mqtt_host::Disconnect();
    mqtt_host::RejectCredentials();
    RODAK_CHECK(mqtt_host::WaitUntil([&] {
        const auto clients = mqtt_host::ClientSnapshots();
        return revoked && clients.size() >= 2 && clients.back().destroyed;
    }));
    mqtt_host::SetSdkHook({});
    RODAK_CHECK(revoked);
    RODAK_CHECK(f.cloud.BindingEpoch() != first);
    for (const auto& client : mqtt_host::ClientSnapshots()) {
        if (client.credential == "pre-revoke-token") RODAK_CHECK(client.destroyed);
    }
    RODAK_CHECK_FALSE(f.mqtt.IsConnected());
    RODAK_CHECK_EQ(probe.Count(), size_t{0});
}

RODAK_TEST("Real cloud same endpoint transport refresh and completed rollback keep the binding") {
    trust_test::Reset();
    trust_test::SeedBoundLegacy();
    mqtt_host::ResetGuard reset;
    rodakos::DeviceCloudConfigService cloud;
    trust_test::RespondBound();
    DeviceCloudConfig legacy;
    cloud.Load(legacy);
    const auto legacy_origin = rodakos::ServerTrustUrlOrigin(legacy.provisioning_url);
    trust_test::replies[legacy.provisioning_url] = trust_test::replies[trust_test::BootstrapUrl()];
    trust_test::replies[legacy_origin + "/api/v1/aiot/devices/auth/token"] =
        trust_test::replies[rodakos::ServerTrustUrlOrigin(trust_test::BootstrapUrl()) +
                            "/api/v1/aiot/devices/auth/token"];
    DeviceCloudConfig bound;
    RODAK_CHECK(cloud.Refresh(bound));
    const uint32_t epoch = cloud.BindingEpoch();
    RODAK_CHECK(epoch != 0);
    // Unchanged URL: no-op.
    RODAK_CHECK(cloud.SaveProvisioningUrl(legacy.provisioning_url) ==
                rodakos::ProvisioningUrlSaveResult::kUnchanged);
    RODAK_CHECK_EQ(cloud.BindingEpoch(), epoch);
    // Same canonical endpoint forced transport refresh keeps the binding and its markers.
    RODAK_CHECK(cloud.SaveProvisioningUrl(legacy.provisioning_url,
        rodakos::ProvisioningUrlSaveMode::kForceRefresh) == rodakos::ProvisioningUrlSaveResult::kSaved);
    RODAK_CHECK_EQ(cloud.BindingEpoch(), epoch);
    RODAK_CHECK(cloud.Refresh(bound));
    RODAK_CHECK_EQ(cloud.BindingEpoch(), epoch);
    RODAK_CHECK_EQ(bound.binding_epoch, epoch);
    // A completed rollback of a failed endpoint change restores the same binding.
    trust_test::write_error_key = "unified_mqtt/broker_address";
    trust_test::write_error_remaining = 1;
    const auto rolled_back = cloud.SaveProvisioningUrl(
        "http://192.168.137.2:9080/api/v1/aiot/devices/bootstrap");
    trust_test::write_error_key.clear();
    RODAK_CHECK(rolled_back == rodakos::ProvisioningUrlSaveResult::kFailedRolledBack);
    RODAK_CHECK_EQ(cloud.BindingEpoch(), epoch);
    // A committed endpoint change clears the identity and starts a new binding.
    RODAK_CHECK(cloud.SaveProvisioningUrl("http://192.168.137.2:9080/api/v1/aiot/devices/bootstrap") ==
                rodakos::ProvisioningUrlSaveResult::kSaved);
    RODAK_CHECK(cloud.BindingEpoch() != epoch);
}

RODAK_TEST("Real cloud uncertain trust persistence ends the binding conservatively") {
    Fixture f;
    DeviceCloudConfig bound;
    RODAK_CHECK(f.cloud.Refresh(bound));
    const uint32_t epoch = f.cloud.BindingEpoch();
    trust_test::write_error_key = "device_cloud/server_auth";
    const auto trust = trust_test::TestTrust();
    std::string proof;
    RODAK_CHECK(f.cloud.SaveSerialProvisioning(trust_test::BootstrapUrl(), "", proof, &trust) ==
                rodakos::ProvisioningUrlSaveResult::kStateUncertain);
    trust_test::write_error_key.clear();
    RODAK_CHECK(f.cloud.BindingEpoch() != epoch);
}

RODAK_TEST("Real cloud desktop binding nonce on the installed authority is a rebind") {
    Fixture f;
    DeviceCloudConfig bound;
    RODAK_CHECK(f.cloud.Refresh(bound));
    const uint32_t epoch = f.cloud.BindingEpoch();
    const auto trust = trust_test::TestTrust();
    std::string proof;
    RODAK_CHECK(f.cloud.SaveSerialProvisioning(trust_test::BootstrapUrl(), "", proof, &trust) ==
                rodakos::ProvisioningUrlSaveResult::kSaved);
    RODAK_CHECK_EQ(f.cloud.BindingEpoch(), epoch);
    RODAK_CHECK(f.cloud.SaveSerialProvisioning(trust_test::BootstrapUrl(), std::string(64, 'b'),
                                               proof, &trust) ==
                rodakos::ProvisioningUrlSaveResult::kSaved);
    RODAK_CHECK_FALSE(proof.empty());
    RODAK_CHECK(f.cloud.BindingEpoch() != epoch);
}

namespace {
std::string TokenUrl() {
    return rodakos::ServerTrustUrlOrigin(trust_test::BootstrapUrl()) +
           "/api/v1/aiot/devices/auth/token";
}

void NoopCommit(void* ran) { *static_cast<bool*>(ran) = true; }

bool FenceRuns(rodakos::DeviceCloudConfigService& cloud, uint32_t stamp) {
    bool ran = false;
    const bool admitted = cloud.RunIfBindingCurrent(stamp, &NoopCommit, &ran);
    RODAK_CHECK_EQ(admitted, ran);
    return admitted;
}

// Every view of the binding agrees on 0: the live stamp, a fresh cache load and the fence.
void CheckRetired(rodakos::DeviceCloudConfigService& cloud, uint32_t retired) {
    RODAK_CHECK_EQ(cloud.BindingEpoch(), 0u);
    DeviceCloudConfig loaded;
    cloud.Load(loaded);
    RODAK_CHECK(loaded.aiot_registered && loaded.aiot_activated);
    RODAK_CHECK_EQ(loaded.binding_epoch, 0u);
    RODAK_CHECK_FALSE(FenceRuns(cloud, retired));
    RODAK_CHECK_FALSE(FenceRuns(cloud, 0));
}
}

RODAK_TEST("Real cloud rejection retires the current binding until a verified persisted refresh") {
    Fixture f;
    DeviceCloudConfig bound;
    RODAK_CHECK(f.cloud.Refresh(bound));
    const uint32_t retired = f.cloud.BindingEpoch();
    RODAK_CHECK(retired != 0);
    RODAK_CHECK(FenceRuns(f.cloud, retired));

    trust_test::replies[TokenUrl()] = {401, R"({"code":401})"};
    DeviceCloudConfig rejected;
    RODAK_CHECK_FALSE(f.cloud.Refresh(rejected));
    RODAK_CHECK_EQ(rejected.binding_epoch, 0u);
    CheckRetired(f.cloud, retired);
    // Repeated rejection is idempotent.
    RODAK_CHECK_FALSE(f.cloud.Refresh(rejected));
    CheckRetired(f.cloud, retired);

    // A temporary refresh failure does not restore eligibility.
    trust_test::RespondBound();
    trust_test::replies[TokenUrl()].tls_ok = false;
    DeviceCloudConfig unreachable;
    RODAK_CHECK_FALSE(f.cloud.Refresh(unreachable));
    CheckRetired(f.cloud, retired);

    // Nor does a nonce-less transport refresh of the installed authority.
    trust_test::RespondBound();
    const auto trust = trust_test::TestTrust();
    std::string proof;
    RODAK_CHECK(f.cloud.SaveSerialProvisioning(trust_test::BootstrapUrl(), "", proof, &trust) ==
                rodakos::ProvisioningUrlSaveResult::kSaved);
    CheckRetired(f.cloud, retired);

    // A completed rollback and an uncertain rollback of the credential transaction keep it.
    for (const bool rollback_fails : {false, true}) {
        trust_test::RespondBound();
        trust_test::write_error_key = "unified_mqtt/password";
        trust_test::write_error_remaining =
            rollback_fails ? std::numeric_limits<unsigned>::max() : 1;
        DeviceCloudConfig failed;
        RODAK_CHECK_FALSE(f.cloud.Refresh(failed));
        trust_test::write_error_key.clear();
        trust_test::write_error_remaining = std::numeric_limits<unsigned>::max();
        RODAK_CHECK(f.cloud.last_error().find("persist") != std::string::npos ||
                    f.cloud.last_error().find("uncertain") != std::string::npos);
        CheckRetired(f.cloud, retired);
    }

    // Only a verified refresh whose credentials completely persist restores it, freshly stamped.
    trust_test::RespondBound();
    DeviceCloudConfig restored;
    RODAK_CHECK(f.cloud.Refresh(restored));
    const uint32_t fresh = f.cloud.BindingEpoch();
    RODAK_CHECK(fresh != 0);
    RODAK_CHECK(fresh != retired);
    RODAK_CHECK_EQ(restored.binding_epoch, fresh);
    DeviceCloudConfig reloaded;
    RODAK_CHECK(f.cloud.Load(reloaded));
    RODAK_CHECK_EQ(reloaded.binding_epoch, fresh);
    RODAK_CHECK(FenceRuns(f.cloud, fresh));
    RODAK_CHECK_FALSE(FenceRuns(f.cloud, retired));
    // Ordinary same-binding token rotation after restoration keeps the fresh stamp.
    RotateToken("after-restore-token");
    DeviceCloudConfig rotated;
    RODAK_CHECK(f.cloud.Refresh(rotated));
    RODAK_CHECK_EQ(f.cloud.BindingEpoch(), fresh);
}

RODAK_TEST("Real cloud late rejection of a superseded request cannot retire the successor") {
    // Unpinned legacy endpoint: a forced same-endpoint transport refresh supersedes the
    // configuration generation without changing the binding.
    trust_test::Reset();
    trust_test::SeedBoundLegacy();
    mqtt_host::ResetGuard reset;
    rodakos::DeviceCloudConfigService cloud;
    trust_test::RespondBound();
    DeviceCloudConfig legacy;
    cloud.Load(legacy);
    const auto origin = rodakos::ServerTrustUrlOrigin(legacy.provisioning_url);
    const auto token_url = origin + "/api/v1/aiot/devices/auth/token";
    trust_test::replies[legacy.provisioning_url] = trust_test::replies[trust_test::BootstrapUrl()];
    const auto accepted = trust_test::replies[TokenUrl()];
    trust_test::replies[token_url] = accepted;
    DeviceCloudConfig bound;
    RODAK_CHECK(cloud.Refresh(bound));
    const uint32_t epoch = cloud.BindingEpoch();
    RODAK_CHECK(epoch != 0);

    // The old request is in flight when its configuration is superseded; its 401 lands late.
    trust_test::replies[token_url] = {401, R"({"code":401})"};
    bool superseded = false;
    trust_test::on_http_open = [&](const std::string& url) {
        if (url != token_url || superseded) return;
        superseded = true;
        RODAK_CHECK(cloud.SaveProvisioningUrl(legacy.provisioning_url,
            rodakos::ProvisioningUrlSaveMode::kForceRefresh) ==
            rodakos::ProvisioningUrlSaveResult::kSaved);
    };
    DeviceCloudConfig stale;
    RODAK_CHECK_FALSE(cloud.Refresh(stale));
    trust_test::on_http_open = {};
    RODAK_CHECK(superseded);
    RODAK_CHECK_EQ(cloud.BindingEpoch(), epoch);
    RODAK_CHECK(FenceRuns(cloud, epoch));
    // The successor verifies normally and keeps its binding.
    trust_test::replies[token_url] = accepted;
    DeviceCloudConfig successor;
    RODAK_CHECK(cloud.Refresh(successor));
    RODAK_CHECK_EQ(cloud.BindingEpoch(), epoch);
    RODAK_CHECK_EQ(successor.binding_epoch, epoch);

    // A late rejection of an identity that is no longer the persisted one is ignored as well.
    trust_test::replies[token_url] = {401, R"({"code":401})"};
    bool replaced = false;
    trust_test::on_http_open = [&](const std::string& url) {
        if (url != token_url || replaced) return;
        replaced = true;
        trust_test::strings["device_cloud/device_secret"] = "successor-device-secret";
    };
    DeviceCloudConfig old_identity;
    RODAK_CHECK_FALSE(cloud.Refresh(old_identity));
    trust_test::on_http_open = {};
    RODAK_CHECK(replaced);
    RODAK_CHECK(cloud.BindingEpoch() != 0);
    DeviceCloudConfig current;
    cloud.Load(current);
    RODAK_CHECK_EQ(current.aiot_device_secret, "successor-device-secret");
    RODAK_CHECK_EQ(current.binding_epoch, cloud.BindingEpoch());
}

RODAK_TEST("Real cloud MQTT reconnect after a rejection keeps announce eligibility retired") {
    Fixture f;
    f.Start();
    const uint32_t retired = f.cloud.BindingEpoch();
    RODAK_CHECK(retired != 0);
    auto* original = mqtt_host::CurrentClient();
    trust_test::replies[TokenUrl()] = {401, R"({"code":401})"};
    mqtt_host::Disconnect();
    mqtt_host::RejectCredentials();
    RODAK_CHECK(mqtt_host::WaitUntil([&] { return f.cloud.BindingEpoch() == 0; }));
    CheckRetired(f.cloud, retired);
    // An ordinary transport reconnect of the retained client does not restore eligibility.
    RODAK_CHECK_EQ(mqtt_host::CurrentClient(), original);
    mqtt_host::Connect();
    RODAK_CHECK(mqtt_host::WaitUntil([&] { return f.mqtt.IsConnected(); }));
    CheckRetired(f.cloud, retired);
    RODAK_CHECK_EQ(mqtt_host::Restarts(), 0U);
}
