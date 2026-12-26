#include "service_fixture.h"
#include "phone_os/appearance_service.h"
#include "phone_os/mqtt_dispatch_handler.h"
#include "phone_os/mqtt_ota_appearance_handler.h"
#include "rodakos_adapters/wifi_adapter.h"

#include <atomic>
#include <chrono>
#include <future>
#include <mutex>
#include <string>
#include <vector>

using namespace mqtt_host;

namespace {
const std::string kInboxTopic = "devices/test-device/inbox/changed";

struct WiFiTrialProbe final : WiFiAdapter {
    std::atomic<uint32_t> generation{1};
    std::atomic<uint32_t> reported{0};
    std::atomic<unsigned> calls{0};

    uint32_t CloudLinkGeneration() const override { return generation.load(); }
    void NotifyCloudReachable(uint32_t link) override {
        reported = link;
        ++calls;
    }
    bool Init() override { return true; }
    void Deinit() override {}
    bool StartScan(std::function<void(const std::vector<WiFiScanResult>&)>) override { return false; }
    bool Connect(const std::string&, const std::string&, std::function<void(WiFiStatus)>) override {
        return false;
    }
    void Disconnect() override {}
    bool DisconnectAndWait(uint32_t) override { return false; }
    WiFiStatus GetStatus() const override { return WiFiStatus::kConnected; }
    std::string GetConnectedSSID() const override { return {}; }
    std::string GetIPAddress() const override { return {}; }
    WiFiLinkInfo GetLinkInfo() const override { return {}; }
    bool LastFailureWasAuthRejected() const override { return false; }
    std::string AuthRejectedSSID() const override { return {}; }
};

struct Probe {
    std::mutex mutex;
    std::vector<std::string> payloads;
    std::vector<uint32_t> bindings;
    std::atomic<unsigned> connected{0};
    std::string reply;

    static void Topic(void* context, const std::string& payload) {
        auto* self = static_cast<Probe*>(context);
        std::lock_guard<std::mutex> lock(self->mutex);
        self->payloads.push_back(payload);
    }
    static void Connected(void* context) { ++static_cast<Probe*>(context)->connected; }
    static bool Command(void* context, const rodakos::MqttCommandRequest& request, cJSON* result,
                        std::string& error_code) {
        auto* self = static_cast<Probe*>(context);
        std::lock_guard<std::mutex> lock(self->mutex);
        self->bindings.push_back(request.binding_epoch);
        error_code = self->reply;
        if (error_code.empty()) cJSON_AddNumberToObject(result, "calls", self->bindings.size());
        return error_code.empty();
    }
    size_t Payloads() {
        std::lock_guard<std::mutex> lock(mutex);
        return payloads.size();
    }
    std::string LastPayload() {
        std::lock_guard<std::mutex> lock(mutex);
        return payloads.empty() ? std::string() : payloads.back();
    }
    std::vector<uint32_t> Bindings() {
        std::lock_guard<std::mutex> lock(mutex);
        return bindings;
    }
    rodakos::MqttTopicRoute InboxRoute() {
        return {&rodakos::DeviceCloudConfig::mqtt_topic_inbox_changed, "/inbox/changed", Topic, this};
    }
    rodakos::MqttCommandRoute CommandRoute(const char* name, bool binding_scoped = false) {
        return {name, binding_scoped, Command, this};
    }
};

void ListInboxTopic(const std::string& topic = kInboxTopic) {
    auto config = Config();
    config.mqtt_topic_inbox_changed = topic;
    SetConfig(config);
}

void SetBindingEpoch(uint32_t epoch) {
    auto config = Config();
    config.binding_epoch = epoch;
    SetConfig(config);
}

std::string Ack(Fixture& fixture, const std::string& number, const std::string& payload) {
    const std::string topic = "devices/test-device/commands/" + number;
    const size_t previous = Publications().size();
    Message(topic, payload, payload.size() > 1);
    fixture.Barrier();
    std::string result;
    RODAK_CHECK(WaitUntil([&]() {
        const auto items = Publications();
        for (size_t index = previous; index < items.size(); ++index)
            if (items[index].topic == topic + "/ack") { result = items[index].payload; return true; }
        return false;
    }));
    return result;
}

size_t AckCount(const std::string& number) {
    size_t count = 0;
    for (const auto& item : Publications())
        if (item.topic == "devices/test-device/commands/" + number + "/ack") ++count;
    return count;
}

std::string Field(const std::string& ack, const char* name) {
    const auto json = Parse(ack);
    const char* value = cJSON_GetStringValue(Get(json.get(), name));
    return value != nullptr ? value : "";
}

void Replace(Fixture& fixture, esp_mqtt_client_handle_t original) {
    Disconnect();
    RejectCredentials();
    RODAK_CHECK(WaitUntil([&]() {
        return CurrentClient() != nullptr && CurrentClient() != original && fixture.service.IsConnected();
    }));
}
}  // namespace

