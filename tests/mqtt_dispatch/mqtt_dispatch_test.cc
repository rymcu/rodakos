#include "service_fixture.h"
#include "phone_os/mqtt_dispatch_handler.h"

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

using namespace mqtt_host;

namespace {
const std::string kInboxTopic = "devices/test-device/inbox/changed";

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
