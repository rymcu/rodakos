// The MQTT service built without the native stream peer unit, as rodakos_cloud registers it for
// recipes that bind no camera or display peer.
#include "service_fixture.h"
#include "phone_os/mqtt_stream_handler.h"

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

using namespace mqtt_host;

namespace {
struct ScopeTransport final : rodakos::MqttStreamTransport {
    bool context_current = true;
    bool authority_active = true;
    unsigned publications = 0;
    bool IsCommandContextCurrentLocked(const rodakos::MqttCommandContext&) const override {
        return context_current;
    }
    bool IsEffectAuthorityActiveLocked() const override { return authority_active; }
    bool IsStreamScopeCurrentLocked(uint32_t, uint64_t) const override { return context_current; }
    bool QueueStreamPublication(const rodakos::MqttCommandContext&, const std::string&,
                                const rodakos::StreamLeasePtr&, bool, bool) override {
        ++publications;
        return true;
    }
};

struct Outcome {
    bool success = true;
    std::string error_code;
    std::string result;
};

Outcome RunHandler(ScopeTransport& transport, const std::string& payload) {
    std::mutex state;
    rodakos::MqttStreamHandler handler(transport, state);
    const Json json(cJSON_Parse(payload.c_str()), cJSON_Delete);
    const cJSON* command = Get(json.get(), "command");
    const std::string name = cJSON_IsString(command) ? command->valuestring : "";
    const auto request = rodakos::MqttStreamHandler::ParseRequest(name, json.get());
    RODAK_CHECK(request.stream);
    auto operation = handler.BeginCommand(request);
    RODAK_CHECK(operation.owns_lock());
    Outcome outcome;
    cJSON* result = cJSON_CreateObject();
    rodakos::MqttCommandLedger::CompletionScope scope;
    outcome.success = handler.Execute(request, name, "handler-1", payload, json.get(), {1, 1, "ack"},
                                      result, outcome.error_code, scope);
    char* text = cJSON_PrintUnformatted(result);
    outcome.result = text;
    cJSON_free(text);
    cJSON_Delete(result);
    RODAK_CHECK_EQ(scope.stream_instance_nonce, uint64_t{0});
    operation.unlock();
    // Nothing was started, so neither Stop nor epoch cleanup has a peer to reach.
    handler.StopStream(false);
    handler.StopStream(true);
    handler.CleanupRevokedStreams();
    return outcome;
}

std::string Ack(Fixture& fixture, const std::string& number, const std::string& payload) {
    const std::string topic = "devices/test-device/commands/" + number;
    const size_t previous = Publications().size();
    Message(topic, payload, payload.size() > 1);
    fixture.Barrier();
    std::string found;
    RODAK_CHECK(WaitUntil([&]() {
        const auto items = Publications();
        for (size_t index = previous; index < items.size(); ++index)
            if (items[index].topic == topic + "/ack") { found = items[index].payload; return true; }
        return false;
    }));
    return found;
}

std::string Field(const std::string& ack, const char* name) {
    const auto json = Parse(ack);
    const char* value = cJSON_GetStringValue(Get(json.get(), name));
    return value != nullptr ? value : "";
}

const char* const kKinds[] = {"camera", "display"};
const char* const kOperations[] = {"start", "stop", "signal"};
}  // namespace

RODAK_TEST("trimmed stream handler keeps scope expiry ahead of each peer's own unavailable reply") {
    for (const std::string kind : kKinds) {
        for (const std::string operation : kOperations) {
            const std::string payload = "{\"command\":\"" + kind + ".stream." + operation +
                "\",\"sessionId\":\"s\",\"startCommandNo\":\"n\"}";
            ScopeTransport current;
            auto outcome = RunHandler(current, payload);
            RODAK_CHECK_FALSE(outcome.success);
            RODAK_CHECK_EQ(outcome.error_code, kind + "_stream_unavailable");
            RODAK_CHECK_EQ(outcome.result, std::string("{}"));

            ScopeTransport stale;
            stale.context_current = false;
            RODAK_CHECK_EQ(RunHandler(stale, payload).error_code, std::string("command_scope_expired"));
            ScopeTransport revoked;
            revoked.authority_active = false;
            RODAK_CHECK_EQ(RunHandler(revoked, payload).error_code, std::string("command_scope_expired"));
            RODAK_CHECK_EQ(current.publications + stale.publications + revoked.publications, 0u);
        }
    }
    // Malformed requests still meet the unavailable peer before their own validation.
    ScopeTransport transport;
    RODAK_CHECK_EQ(RunHandler(transport, "{\"command\":\"camera.stream.stop\",\"startCommandNo\":\"\"}")
                       .error_code, std::string("camera_stream_unavailable"));
}