RODAK_TEST("dispatch table bounds every registration and rejects duplicates and empty routes") {
    rodakos::MqttDispatchTable table;
    Probe probe;
    RODAK_CHECK(table.AddTopic(probe.InboxRoute()));
    RODAK_CHECK_FALSE(table.AddTopic(probe.InboxRoute()));
    RODAK_CHECK(table.AddTopic({&rodakos::DeviceCloudConfig::mqtt_topic_pc_status, "/pc_status",
                                Probe::Topic, &probe}));
    RODAK_CHECK_FALSE(table.AddTopic({&rodakos::DeviceCloudConfig::mqtt_topic_commands, "/x",
                                      Probe::Topic, &probe}));
    rodakos::MqttDispatchTable empty_routes;
    RODAK_CHECK_FALSE(empty_routes.AddTopic({nullptr, "/inbox/changed", Probe::Topic, &probe}));
    RODAK_CHECK_FALSE(empty_routes.AddTopic({&rodakos::DeviceCloudConfig::mqtt_topic_inbox_changed,
                                             "", Probe::Topic, &probe}));
    RODAK_CHECK_FALSE(empty_routes.AddTopic({&rodakos::DeviceCloudConfig::mqtt_topic_inbox_changed,
                                             "/inbox/changed", nullptr, &probe}));
    RODAK_CHECK_FALSE(empty_routes.AddCommand({nullptr, false, Probe::Command, &probe}));
    RODAK_CHECK_FALSE(empty_routes.AddCommand({"", false, Probe::Command, &probe}));
    RODAK_CHECK_FALSE(empty_routes.AddCommand({"named", false, nullptr, &probe}));
    RODAK_CHECK_FALSE(empty_routes.AddConnected({nullptr, &probe}));

    for (const char* name : {"a", "b", "c", "d"}) RODAK_CHECK(table.AddCommand(probe.CommandRoute(name)));
    RODAK_CHECK_FALSE(table.AddCommand(probe.CommandRoute("e")));
    RODAK_CHECK(table.FindCommand("e") == nullptr);
    RODAK_CHECK(table.FindCommand("d") != nullptr);
    RODAK_CHECK(table.AddConnected({Probe::Connected, &probe}));
    RODAK_CHECK(table.AddConnected({Probe::Connected, &probe}));
    RODAK_CHECK_FALSE(table.AddConnected({Probe::Connected, &probe}));

    rodakos::MqttDispatchTable sealed;
    sealed.Seal();
    RODAK_CHECK_FALSE(sealed.AddTopic(probe.InboxRoute()));
    RODAK_CHECK_FALSE(sealed.AddCommand(probe.CommandRoute("a")));
    RODAK_CHECK_FALSE(sealed.AddConnected({Probe::Connected, &probe}));
}

RODAK_TEST("dispatch subscription requires the listed topic to match this device key") {
    Probe probe;
    const auto route = probe.InboxRoute();
    rodakos::DeviceCloudConfig config;
    config.mqtt_device_key = "test-device";
    RODAK_CHECK(rodakos::MqttDispatchTable::SubscriptionTopic(config, route).empty());
    config.mqtt_topic_inbox_changed = "devices/other-device/inbox/changed";
    RODAK_CHECK(rodakos::MqttDispatchTable::SubscriptionTopic(config, route).empty());
    config.mqtt_topic_inbox_changed = kInboxTopic;
    RODAK_CHECK_EQ(rodakos::MqttDispatchTable::SubscriptionTopic(config, route), kInboxTopic);
    config.mqtt_device_key.clear();
    config.mqtt_topic_inbox_changed = "devices//inbox/changed";
    RODAK_CHECK(rodakos::MqttDispatchTable::SubscriptionTopic(config, route).empty());
}

RODAK_TEST("service routes are fixed once the service has started") {
    Fixture fixture;
    Probe probe;
    // Ping and voice.announce occupy two of the four command slots.
    RODAK_CHECK_FALSE(fixture.service.RegisterCommandRoute(probe.CommandRoute("ping")));
    RODAK_CHECK_FALSE(fixture.service.RegisterCommandRoute(probe.CommandRoute("voice.announce")));
    RODAK_CHECK(fixture.service.RegisterCommandRoute(probe.CommandRoute("host.one")));
    RODAK_CHECK(fixture.service.RegisterCommandRoute(probe.CommandRoute("host.two")));
    RODAK_CHECK_FALSE(fixture.service.RegisterCommandRoute(probe.CommandRoute("host.three")));
    fixture.Start();
    RODAK_CHECK_FALSE(fixture.service.RegisterTopicRoute(probe.InboxRoute()));
    RODAK_CHECK_FALSE(fixture.service.RegisterConnectedHook({Probe::Connected, &probe}));
    fixture.service.Stop();
    JoinWorkers();
    // Stop does not reopen registration; a restart keeps the original table.
    RODAK_CHECK_FALSE(fixture.service.RegisterTopicRoute(probe.InboxRoute()));
    fixture.Start();
    RODAK_CHECK_EQ(Field(Ack(fixture, "after-restart", "{\"command\":\"host.one\"}"), "status"), "ok");
}

RODAK_TEST("topic route receives reassembled current-epoch payloads and ignores unlisted topics") {
    Fixture fixture;
    Probe probe;
    ListInboxTopic();
    RODAK_CHECK(fixture.service.RegisterTopicRoute(probe.InboxRoute()));
    fixture.Start();
    const std::string signal = "{\"cursor\":\"" + std::string(96, 'c') + "\"}";
    Message(kInboxTopic, signal, true);
    fixture.Barrier();
    RODAK_CHECK_EQ(probe.Payloads(), size_t{1});
    RODAK_CHECK_EQ(probe.LastPayload(), signal);
    Message("devices/test-device/inbox/other", "{}");
    fixture.Barrier();
    RODAK_CHECK_EQ(probe.Payloads(), size_t{1});
}

RODAK_TEST("topic route without a listed topic never dispatches") {
    Fixture fixture;
    Probe probe;
    RODAK_CHECK(fixture.service.RegisterTopicRoute(probe.InboxRoute()));
    fixture.Start();
    Message(kInboxTopic, "{}");
    fixture.Barrier();
    RODAK_CHECK_EQ(probe.Payloads(), size_t{0});
}

RODAK_TEST("topic route drops a message dequeued before a reconnect") {
    Fixture fixture;
    Probe probe;
    ListInboxTopic();
    RODAK_CHECK(fixture.service.RegisterTopicRoute(probe.InboxRoute()));
    fixture.Start();
    PauseDequeue(true);
    Message(kInboxTopic, "{\"stale\":true}", true);
    RODAK_CHECK(WaitDequeued());
    Disconnect();
    Connect();
    PauseDequeue(false);
    fixture.Barrier();
    RODAK_CHECK_EQ(probe.Payloads(), size_t{0});
    Message(kInboxTopic, "{\"current\":true}");
    fixture.Barrier();
    RODAK_CHECK_EQ(probe.LastPayload(), "{\"current\":true}");
}

