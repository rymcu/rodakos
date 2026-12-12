#include "service_fixture.h"

#include <atomic>
#include <mutex>
#include <vector>

namespace {
std::string Command(mqtt_host::Fixture& fixture, const std::string& payload,
                    const std::string& command_no = "") {
    static unsigned sequence = 0;
    const std::string topic = "devices/test-device/commands/" +
        (command_no.empty() ? "command-test-" + std::to_string(++sequence) : command_no);
    const size_t previous = mqtt_host::Publications().size();
    mqtt_host::Message(topic, payload, payload.size() > 1);
    fixture.Barrier();
    RODAK_CHECK(mqtt_host::WaitUntil([&]() {
        const auto items = mqtt_host::Publications();
        for (size_t index = previous; index < items.size(); ++index)
            if (items[index].topic == topic + "/ack") return true;
        return false;
    }));
    const auto publications = mqtt_host::Publications();
    std::string result;
    for (size_t index = previous; index < publications.size(); ++index) {
        if (publications[index].topic != topic + "/ack") continue;
        RODAK_CHECK(result.empty());
        result = publications[index].payload;
    }
    RODAK_CHECK_FALSE(result.empty());
    return result;
}

void CheckFailure(const std::string& payload, const std::string& code) {
    const auto ack = mqtt_host::Parse(payload);
    RODAK_CHECK_EQ(std::string(cJSON_GetStringValue(mqtt_host::Get(ack.get(), "status"))), "error");
    RODAK_CHECK_EQ(std::string(cJSON_GetStringValue(mqtt_host::Get(ack.get(), "errorCode"))), code);
    RODAK_CHECK(mqtt_host::Get(ack.get(), "result") == nullptr);
}
}

RODAK_TEST("MQTT command handler accepts production ping shapes through fragmented input") {
    mqtt_host::Fixture fixture;
    fixture.Start();
    for (const auto* input : {"ping", "\"ping\"", "{\"command\":\"ping\"}", "{\"type\":\"ping\"}"}) {
        const auto ack = mqtt_host::Parse(Command(fixture, input));
        RODAK_CHECK_EQ(std::string(cJSON_GetStringValue(mqtt_host::Get(ack.get(), "status"))), "ok");
        const auto* result = mqtt_host::Get(ack.get(), "result");
        RODAK_CHECK(cJSON_IsTrue(mqtt_host::Get(result, "pong")));
        RODAK_CHECK(cJSON_IsString(mqtt_host::Get(result, "firmware")));
    }
}

RODAK_TEST("MQTT command handler rejects unsupported and malformed requests") {
    mqtt_host::Fixture fixture;
    fixture.Start();
    for (const auto* input : {"reboot", "{", "[]", "{\"action\":\"ping\"}",
                             "{\"command\":\"unknown\",\"type\":\"ping\"}"}) {
        CheckFailure(Command(fixture, input), "unsupported_command");
    }
}

RODAK_TEST("MQTT command handler reports unavailable camera and display services") {
    mqtt_host::Fixture fixture;
    fixture.Start();
    for (const std::string kind : {"camera", "display"}) {
        for (const std::string operation : {"start", "stop", "signal"}) {
            CheckFailure(Command(fixture, "{\"command\":\"" + kind + ".stream." + operation +
                "\",\"sessionId\":\"host-session\"}"), kind + "_stream_unavailable");
        }
    }
}

RODAK_TEST("MQTT command replay returns its first ACK and rejects conflicting raw payload") {
    mqtt_host::Fixture fixture;
    fixture.Start();
    const auto first = Command(fixture, "ping", "replay-command");
    RODAK_CHECK_EQ(Command(fixture, "ping", "replay-command"), first);
    CheckFailure(Command(fixture, "{\"command\":\"unknown\"}", "replay-command"), "command_conflict");
}