RODAK_TEST("trimmed service answers every stream command unavailable and never as a user command") {
    struct UserProbe {
        std::atomic<unsigned> calls{0};
        static rodakos::MqttCommandExecOutcome Dispatch(
            void* context, std::string_view, std::string_view, std::string_view,
            const rodakos::MqttCommandRequest&, const rodakos::MqttDeferredCommandToken&, cJSON*,
            std::string& error_code) {
            ++static_cast<UserProbe*>(context)->calls;
            error_code = "user_handled";
            return rodakos::MqttCommandExecOutcome::kCompletedError;
        }
    };
    struct RouteProbe {
        std::atomic<unsigned> calls{0};
        static bool Handle(void* context, const rodakos::MqttCommandRequest&, cJSON*, std::string&) {
            ++static_cast<RouteProbe*>(context)->calls;
            return true;
        }
    };
    Fixture fixture;
    UserProbe user;
    RouteProbe route;
    RODAK_CHECK(fixture.service.SetUserCommandDispatcher({&user, UserProbe::Dispatch, false}));
    RODAK_CHECK(fixture.service.RegisterCommandRoute({"camera.stream.start", false, RouteProbe::Handle, &route}));
    RODAK_CHECK(fixture.service.RegisterCommandRoute({"display.stream.signal", false, RouteProbe::Handle, &route}));
    fixture.Start();
    unsigned sequence = 0;
    for (const std::string kind : kKinds) {
        for (const std::string operation : kOperations) {
            for (const std::string extra : {std::string(), std::string(",\"startCommandNo\":\"x\""),
                                            std::string(",\"type\":\"sdp\",\"data\":\"AA==\"")}) {
                const std::string number = "trim-" + std::to_string(++sequence);
                const std::string ack = Ack(fixture, number, "{\"command\":\"" + kind + ".stream." +
                    operation + "\",\"sessionId\":\"s\"" + extra + "}");
                RODAK_CHECK_EQ(Field(ack, "status"), std::string("error"));
                RODAK_CHECK_EQ(Field(ack, "errorCode"), kind + "_stream_unavailable");
            }
        }
    }
    // The type alias reaches the same stream path.
    RODAK_CHECK_EQ(Field(Ack(fixture, "trim-type", "{\"type\":\"display.stream.start\",\"sessionId\":\"s\"}"),
                         "errorCode"), std::string("display_stream_unavailable"));
    RODAK_CHECK_EQ(user.calls.load(), 0u);
    RODAK_CHECK_EQ(route.calls.load(), 0u);
    // A non-stream command still reaches the user dispatcher, so the guard is the stream path.
    RODAK_CHECK_EQ(Field(Ack(fixture, "trim-user", "{\"command\":\"app.echo\"}"), "errorCode"),
                   std::string("user_handled"));
    RODAK_CHECK_EQ(user.calls.load(), 1u);
}

RODAK_TEST("trimmed service replays unavailable results by raw bytes and scopes exact Stop") {
    Fixture fixture;
    fixture.Start();
    const std::string start = "{\"command\":\"camera.stream.start\",\"sessionId\":\"s\"}";
    const auto first = Ack(fixture, "trim-replay", start);
    RODAK_CHECK_EQ(Field(first, "errorCode"), std::string("camera_stream_unavailable"));
    RODAK_CHECK_EQ(Ack(fixture, "trim-replay", start), first);
    RODAK_CHECK_EQ(Field(Ack(fixture, "trim-replay", "{\"command\": \"camera.stream.start\",\"sessionId\":\"s\"}"),
                         "errorCode"), std::string("command_conflict"));
    const std::string stop =
        "{\"command\":\"display.stream.stop\",\"sessionId\":\"s\",\"startCommandNo\":\"never\"}";
    const auto stopped = Ack(fixture, "trim-exact-stop", stop);
    RODAK_CHECK_EQ(Field(stopped, "errorCode"), std::string("display_stream_unavailable"));
    // An error replay is never rewritten into a not-found or success outcome.
    RODAK_CHECK_EQ(Ack(fixture, "trim-exact-stop", stop), stopped);
    // A reconnect keeps the frozen result for the same authority.
    Disconnect();
    Connect();
    RODAK_CHECK(WaitUntil([&]() { return fixture.service.IsConnected(); }));
    RODAK_CHECK_EQ(Ack(fixture, "trim-exact-stop", stop), stopped);
    RODAK_CHECK_EQ(Field(Ack(fixture, "trim-after", "ping"), "status"), std::string("ok"));
}