RODAK_TEST("topic route drops a message from a replaced client generation") {
    Fixture fixture;
    Probe probe;
    ListInboxTopic();
    RODAK_CHECK(fixture.service.RegisterTopicRoute(probe.InboxRoute()));
    fixture.Start();
    auto* original = CurrentClient();
    PauseDequeue(true);
    Message(kInboxTopic, "{\"stale\":true}");
    RODAK_CHECK(WaitDequeued());
    auto config = Config();
    config.mqtt_password = "test-token-2";
    SetConfig(config);
    Disconnect();
    RejectCredentials();
    PauseDequeue(false);
    RODAK_CHECK(WaitUntil([&]() {
        return CurrentClient() != nullptr && CurrentClient() != original && fixture.service.IsConnected();
    }));
    fixture.Barrier();
    RODAK_CHECK_EQ(probe.Payloads(), size_t{0});
}

RODAK_TEST("connected hooks run in registration order after every successful connect") {
    Fixture fixture;
    Probe first;
    Probe second;
    RODAK_CHECK(fixture.service.RegisterConnectedHook({Probe::Connected, &first}));
    RODAK_CHECK(fixture.service.RegisterConnectedHook({Probe::Connected, &second}));
    fixture.Start();
    RODAK_CHECK(WaitUntil([&]() { return first.connected.load() == 1 && second.connected.load() == 1; }));
    Disconnect();
    RODAK_CHECK_EQ(first.connected.load(), 1u);
    Connect();
    RODAK_CHECK(WaitUntil([&]() { return first.connected.load() == 2 && second.connected.load() == 2; }));
}

RODAK_TEST("WiFi trial receives the link at MQTT connect even when worker delivery is delayed") {
    WiFiTrialProbe wifi;
    Fixture fixture;
    RODAK_CHECK(fixture.service.SetWiFiTrialObserver(&wifi));
    fixture.Start();
    RODAK_CHECK_FALSE(fixture.service.SetWiFiTrialObserver(nullptr));
    RODAK_CHECK_EQ(wifi.reported.load(), 1u);
    PauseDequeue(true);
    Message("unused", "{}");
    RODAK_CHECK(WaitDequeued());
    Disconnect();
    wifi.generation = 2;
    Connect();
    wifi.generation = 3;
    PauseDequeue(false);
    RODAK_CHECK(WaitUntil([&]() { return wifi.calls.load() == 2; }));
    RODAK_CHECK_EQ(wifi.reported.load(), 2u);
    Disconnect();
    Connect();
    RODAK_CHECK(WaitUntil([&]() { return wifi.reported.load() == 3; }));
}

RODAK_TEST("WiFi trial ignores an MQTT epoch superseded during connected hooks") {
    WiFiTrialProbe wifi;
    Fixture fixture;
    RODAK_CHECK(fixture.service.SetWiFiTrialObserver(&wifi));
    RODAK_CHECK(fixture.service.RegisterConnectedHook({
        .handle = [](void* context) {
            auto& probe = *static_cast<WiFiTrialProbe*>(context);
            if (probe.generation.load() == 1) {
                Disconnect();
                probe.generation = 2;
                Connect();
            }
        },
        .context = &wifi,
    }));
    fixture.Start();
    RODAK_CHECK(WaitUntil([&]() { return wifi.reported.load() == 2; }));
    RODAK_CHECK_EQ(wifi.calls.load(), 1u);
}

RODAK_TEST("command route runs once per ledger admission and replays raw-byte results") {
    Fixture fixture;
    Probe probe;
    RODAK_CHECK(fixture.service.RegisterCommandRoute(probe.CommandRoute("host.echo")));
    fixture.Start();
    const std::string request = "{\"command\":\"host.echo\"}";
    const auto first = Ack(fixture, "echo-1", request);
    RODAK_CHECK_EQ(Field(first, "status"), "ok");
    RODAK_CHECK_EQ(Ack(fixture, "echo-1", request), first);
    // Same JSON meaning, different raw bytes: the ledger keeps its own conflict result.
    RODAK_CHECK_EQ(Field(Ack(fixture, "echo-1", "{\"command\": \"host.echo\"}"), "errorCode"),
                   "command_conflict");
    RODAK_CHECK_EQ(probe.Bindings().size(), size_t{1});
    probe.reply = "host_busy";
    RODAK_CHECK_EQ(Field(Ack(fixture, "echo-2", request), "errorCode"), "host_busy");
    RODAK_CHECK_EQ(Field(Ack(fixture, "echo-3", "{\"type\":\"host.echo\"}"), "errorCode"), "host_busy");
    RODAK_CHECK_EQ(probe.Bindings().size(), size_t{3});
    // Route names match exactly; unknown commands stay unsupported.
    RODAK_CHECK_EQ(Field(Ack(fixture, "echo-4", "{\"command\":\"host.Echo\"}"), "errorCode"),
                   "unsupported_command");
    RODAK_CHECK_EQ(Field(Ack(fixture, "echo-5", "host.echo"), "errorCode"), "unsupported_command");
    RODAK_CHECK_EQ(probe.Bindings().size(), size_t{3});
}

RODAK_TEST("command route cannot shadow stream control commands") {
    Fixture fixture;
    Probe probe;
    RODAK_CHECK(fixture.service.RegisterCommandRoute(probe.CommandRoute("camera.stream.start")));
    fixture.Start();
    RODAK_CHECK_EQ(Field(Ack(fixture, "shadow-camera",
        "{\"command\":\"camera.stream.start\",\"sessionId\":\"s\"}"), "errorCode"),
        "camera_stream_unavailable");
    RODAK_CHECK(probe.Bindings().empty());
}