RODAK_TEST("MQTT command queued before reconnect is rejected before handler entry") {
    mqtt_host::Fixture fixture;
    fixture.Start();
    mqtt_host::PauseDequeue(true);
    mqtt_host::Message("devices/test-device/commands/old-epoch", "ping", true);
    RODAK_CHECK(mqtt_host::WaitDequeued());
    mqtt_host::Disconnect();
    mqtt_host::Connect();
    mqtt_host::PauseDequeue(false);
    fixture.Barrier();
    for (const auto& publication : mqtt_host::Publications())
        RODAK_CHECK_NE(publication.topic, "devices/test-device/commands/old-epoch/ack");
    const auto ack = mqtt_host::Parse(Command(fixture, "ping", "current-epoch"));
    RODAK_CHECK_EQ(std::string(cJSON_GetStringValue(mqtt_host::Get(ack.get(), "status"))), "ok");
}

namespace {
struct AnnounceCall {
    uint32_t seq;
    bool urgent;
    uint32_t binding_epoch;
};

// Records what the production command path hands to the handler; its reply is the ACK errorCode.
struct AnnounceProbe {
    std::mutex mutex;
    std::vector<AnnounceCall> calls;
    std::string reply;
    void Install(rodakos::UnifiedMqttService& service) {
        service.SetVoiceAnnounceHandler([this](uint32_t seq, bool urgent, uint32_t epoch) {
            std::lock_guard<std::mutex> lock(mutex);
            calls.push_back({seq, urgent, epoch});
            return reply;
        });
    }
    std::vector<AnnounceCall> Calls() {
        std::lock_guard<std::mutex> lock(mutex);
        return calls;
    }
};

std::string Announce(uint32_t seq, bool urgent = false) {
    return "{\"command\":\"voice.announce\",\"announceSeq\":" + std::to_string(seq) +
        (urgent ? ",\"priority\":\"urgent\"}" : "}");
}

void SetBindingEpoch(uint32_t epoch, const std::string& secret = "test-binding-1") {
    auto config = mqtt_host::Config();
    config.binding_epoch = epoch;
    config.aiot_device_secret = secret;
    mqtt_host::SetConfig(config);
}

void CheckOk(const std::string& payload) {
    const auto ack = mqtt_host::Parse(payload);
    RODAK_CHECK_EQ(std::string(cJSON_GetStringValue(mqtt_host::Get(ack.get(), "status"))), "ok");
}

size_t AckCount(const std::string& command_no) {
    size_t count = 0;
    for (const auto& publication : mqtt_host::Publications())
        if (publication.topic == "devices/test-device/commands/" + command_no + "/ack") ++count;
    return count;
}
}

RODAK_TEST("voice.announce ACK carries the handler result and the attached client binding") {
    mqtt_host::Fixture fixture;
    SetBindingEpoch(7);
    AnnounceProbe probe;
    probe.Install(fixture.service);
    fixture.Start();
    CheckOk(Command(fixture, Announce(41), "announce-normal"));
    CheckOk(Command(fixture, Announce(42, true), "announce-urgent"));
    probe.reply = "busy";
    CheckFailure(Command(fixture, Announce(43), "announce-busy"), "busy");
    const auto calls = probe.Calls();
    RODAK_CHECK_EQ(calls.size(), size_t{3});
    RODAK_CHECK_EQ(calls[0].seq, 41u);
    RODAK_CHECK_FALSE(calls[0].urgent);
    RODAK_CHECK_EQ(calls[0].binding_epoch, 7u);
    RODAK_CHECK(calls[1].urgent);
    RODAK_CHECK_EQ(calls[2].seq, 43u);
}

RODAK_TEST("voice.announce keeps invalid_payload and voice_unavailable before the handler") {
    mqtt_host::Fixture fixture;
    fixture.Start();
    CheckFailure(Command(fixture, Announce(5), "announce-no-handler"), "voice_unavailable");
    AnnounceProbe probe;
    probe.Install(fixture.service);
    for (const std::string payload : {
             std::string("{\"command\":\"voice.announce\"}"),
             std::string("{\"command\":\"voice.announce\",\"announceSeq\":0}"),
             std::string("{\"command\":\"voice.announce\",\"announceSeq\":1.5}"),
             std::string("{\"command\":\"voice.announce\",\"announceSeq\":4294967296}"),
             std::string("{\"command\":\"voice.announce\",\"announceSeq\":\"7\"}")}) {
        CheckFailure(Command(fixture, payload), "invalid_payload");
    }
    RODAK_CHECK(probe.Calls().empty());
}

