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