RODAK_TEST("camera.stream.start passes its own live lease to Camera and revokes it apart from a replacement") {
    rodakos::WebRtcCameraService camera;
    camera.start_result = camera.remote_result = true;
    Fixture fixture;
    fixture.service.SetWebRtcCameraService(&camera);
    fixture.Start();
    const std::string start = "{\"command\":\"camera.stream.start\",\"sessionId\":\"cam\"}";
    RODAK_CHECK_EQ(Field(Ack(fixture, "cam-start-1", start), "status"), "ok");
    RODAK_CHECK_EQ(camera.start_calls.load(), 1u);
    // Camera admits its JPEG channel open with exactly this lease, so it must be the live one.
    const auto original = camera.SavedLease();
    RODAK_CHECK(original != nullptr);
    RODAK_CHECK(original->IsActive());
    RODAK_CHECK(original->WasStartAccepted());
    RODAK_CHECK_EQ(original->session_id, "cam");
    RODAK_CHECK_EQ(original->start_command_no, "cam-start-1");
    unsigned admitted = 0;
    RODAK_CHECK(original->TryApply([&]() { ++admitted; }));
    RODAK_CHECK_EQ(admitted, 1u);

    // A connection epoch change revokes the lease Camera holds before any Stop reaches it.
    Disconnect();
    RODAK_CHECK_FALSE(original->IsActive());
    RODAK_CHECK_FALSE(original->TryApply([&]() { ++admitted; }));
    RODAK_CHECK_EQ(admitted, 1u);
    Connect();
    RODAK_CHECK(WaitUntil([&]() { return fixture.service.IsConnected(); }));
    fixture.Barrier();

    // The replacement on the new epoch, even for the same session, gets a fresh lease and the
    // revoked one stays revoked.
    RODAK_CHECK_EQ(Field(Ack(fixture, "cam-start-2", start), "status"), "ok");
    RODAK_CHECK(camera.stop_calls.load() >= 1u);
    RODAK_CHECK_EQ(camera.start_calls.load(), 2u);
    const auto replacement = camera.SavedLease(1);
    RODAK_CHECK(replacement != nullptr);
    RODAK_CHECK(replacement != original);
    RODAK_CHECK(replacement->IsActive());
    RODAK_CHECK_EQ(replacement->session_id, original->session_id);
    RODAK_CHECK_NE(replacement->instance_nonce, original->instance_nonce);
    RODAK_CHECK_NE(replacement->connection_epoch, original->connection_epoch);
    RODAK_CHECK_FALSE(original->IsActive());

    // An exact Stop revokes the replacement's lease too.
    const auto stop = Ack(fixture, "cam-stop", "{\"command\":\"camera.stream.stop\","
        "\"sessionId\":\"cam\",\"startCommandNo\":\"cam-start-2\"}");
    RODAK_CHECK_EQ(Field(stop, "status"), "ok");
    const auto stop_json = Parse(stop);
    const char* outcome = cJSON_GetStringValue(Get(Get(stop_json.get(), "result"), "stopOutcome"));
    RODAK_CHECK(outcome != nullptr);
    RODAK_CHECK_EQ(std::string(outcome != nullptr ? outcome : ""), "stopped");
    RODAK_CHECK_FALSE(replacement->IsActive());
}

RODAK_TEST("command route is rejected before entry when its connection epoch is stale") {
    Fixture fixture;
    Probe probe;
    RODAK_CHECK(fixture.service.RegisterCommandRoute(probe.CommandRoute("host.echo")));
    fixture.Start();
    PauseDequeue(true);
    Message("devices/test-device/commands/stale-epoch", "{\"command\":\"host.echo\"}", true);
    RODAK_CHECK(WaitDequeued());
    Disconnect();
    Connect();
    PauseDequeue(false);
    fixture.Barrier();
    RODAK_CHECK_EQ(AckCount("stale-epoch"), size_t{0});
    RODAK_CHECK(probe.Bindings().empty());
    // The command number was never admitted, so the same number executes on the new epoch.
    RODAK_CHECK_EQ(Field(Ack(fixture, "stale-epoch", "{\"command\":\"host.echo\"}"), "status"), "ok");
    RODAK_CHECK_EQ(probe.Bindings().size(), size_t{1});
}

RODAK_TEST("command route is rejected before entry when its client generation was replaced") {
    Fixture fixture;
    Probe probe;
    RODAK_CHECK(fixture.service.RegisterCommandRoute(probe.CommandRoute("host.echo")));
    fixture.Start();
    auto* original = CurrentClient();
    PauseDequeue(true);
    Message("devices/test-device/commands/stale-generation", "{\"command\":\"host.echo\"}");
    RODAK_CHECK(WaitDequeued());
    auto config = Config();
    config.mqtt_password = "test-token-2";
    SetConfig(config);
    Disconnect();
    RejectCredentials();
    PauseDequeue(false);
    RODAK_CHECK(WaitUntil([&]() {
        return CurrentClient() != nullptr && CurrentClient() != original && fixture.service.IsConnected();
    }));
    fixture.Barrier();
    RODAK_CHECK_EQ(AckCount("stale-generation"), size_t{0});
    RODAK_CHECK(probe.Bindings().empty());
}

RODAK_TEST("binding-scoped command route replays only to the binding that admitted it") {
    Fixture fixture;
    Probe scoped;
    Probe plain;
    SetBindingEpoch(4);
    RODAK_CHECK(fixture.service.RegisterCommandRoute(scoped.CommandRoute("host.scoped", true)));
    RODAK_CHECK(fixture.service.RegisterCommandRoute(plain.CommandRoute("host.plain")));
    fixture.Start();
    const auto scoped_ack = Ack(fixture, "scoped", "{\"command\":\"host.scoped\"}");
    const auto plain_ack = Ack(fixture, "plain", "{\"command\":\"host.plain\"}");
    RODAK_CHECK_EQ(Ack(fixture, "scoped", "{\"command\":\"host.scoped\"}"), scoped_ack);
    RODAK_CHECK_EQ(scoped.Bindings().front(), 4u);
    auto* original = CurrentClient();
    SetBindingEpoch(6);
    Replace(fixture, original);
    RODAK_CHECK_EQ(Field(Ack(fixture, "scoped", "{\"command\":\"host.scoped\"}"), "errorCode"),
                   "command_result_unavailable");
    RODAK_CHECK_EQ(Ack(fixture, "plain", "{\"command\":\"host.plain\"}"), plain_ack);
    RODAK_CHECK_EQ(scoped.Bindings().size(), size_t{1});
    RODAK_CHECK_EQ(plain.Bindings().size(), size_t{1});
    Ack(fixture, "scoped-new", "{\"command\":\"host.scoped\"}");
    RODAK_CHECK_EQ(scoped.Bindings().back(), 6u);
}