RODAK_TEST("voice.announce duplicate command replays its ACK without a second admission") {
    mqtt_host::Fixture fixture;
    // A bound identity always carries a nonzero stamp; an unbound one fails closed (below).
    SetBindingEpoch(5);
    AnnounceProbe probe;
    probe.Install(fixture.service);
    fixture.Start();
    const auto first = Command(fixture, Announce(9), "announce-duplicate");
    CheckOk(first);
    RODAK_CHECK_EQ(Command(fixture, Announce(9), "announce-duplicate"), first);
    // A replay after the handler later turns busy still returns the frozen first ACK.
    probe.reply = "busy";
    RODAK_CHECK_EQ(Command(fixture, Announce(9), "announce-duplicate"), first);
    RODAK_CHECK_EQ(probe.Calls().size(), size_t{1});
}

RODAK_TEST("voice.announce ordinary reconnect keeps the binding label and drops the old epoch") {
    mqtt_host::Fixture fixture;
    SetBindingEpoch(3);
    AnnounceProbe probe;
    probe.Install(fixture.service);
    fixture.Start();
    CheckOk(Command(fixture, Announce(1), "announce-before-reconnect"));
    // A command queued on the old connection epoch is dropped before the handler.
    mqtt_host::PauseDequeue(true);
    mqtt_host::Message("devices/test-device/commands/announce-old-epoch", Announce(2), true);
    RODAK_CHECK(mqtt_host::WaitDequeued());
    mqtt_host::Disconnect();
    mqtt_host::Connect();
    mqtt_host::PauseDequeue(false);
    fixture.Barrier();
    RODAK_CHECK_EQ(AckCount("announce-old-epoch"), size_t{0});
    CheckOk(Command(fixture, Announce(3), "announce-after-reconnect"));
    const auto calls = probe.Calls();
    RODAK_CHECK_EQ(calls.size(), size_t{2});
    RODAK_CHECK_EQ(calls[0].binding_epoch, 3u);
    RODAK_CHECK_EQ(calls[1].seq, 3u);
    RODAK_CHECK_EQ(calls[1].binding_epoch, 3u);
}

RODAK_TEST("voice.announce label stays with the authenticated client across a same-identity rebind") {
    mqtt_host::Fixture fixture;
    SetBindingEpoch(10);
    AnnounceProbe probe;
    probe.Install(fixture.service);
    fixture.Start();
    auto* original = mqtt_host::CurrentClient();
    // Unbind and rebind with the same device key and secret: only the epoch tells them apart.
    SetBindingEpoch(12);
    // The old client still authenticates commands under the binding it attached with.
    CheckOk(Command(fixture, Announce(20), "announce-old-client"));
    mqtt_host::Disconnect();
    mqtt_host::RejectCredentials();
    RODAK_CHECK(mqtt_host::WaitUntil([&]() {
        return mqtt_host::CurrentClient() != nullptr && mqtt_host::CurrentClient() != original &&
               fixture.service.IsConnected();
    }));
    CheckOk(Command(fixture, Announce(21), "announce-new-client"));
    const auto calls = probe.Calls();
    RODAK_CHECK_EQ(calls.size(), size_t{2});
    RODAK_CHECK_EQ(calls[0].binding_epoch, 10u);
    RODAK_CHECK_EQ(calls[1].binding_epoch, 12u);
}