RODAK_TEST("service without a volume output keeps correlated and ordinary volume desired behavior") {
    struct NoOutput {
        ResetGuard reset;
        rodakos::DeviceCloudConfigService config_service;
        rodakos::OtaUpdateService ota;
        rodakos::LightService lights;
        std::unique_ptr<rodakos::UnifiedMqttService> service =
            std::make_unique<rodakos::UnifiedMqttService>(config_service, ota, nullptr, nullptr, &lights);
        ~NoOutput() {
            service->Stop();
            JoinWorkers();
        }
    } fixture;
    auto& service = fixture.service;
    fixture.lights.Init();
    const size_t before_start = Publications().size();
    RODAK_CHECK(service->Start());
    RODAK_CHECK(WaitUntil([&]() { return service->IsConnected(); }));
    RODAK_CHECK(WaitUntil([&]() {
        const auto items = Publications();
        for (size_t index = before_start; index < items.size(); ++index)
            if (items[index].topic == Config().mqtt_topic_shadow_report) return true;
        return false;
    }));
    const auto barrier = [&]() {
        Message("devices/test-device/commands/host-barrier", "ping");
        RODAK_CHECK(WaitWorkerProcessed(LastQueuedMessage()));
    };
    const auto receipt = [&](size_t index) {
        RODAK_CHECK(WaitUntil([&]() { return ReceiptCount() > index; }));
        size_t found = 0;
        for (const auto& item : Publications())
            if (item.topic.find("/effects/receipt") != std::string::npos && found++ == index)
                return item.payload;
        return std::string();
    };
    // A correlated volume effect without an output freezes outcome-unknown, never a receipt.
    Message(Config().mqtt_topic_shadow_desired, Request("no-output", 40, 3), true);
    barrier();
    const auto first = Parse(receipt(0));
    RODAK_CHECK_EQ(std::string(cJSON_GetStringValue(Get(first.get(), "errorCode"))),
                   std::string("outcome-unknown"));
    RODAK_CHECK(Get(first.get(), "receipt") == nullptr);
    RODAK_CHECK_EQ(std::string(cJSON_GetStringValue(Get(first.get(), "schema"))),
                   std::string("rodakos.mqtt-volume-result.v1"));
    Message(Config().mqtt_topic_shadow_desired, Request("no-output", 40, 3), true);
    barrier();
    RODAK_CHECK_EQ(receipt(1), receipt(0));
    // The watermark still advanced: an older version is stale.
    Message(Config().mqtt_topic_shadow_desired, Request("older", 50, 2), true);
    barrier();
    RODAK_CHECK_EQ(std::string(cJSON_GetStringValue(Get(Parse(receipt(2)).get(), "errorCode"))),
                   std::string("stale-shadow"));
    // Ordinary desired volume is accepted without a receipt, and reports carry no volume field.
    const size_t receipts = ReceiptCount();
    const size_t reports_before = Publications().size();
    Message(Config().mqtt_topic_shadow_desired, R"({"desired":{"volume":70}})");
    barrier();
    RODAK_CHECK_EQ(ReceiptCount(), receipts);
    bool reported = false;
    RODAK_CHECK(WaitUntil([&]() {
        const auto items = Publications();
        for (size_t index = reports_before; index < items.size(); ++index) {
            if (items[index].topic != Config().mqtt_topic_shadow_report) continue;
            const auto report = Parse(items[index].payload);
            RODAK_CHECK(Get(report.get(), "volume") == nullptr);
            reported = true;
        }
        return reported;
    }));
}