RODAK_TEST("built-in ping and voice.announce keep their literal shapes through the table") {
    Fixture fixture;
    std::atomic<unsigned> announces{0};
    fixture.service.SetVoiceAnnounceHandler([&](uint32_t seq, bool urgent, uint32_t) {
        ++announces;
        return seq == 9 && urgent ? std::string() : std::string("busy");
    });
    fixture.Start();
    unsigned index = 0;
    for (const auto* ping : {"ping", "\"ping\"", "{\"command\":\"ping\"}", "{\"type\":\"ping\"}"})
        RODAK_CHECK_EQ(Field(Ack(fixture, "ping-" + std::to_string(++index), ping), "status"), "ok");
    RODAK_CHECK_EQ(Field(Ack(fixture, "ann-1",
        "{\"command\":\"voice.announce\",\"announceSeq\":9,\"priority\":\"urgent\"}"), "status"), "ok");
    RODAK_CHECK_EQ(Field(Ack(fixture, "ann-2",
        "{\"command\":\"voice.announce\",\"announceSeq\":9}"), "errorCode"), "busy");
    RODAK_CHECK_EQ(Field(Ack(fixture, "ann-3",
        "{\"command\":\"voice.announce\",\"announceSeq\":0}"), "errorCode"), "invalid_payload");
    RODAK_CHECK_EQ(announces.load(), 2u);
}

namespace {
const std::string kOtaTopic = "devices/test-device/ota/notify";
const std::string kOtaProgressTopic = "devices/test-device/ota/progress";

std::vector<std::string> ShadowReportsSince(size_t index) {
    std::vector<std::string> reports;
    const auto items = Publications();
    for (; index < items.size(); ++index)
        if (items[index].topic == "devices/test-device/shadow/report") reports.push_back(items[index].payload);
    return reports;
}

std::string Project(const std::string& appearance, size_t capacity = 384) {
    const auto json = Parse(appearance);
    std::string buffer(capacity, '\0');
    if (!rodakos::MqttOtaAppearanceHandler::ProjectDesired(json.get(), buffer.data(), capacity))
        return "rejected";
    return buffer.c_str();
}
}  // namespace

RODAK_TEST("appearance projection keeps only known fields in a fixed order and rejects unsafe values") {
    RODAK_CHECK_EQ(Project(R"({"mode":"custom","revision":7,"keyId":"key-1","releaseId":"r_1",)"
                           R"("deploymentId":"dep","extra":"x\"y"})"),
                   R"({"deploymentId":"dep","releaseId":"r_1","keyId":"key-1","mode":"custom","revision":7})");
    RODAK_CHECK_EQ(
        Project(R"({"deploymentId":"dep","releaseId":"","keyId":"k","mode":"builtin","revision":4294967295})"),
        R"({"deploymentId":"dep","releaseId":"","keyId":"k","mode":"builtin","revision":4294967295})");
    const std::string longest(64, 'a');
    RODAK_CHECK(Project("{\"deploymentId\":\"" + longest + "\",\"releaseId\":\"" + longest +
                        "\",\"keyId\":\"" + longest + "\",\"mode\":\"custom\",\"revision\":1}") != "rejected");
    const std::string too_long(65, 'a');
    for (const std::string& rejected : {
             std::string(R"({"deploymentId":"","releaseId":"r","keyId":"k","mode":"custom","revision":1})"),
             std::string(R"({"deploymentId":"d","releaseId":"r","keyId":"","mode":"custom","revision":1})"),
             std::string(R"({"releaseId":"r","keyId":"k","mode":"custom","revision":1})"),
             std::string(R"({"deploymentId":"d","keyId":"k","mode":"custom","revision":1})"),
             std::string(R"({"deploymentId":"d/x","releaseId":"r","keyId":"k","mode":"custom","revision":1})"),
             std::string(R"({"deploymentId":"d","releaseId":"r\"","keyId":"k","mode":"custom","revision":1})"),
             std::string(R"({"deploymentId":"d","releaseId":"r","keyId":"k","mode":"Custom","revision":1})"),
             std::string(R"({"deploymentId":"d","releaseId":"r","keyId":"k","mode":"custom","revision":0})"),
             std::string(R"({"deploymentId":"d","releaseId":"r","keyId":"k","mode":"custom","revision":1.5})"),
             std::string(R"({"deploymentId":"d","releaseId":"r","keyId":"k","mode":"custom","revision":4294967296})"),
             std::string(R"({"deploymentId":"d","releaseId":"r","keyId":"k","mode":"custom","revision":"1"})"),
             std::string(R"({"deploymentId":1,"releaseId":"r","keyId":"k","mode":"custom","revision":1})"),
             "{\"deploymentId\":\"" + too_long +
                 "\",\"releaseId\":\"r\",\"keyId\":\"k\",\"mode\":\"custom\",\"revision\":1}",
         }) {
        RODAK_CHECK_EQ(Project(rejected), "rejected");
    }
    // The projection fails closed instead of truncating into the caller's buffer.
    RODAK_CHECK_EQ(
        Project(R"({"deploymentId":"d","releaseId":"r","keyId":"k","mode":"custom","revision":1})", 40),
        "rejected");
}

RODAK_TEST("OTA notify reaches the OTA service at once while Appearance is idle") {
    rodakos::AppearanceService appearance;
    Fixture fixture;
    fixture.service.SetAppearanceService(&appearance);
    fixture.Start();
    const std::string notify = "{\"taskNo\":\"" + std::string(96, 't') + "\"}";
    Message(kOtaTopic, notify, true);
    fixture.Barrier();
    RODAK_CHECK(fixture.ota.Notifications() == std::vector<std::string>{notify});
}