RODAK_TEST("voice.announce ACK replays to its own binding and never across a same-identity rebind") {
    mqtt_host::Fixture fixture;
    SetBindingEpoch(10);
    AnnounceProbe probe;
    probe.Install(fixture.service);
    fixture.Start();
    const auto first = Command(fixture, Announce(30), "announce-replay-scope");
    CheckOk(first);
    const auto ping = Command(fixture, "ping", "ping-replay-scope");
    // Same binding: duplicates and an ordinary reconnect replay the frozen first ACK.
    RODAK_CHECK_EQ(Command(fixture, Announce(30), "announce-replay-scope"), first);
    mqtt_host::Disconnect();
    mqtt_host::Connect();
    RODAK_CHECK(mqtt_host::WaitUntil([&]() { return fixture.service.IsConnected(); }));
    RODAK_CHECK_EQ(Command(fixture, Announce(30), "announce-replay-scope"), first);
    // Raw-byte collision semantics stay the ledger's.
    CheckFailure(Command(fixture, Announce(31), "announce-replay-scope"), "command_conflict");

    // Explicit same-identity rebind: same secret and authority, so the ledger survives, but the
    // replacement client attaches with the new binding stamp.
    auto* original = mqtt_host::CurrentClient();
    SetBindingEpoch(12);
    mqtt_host::Disconnect();
    mqtt_host::RejectCredentials();
    RODAK_CHECK(mqtt_host::WaitUntil([&]() {
        return mqtt_host::CurrentClient() != nullptr && mqtt_host::CurrentClient() != original &&
               fixture.service.IsConnected();
    }));
    CheckFailure(Command(fixture, Announce(30), "announce-replay-scope"), "command_result_unavailable");
    // The refused replay neither re-executes nor rewrites the frozen entry.
    RODAK_CHECK_EQ(probe.Calls().size(), size_t{1});
    CheckFailure(Command(fixture, Announce(31), "announce-replay-scope"), "command_conflict");
    // Non-announce commands keep their existing replay across the same rebind.
    RODAK_CHECK_EQ(Command(fixture, "ping", "ping-replay-scope"), ping);
    // A new announce under the new binding executes and replays to that binding.
    const auto rebound = Command(fixture, Announce(32), "announce-rebound");
    CheckOk(rebound);
    RODAK_CHECK_EQ(probe.Calls().back().binding_epoch, 12u);
    RODAK_CHECK_EQ(Command(fixture, Announce(32), "announce-rebound"), rebound);
}

RODAK_TEST("voice.announce replay with an unbound attached stamp fails closed") {
    mqtt_host::Fixture fixture;
    SetBindingEpoch(0);
    AnnounceProbe probe;
    probe.Install(fixture.service);
    fixture.Start();
    CheckOk(Command(fixture, Announce(40), "announce-zero-stamp"));
    RODAK_CHECK_EQ(probe.Calls().front().binding_epoch, 0u);
    CheckFailure(Command(fixture, Announce(40), "announce-zero-stamp"), "command_result_unavailable");
    RODAK_CHECK_EQ(probe.Calls().size(), size_t{1});
}

namespace {

struct DeferredDispatcherProbe {
    std::mutex mutex;
    std::vector<rodakos::MqttDeferredCommandToken> tokens;
    uint32_t dispatch_calls = 0;

    static rodakos::MqttCommandExecOutcome Dispatch(
        void* ctx, std::string_view cmd_name, std::string_view, std::string_view,
        const rodakos::MqttCommandRequest&, const rodakos::MqttDeferredCommandToken& token,
        cJSON*, std::string&) {
        auto* self = static_cast<DeferredDispatcherProbe*>(ctx);
        if (cmd_name != "user.defer") {
            return rodakos::MqttCommandExecOutcome::kUnsupported;
        }
        std::lock_guard<std::mutex> lock(self->mutex);
        ++self->dispatch_calls;
        self->tokens.push_back(token);
        return rodakos::MqttCommandExecOutcome::kInFlight;
    }

    size_t TokenCount() {
        std::lock_guard<std::mutex> lock(mutex);
        return tokens.size();
    }

    rodakos::MqttDeferredCommandToken TokenAt(size_t idx) {
        std::lock_guard<std::mutex> lock(mutex);
        return tokens.at(idx);
    }

    uint32_t Calls() {
        std::lock_guard<std::mutex> lock(mutex);
        return dispatch_calls;
    }
};

}  // namespace