RODAK_TEST("OTA notify waits in one slot while Appearance is busy and only the latest runs once") {
    rodakos::AppearanceService appearance;
    Fixture fixture;
    fixture.service.SetAppearanceService(&appearance);
    fixture.Start();
    appearance.busy.store(true);
    Message(kOtaTopic, "{\"taskNo\":\"first\"}");
    fixture.Barrier();
    Message(kOtaTopic, "{\"taskNo\":\"second\"}");
    fixture.Barrier();
    fixture.Barrier();
    RODAK_CHECK(fixture.ota.Notifications().empty());
    appearance.busy.store(false);
    RODAK_CHECK(WaitUntil([&]() { return !fixture.ota.Notifications().empty(); }));
    fixture.Barrier();
    fixture.Barrier();
    RODAK_CHECK(fixture.ota.Notifications() == std::vector<std::string>{"{\"taskNo\":\"second\"}"});
    Message(kOtaTopic, "{\"taskNo\":\"third\"}");
    fixture.Barrier();
    RODAK_CHECK_EQ(fixture.ota.Notifications().size(), size_t{2});
    RODAK_CHECK_EQ(fixture.ota.Notifications().back(), "{\"taskNo\":\"third\"}");
}

RODAK_TEST("deferred OTA is released before the next queued message once Appearance is idle") {
    rodakos::AppearanceService appearance;
    Fixture fixture;
    fixture.service.SetAppearanceService(&appearance);
    fixture.Start();
    appearance.busy.store(true);
    Message(kOtaTopic, "{\"taskNo\":\"deferred\"}");
    fixture.Barrier();
    RODAK_CHECK(fixture.ota.Notifications().empty());
    // The worker drains the slot once per pass, between messages. A notify queued behind a
    // message the worker already holds therefore comes after the older deferred one.
    PauseDequeue(true);
    Message("devices/test-device/pc_status", "{}");
    RODAK_CHECK(WaitDequeued());
    Message(kOtaTopic, "{\"taskNo\":\"fresh\"}");
    appearance.busy.store(false);
    PauseDequeue(false);
    RODAK_CHECK(WaitUntil([&]() { return fixture.ota.Notifications().size() == 2; }));
    fixture.Barrier();
    RODAK_CHECK(fixture.ota.Notifications() ==
                (std::vector<std::string>{"{\"taskNo\":\"deferred\"}", "{\"taskNo\":\"fresh\"}"}));
}

RODAK_TEST("a notify the worker already holds goes straight through before the slot drains") {
    rodakos::AppearanceService appearance;
    Fixture fixture;
    fixture.service.SetAppearanceService(&appearance);
    fixture.Start();
    appearance.busy.store(true);
    Message(kOtaTopic, "{\"taskNo\":\"deferred\"}");
    fixture.Barrier();
    // Busy is read when the message is handled, not when it was queued: a notify taken while
    // Appearance was busy but handled after it went idle is not deferred, and the older slot
    // follows on the next pass.
    PauseDequeue(true);
    Message(kOtaTopic, "{\"taskNo\":\"held\"}");
    RODAK_CHECK(WaitDequeued());
    appearance.busy.store(false);
    PauseDequeue(false);
    RODAK_CHECK(WaitUntil([&]() { return fixture.ota.Notifications().size() == 2; }));
    fixture.Barrier();
    RODAK_CHECK(fixture.ota.Notifications() ==
                (std::vector<std::string>{"{\"taskNo\":\"held\"}", "{\"taskNo\":\"deferred\"}"}));
}

RODAK_TEST("OTA notify without an Appearance service is never deferred") {
    Fixture fixture;
    fixture.Start();
    Message(kOtaTopic, "{\"taskNo\":\"plain\"}");
    fixture.Barrier();
    RODAK_CHECK(fixture.ota.Notifications() == std::vector<std::string>{"{\"taskNo\":\"plain\"}"});
}

RODAK_TEST("OTA notify from a stale epoch or an unrelated topic never reaches the OTA service") {
    rodakos::AppearanceService appearance;
    Fixture fixture;
    fixture.service.SetAppearanceService(&appearance);
    fixture.Start();
    PauseDequeue(true);
    Message(kOtaTopic, "{\"taskNo\":\"stale\"}", true);
    RODAK_CHECK(WaitDequeued());
    Disconnect();
    Connect();
    PauseDequeue(false);
    fixture.Barrier();
    Message(kOtaTopic + "/extra", "{\"taskNo\":\"other\"}");
    Message(kOtaProgressTopic, "{\"taskNo\":\"echo\"}");
    fixture.Barrier();
    RODAK_CHECK(fixture.ota.Notifications().empty());
    // A stale message cannot fill the deferred slot either.
    appearance.busy.store(true);
    PauseDequeue(true);
    Message(kOtaTopic, "{\"taskNo\":\"stale-deferred\"}");
    RODAK_CHECK(WaitDequeued());
    Disconnect();
    Connect();
    PauseDequeue(false);
    fixture.Barrier();
    appearance.busy.store(false);
    fixture.Barrier();
    fixture.Barrier();
    RODAK_CHECK(fixture.ota.Notifications().empty());
}

RODAK_TEST("OTA progress publisher is bound for the started service and dropped by Stop") {
    Fixture fixture;
    RODAK_CHECK_FALSE(fixture.ota.HasPublisher());
    fixture.Start();
    RODAK_CHECK(fixture.ota.HasPublisher());
    const size_t previous = Publications().size();
    RODAK_CHECK(fixture.ota.EmitProgress("{\"progress\":10}", false));
    // The host SDK never acknowledges QoS 1, so a reliable publish stays pending until Stop
    // retires its client and releases the waiter.
    auto reliable = std::async(std::launch::async, [&]() {
        return fixture.ota.EmitProgress("{\"progress\":100}", true);
    });
    RODAK_CHECK(WaitUntil([&]() {
        const auto items = Publications();
        for (size_t index = previous; index < items.size(); ++index)
            if (items[index].topic == kOtaProgressTopic && items[index].payload == "{\"progress\":100}")
                return items[index].via_outbox;
        return false;
    }));
    std::vector<std::string> progress;
    const auto items = Publications();
    for (size_t index = previous; index < items.size(); ++index)
        if (items[index].topic == kOtaProgressTopic) progress.push_back(items[index].payload);
    RODAK_CHECK(progress == (std::vector<std::string>{"{\"progress\":10}", "{\"progress\":100}"}));
    fixture.service.Stop();
    JoinWorkers();
    const bool released = reliable.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    RODAK_CHECK(released);
    if (released) RODAK_CHECK_FALSE(reliable.get());
    RODAK_CHECK_FALSE(fixture.ota.HasPublisher());
    RODAK_CHECK_FALSE(fixture.ota.EmitProgress("{\"progress\":11}", false));
    fixture.Start();
    RODAK_CHECK(fixture.ota.HasPublisher());
}