RODAK_TEST("Deferred command completed while client is detached during credential refresh records ledger result instead of stranding kInFlight") {
    mqtt_host::Fixture fixture;
    DeferredDispatcherProbe probe;
    RODAK_CHECK(fixture.service.SetUserCommandDispatcher({
        .context = &probe,
        .dispatch = DeferredDispatcherProbe::Dispatch,
    }));
    fixture.Start();

    auto* original_client = mqtt_host::CurrentClient();
    mqtt_host::Message("devices/test-device/commands/refresh-detached-cmd",
                       R"({"command":"user.defer"})");
    RODAK_CHECK(mqtt_host::WaitUntil([&]() { return probe.TokenCount() == 1; }));
    const auto token = probe.TokenAt(0);
    RODAK_CHECK_EQ(AckCount("refresh-detached-cmd"), size_t{0});

    // Complete the deferred command at the exact moment StartClient initializes the replacement
    // client (after RetireClientForRefresh -> DetachClientLocked set effect_authority_active_=false,
    // before the new client attaches).
    std::atomic<bool> completed_while_detached{false};
    std::atomic<bool> complete_returned_true{false};
    mqtt_host::SetSdkHook([&](mqtt_host::SdkOperation op, esp_mqtt_client_handle_t) {
        if (op == mqtt_host::SdkOperation::kInit &&
            !completed_while_detached.exchange(true)) {
            complete_returned_true.store(
                fixture.service.CompleteDeferredCommand(token, true, R"({"detached_done":42})"));
        }
    });

    mqtt_host::Disconnect();
    mqtt_host::RejectCredentials();
    RODAK_CHECK(mqtt_host::WaitUntil([&]() {
        return mqtt_host::CurrentClient() != nullptr &&
               mqtt_host::CurrentClient() != original_client &&
               fixture.service.IsConnected();
    }));
    mqtt_host::SetSdkHook(nullptr);

    RODAK_CHECK(completed_while_detached.load());
    RODAK_CHECK(complete_returned_true.load());

    // Re-sending the command on the replacement client must replay the completed ACK from the
    // preserved same-authority ledger without re-executing the user handler.
    const std::string replayed = Command(fixture, R"({"command":"user.defer"})",
                                         "refresh-detached-cmd");
    CheckOk(replayed);
    const auto doc = mqtt_host::Parse(replayed);
    RODAK_CHECK_EQ(mqtt_host::Get(mqtt_host::Get(doc.get(), "result"), "detached_done")->valueint,
                   42);
    RODAK_CHECK_EQ(probe.Calls(), 1u);
}

RODAK_TEST("In-flight deferred command re-sent after reconnect updates publish context and delivers ACK on the new connection") {
    mqtt_host::Fixture fixture;
    DeferredDispatcherProbe probe;
    RODAK_CHECK(fixture.service.SetUserCommandDispatcher({
        .context = &probe,
        .dispatch = DeferredDispatcherProbe::Dispatch,
    }));
    fixture.Start();

    mqtt_host::Message("devices/test-device/commands/inflight-reconnect-cmd",
                       R"({"command":"user.defer"})");
    RODAK_CHECK(mqtt_host::WaitUntil([&]() { return probe.TokenCount() == 1; }));
    fixture.Barrier();
    RODAK_CHECK_EQ(AckCount("inflight-reconnect-cmd"), size_t{0});

    // Drop transport and reconnect (advancing connection_epoch_).
    mqtt_host::Disconnect();
    mqtt_host::Connect();
    RODAK_CHECK(mqtt_host::WaitUntil([&]() { return fixture.service.IsConnected(); }));

    // Re-send while still kInFlight on the new connection: must not re-run handler or ACK yet,
    // and must rebind the pending ACK destination to the new connection epoch.
    const size_t before_resend = mqtt_host::Publications().size();
    mqtt_host::Message("devices/test-device/commands/inflight-reconnect-cmd",
                       R"({"command":"user.defer"})");
    fixture.Barrier();
    RODAK_CHECK_EQ(probe.Calls(), 1u);
    RODAK_CHECK_EQ(AckCount("inflight-reconnect-cmd"), size_t{0});

    // Completing now publishes directly onto the active reconnected session!
    RODAK_CHECK(fixture.service.CompleteDeferredCommand(probe.TokenAt(0), true,
                                                        R"({"epoch_recovered":7})"));
    RODAK_CHECK(mqtt_host::WaitUntil([&]() {
        const auto pubs = mqtt_host::Publications();
        for (size_t i = before_resend; i < pubs.size(); ++i) {
            if (pubs[i].topic == "devices/test-device/commands/inflight-reconnect-cmd/ack") {
                const auto parsed = mqtt_host::Parse(pubs[i].payload);
                return mqtt_host::Get(mqtt_host::Get(parsed.get(), "result"),
                                      "epoch_recovered")->valueint == 7;
            }
        }
        return false;
    }));
}