RODAK_TEST("OTA and Appearance learn of every connect") {
    rodakos::AppearanceService appearance;
    Fixture fixture;
    fixture.service.SetAppearanceService(&appearance);
    fixture.Start();
    RODAK_CHECK(WaitUntil([&]() { return fixture.ota.network_ready.load() == 1; }));
    RODAK_CHECK(appearance.network_ready.load() >= 1u);
    Disconnect();
    Connect();
    RODAK_CHECK(WaitUntil([&]() { return fixture.ota.network_ready.load() == 2; }));
    RODAK_CHECK(WaitUntil([&]() { return appearance.network_ready.load() >= 2u; }));
}

RODAK_TEST("Appearance state change publishes one shadow report carrying its reported object") {
    rodakos::AppearanceService appearance;
    rodakos::AppearanceService replaced;
    Fixture fixture;
    fixture.service.SetAppearanceService(&replaced);
    RODAK_CHECK(replaced.HasStatePublisher());
    fixture.service.SetAppearanceService(&appearance);
    RODAK_CHECK_FALSE(replaced.HasStatePublisher());
    RODAK_CHECK(appearance.HasStatePublisher());
    fixture.Start();
    fixture.Barrier();
    appearance.SetReported(R"({"revision":3,"status":"active"})");
    const size_t previous = Publications().size();
    appearance.NotifyStateChanged();
    RODAK_CHECK(WaitUntil([&]() { return !ShadowReportsSince(previous).empty(); }));
    fixture.Barrier();
    const auto reports = ShadowReportsSince(previous);
    RODAK_CHECK_EQ(reports.size(), size_t{1});
    const auto report = Parse(reports.front());
    const cJSON* reported = Get(report.get(), "appearance");
    RODAK_CHECK_EQ(Get(reported, "revision")->valueint, 3);
    RODAK_CHECK_EQ(std::string(cJSON_GetStringValue(Get(reported, "status"))), "active");
    // A reported value that is not an object is left out instead of corrupting the report.
    appearance.SetReported("[1]");
    const size_t next = Publications().size();
    appearance.NotifyStateChanged();
    RODAK_CHECK(WaitUntil([&]() { return !ShadowReportsSince(next).empty(); }));
    RODAK_CHECK(Get(Parse(ShadowReportsSince(next).front()).get(), "appearance") == nullptr);
    // A change while offline is held, not published on the wire.
    Disconnect();
    const size_t offline = Publications().size();
    appearance.NotifyStateChanged();
    fixture.Barrier();
    RODAK_CHECK(ShadowReportsSince(offline).empty());
}

RODAK_TEST("deferred user commands execute at most once across in-flight replays and cache busy rejections") {
    struct UserBridge {
        std::mutex mutex;
        std::vector<rodakos::MqttDeferredCommandToken> pending_tokens;
        std::atomic<unsigned> executions{0};
        bool reject_busy = false;

        static rodakos::MqttCommandExecOutcome Dispatch(
            void* context, std::string_view command_name, std::string_view, std::string_view,
            const rodakos::MqttCommandRequest&, const rodakos::MqttDeferredCommandToken& token,
            cJSON* result, std::string& error_code) {
            auto* self = static_cast<UserBridge*>(context);
            if (command_name == "app.sync") {
                ++self->executions;
                cJSON_AddStringToObject(result, "mode", "sync");
                return rodakos::MqttCommandExecOutcome::kCompletedOk;
            }
            if (command_name != "app.defer") {
                return rodakos::MqttCommandExecOutcome::kUnsupported;
            }
            std::lock_guard<std::mutex> lock(self->mutex);
            if (self->reject_busy) {
                error_code = "busy";
                return rodakos::MqttCommandExecOutcome::kCompletedError;
            }
            ++self->executions;
            self->pending_tokens.push_back(token);
            return rodakos::MqttCommandExecOutcome::kInFlight;
        }
    };

    Fixture fixture;
    UserBridge bridge;
    RODAK_CHECK(fixture.service.SetUserCommandDispatcher({&bridge, UserBridge::Dispatch, false}));
    fixture.Start();
    RODAK_CHECK_FALSE(fixture.service.SetUserCommandDispatcher({&bridge, UserBridge::Dispatch, false}));

    // Synchronous user command completes immediately and replays from ledger.
    const auto sync_ack = Ack(fixture, "u-sync-1", R"({"command":"app.sync"})");
    RODAK_CHECK_EQ(Field(sync_ack, "status"), "ok");
    RODAK_CHECK_EQ(Ack(fixture, "u-sync-1", R"({"command":"app.sync"})"), sync_ack);
    RODAK_CHECK_EQ(bridge.executions.load(), 1u);

    // Deferred command stays in-flight without premature ACK; duplicate replay does not re-enter.
    Message("devices/test-device/commands/u-defer-1", R"({"command":"app.defer","step":1})");
    fixture.Barrier();
    RODAK_CHECK_EQ(bridge.executions.load(), 2u);
    RODAK_CHECK_EQ(AckCount("u-defer-1"), size_t{0});

    Message("devices/test-device/commands/u-defer-1", R"({"command":"app.defer","step":1})");
    fixture.Barrier();
    RODAK_CHECK_EQ(bridge.executions.load(), 2u);
    RODAK_CHECK_EQ(AckCount("u-defer-1"), size_t{0});

    rodakos::MqttDeferredCommandToken token{};
    {
        std::lock_guard<std::mutex> lock(bridge.mutex);
        RODAK_CHECK_EQ(bridge.pending_tokens.size(), size_t{1});
        token = bridge.pending_tokens.front();
    }
    RODAK_CHECK(fixture.service.CompleteDeferredCommand(token, true, R"({"done":true,"step":1})"));
    RODAK_CHECK_FALSE(fixture.service.CompleteDeferredCommand(token, false, "late_duplicate"));
    RODAK_CHECK(WaitUntil([&]() { return AckCount("u-defer-1") == 1; }));

    // Subsequent replay after completion returns the cached deferred ACK without re-executing.
    const auto replayed = Ack(fixture, "u-defer-1", R"({"command":"app.defer","step":1})");
    RODAK_CHECK_EQ(Field(replayed, "status"), "ok");
    const auto replayed_json = Parse(replayed);
    RODAK_CHECK_EQ(Get(Get(replayed_json.get(), "result"), "step")->valueint, 1);
    RODAK_CHECK_EQ(bridge.executions.load(), 2u);

    // Queue-full "busy" is cached in CommandLedger before ACKing so replays return identical busy.
    {
        std::lock_guard<std::mutex> lock(bridge.mutex);
        bridge.reject_busy = true;
    }
    const auto busy_ack = Ack(fixture, "u-busy-1", R"({"command":"app.defer","step":2})");
    RODAK_CHECK_EQ(Field(busy_ack, "errorCode"), "busy");
    {
        std::lock_guard<std::mutex> lock(bridge.mutex);
        bridge.reject_busy = false;
    }
    RODAK_CHECK_EQ(Ack(fixture, "u-busy-1", R"({"command":"app.defer","step":2})"), busy_ack);
    RODAK_CHECK_EQ(bridge.executions.load(), 2u);
}