RODAK_TEST("Deferred completion after authority reset is rejected cleanly") {
    mqtt_host::Fixture fixture;
    DeferredDispatcherProbe probe;
    RODAK_CHECK(fixture.service.SetUserCommandDispatcher({
        .context = &probe,
        .dispatch = DeferredDispatcherProbe::Dispatch,
    }));
    fixture.Start();

    mqtt_host::Message("devices/test-device/commands/authority-reset-cmd",
                       R"({"command":"user.defer"})");
    RODAK_CHECK(mqtt_host::WaitUntil([&]() { return probe.TokenCount() == 1; }));
    const auto stale_token = probe.TokenAt(0);

    // RequestCredentialRefresh resets effect authority and bumps the ledger authority counter.
    fixture.service.RequestCredentialRefresh();
    RODAK_CHECK_EQ(mqtt_host::Restarts(), 1u);

    RODAK_CHECK_FALSE(
        fixture.service.CompleteDeferredCommand(stale_token, true, R"({"stale":true})"));
    RODAK_CHECK_EQ(AckCount("authority-reset-cmd"), size_t{0});
}

RODAK_TEST("User in-flight command cap returns busy without starving built-in commands") {
    mqtt_host::Fixture fixture;
    DeferredDispatcherProbe probe;
    RODAK_CHECK(fixture.service.SetUserCommandDispatcher({
        .context = &probe,
        .dispatch = DeferredDispatcherProbe::Dispatch,
    }));
    fixture.Start();

    constexpr size_t kCap = rodakos::UnifiedMqttService::kMaxUserInFlightCommands;
    for (size_t i = 0; i < kCap; ++i) {
        mqtt_host::Message("devices/test-device/commands/user-cap-" + std::to_string(i),
                           R"({"command":"user.defer"})");
    }
    RODAK_CHECK(mqtt_host::WaitUntil([&]() { return probe.TokenCount() == kCap; }));

    // 9th user command exceeds kMaxUserInFlightCommands and immediately returns & caches "busy".
    const std::string overflow_ack =
        Command(fixture, R"({"command":"user.defer"})", "user-cap-overflow");
    CheckFailure(overflow_ack, "busy");
    RODAK_CHECK_EQ(probe.Calls(), static_cast<uint32_t>(kCap));
    RODAK_CHECK_EQ(Command(fixture, R"({"command":"user.defer"})", "user-cap-overflow"),
                   overflow_ack);

    // Built-in commands (like ping) still have reserved ledger capacity and succeed immediately.
    CheckOk(Command(fixture, "ping", "builtin-ping-under-user-cap"));

    // Completing one in-flight user command frees a user slot for subsequent admissions.
    RODAK_CHECK(fixture.service.CompleteDeferredCommand(probe.TokenAt(0), true, "{}"));
    RODAK_CHECK(mqtt_host::WaitUntil([&]() { return AckCount("user-cap-0") == 1; }));
    mqtt_host::Message("devices/test-device/commands/user-cap-after-free",
                       R"({"command":"user.defer"})");
    RODAK_CHECK(mqtt_host::WaitUntil([&]() { return probe.TokenCount() == kCap + 1; }));
}