RODAK_TEST("user shadow and telemetry contributors round-trip desired deltas, reported fields, and telemetry") {
    struct UserShadowState {
        std::mutex mutex;
        int target_temp_c = 24;
        int sample_count = 7;

        static bool ApplyDesired(void* context, const cJSON* desired) {
            auto* self = static_cast<UserShadowState*>(context);
            const cJSON* item = cJSON_GetObjectItemCaseSensitive(desired, "target_temp_c");
            if (!cJSON_IsNumber(item)) return false;
            std::lock_guard<std::mutex> lock(self->mutex);
            self->target_temp_c = item->valueint;
            return true;
        }
        static void AddReported(void* context, cJSON* root) {
            auto* self = static_cast<UserShadowState*>(context);
            std::lock_guard<std::mutex> lock(self->mutex);
            cJSON_AddNumberToObject(root, "target_temp_c", self->target_temp_c);
        }
        static void AddTelemetry(void* context, cJSON* root) {
            auto* self = static_cast<UserShadowState*>(context);
            std::lock_guard<std::mutex> lock(self->mutex);
            cJSON_AddNumberToObject(root, "app_samples", self->sample_count);
        }
    };

    Fixture fixture;
    UserShadowState state;
    RODAK_CHECK(fixture.service.SetUserShadowContributor(
        {&state, UserShadowState::ApplyDesired, UserShadowState::AddReported}));
    RODAK_CHECK(fixture.service.SetUserTelemetryContributor(
        {&state, UserShadowState::AddTelemetry}));
    fixture.Start();
    fixture.Barrier();

    // Initial connect published both shadow report and telemetry with user fields.
    bool saw_initial_shadow = false;
    bool saw_initial_telemetry = false;
    for (const auto& pub : Publications()) {
        if (pub.topic == "devices/test-device/shadow/report") {
            const auto doc = Parse(pub.payload);
            const cJSON* field = Get(doc.get(), "target_temp_c");
            if (cJSON_IsNumber(field) && field->valueint == 24) saw_initial_shadow = true;
        } else if (pub.topic == "devices/test-device/telemetry") {
            const auto doc = Parse(pub.payload);
            const cJSON* field = Get(doc.get(), "app_samples");
            if (cJSON_IsNumber(field) && field->valueint == 7) saw_initial_telemetry = true;
        }
    }
    RODAK_CHECK(saw_initial_shadow);
    RODAK_CHECK(saw_initial_telemetry);

    const size_t before = Publications().size();
    Message("devices/test-device/shadow/desired", R"({"desired":{"target_temp_c":27}})");
    RODAK_CHECK(WaitUntil([&]() { return !ShadowReportsSince(before).empty(); }));
    const auto updated = Parse(ShadowReportsSince(before).back());
    RODAK_CHECK_EQ(Get(updated.get(), "target_temp_c")->valueint, 27);
}

// LAN onboarding and serial provisioning are independent Stage B channels whose only cloud hook is
// RequestCredentialRefresh. With either channel compiled out its callback never exists, so the
// remaining refresh path must behave the same for the other channel, setup QR and every recipe.
RODAK_TEST("credential refresh before start is a deferred bootstrap refresh, not a restart") {
    Fixture fixture;
    fixture.service.RequestCredentialRefresh();
    RODAK_CHECK_EQ(Restarts(), 0u);
    const unsigned before = RefreshCalls();
    fixture.Start();
    RODAK_CHECK(RefreshCalls() > before);
    RODAK_CHECK_EQ(Restarts(), 0u);
}

RODAK_TEST("credential refresh after start restarts once and closes the effect authority epoch") {
    Fixture fixture;
    fixture.Start();
    fixture.Barrier();
    RODAK_CHECK_EQ(Restarts(), 0u);
    fixture.service.RequestCredentialRefresh();
    RODAK_CHECK_EQ(Restarts(), 1u);
    // A second channel completing in the same boot asks for the same restart; nothing else changes.
    fixture.service.RequestCredentialRefresh();
    RODAK_CHECK_EQ(Restarts(), 2u);
}

RODAK_TEST("a recipe without provisioning channels never refreshes credentials on its own") {
    Fixture fixture;
    fixture.Start();
    fixture.Barrier();
    const unsigned refreshes = RefreshCalls();
    Message("devices/test-device/commands/no-channel", "ping");
    fixture.Barrier();
    RODAK_CHECK_EQ(Restarts(), 0u);
    RODAK_CHECK_EQ(RefreshCalls(), refreshes);
}
