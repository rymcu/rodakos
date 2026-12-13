#include "service_fixture.h"
#include "env_display_app.h"
#include "phone_os/user_app_runtime.h"

#include <atomic>
#include <string>
#include <thread>
#include <vector>

using namespace mqtt_host;

namespace {

std::string WaitAck(const std::string& cmd_no, size_t since = 0) {
    const std::string ack_topic = "devices/test-device/commands/" + cmd_no + "/ack";
    std::string out;
    RODAK_CHECK(WaitUntil([&]() {
        const auto pubs = Publications();
        for (size_t i = since; i < pubs.size(); ++i) {
            if (pubs[i].topic == ack_topic) {
                out = pubs[i].payload;
                return true;
            }
        }
        return false;
    }));
    return out;
}

std::vector<std::string> TopicSince(const std::string& topic, size_t since) {
    std::vector<std::string> out;
    const auto pubs = Publications();
    for (size_t i = since; i < pubs.size(); ++i) {
        if (pubs[i].topic == topic) {
            out.push_back(pubs[i].payload);
        }
    }
    return out;
}

}  // namespace

RODAK_TEST("env_display_node UserApp handles deferred env.sample_now, local button unit toggle, threshold alarm, and view mailbox snapshots") {
    Fixture fixture;
    rodak::env_display::EnvDisplayAppState app_state;
    std::atomic<uint32_t> trigger_calls{0};
    app_state.sample_trigger_ctx = &trigger_calls;
    app_state.trigger_immediate_sample = [](void* ctx) {
        static_cast<std::atomic<uint32_t>*>(ctx)->fetch_add(1, std::memory_order_relaxed);
        return true;
    };

    rodak::StdThreadDoorbell doorbell;
    rodak::ActorPlatformOps platform{
        .context = &doorbell,
        .now_us = nullptr,
        .wait_doorbell = rodak::StdThreadDoorbell::WaitThunk,
        .ring_doorbell = rodak::StdThreadDoorbell::RingThunk,
    };

    rodak::UserAppRuntime runtime(
        rodak::env_display::kEnvDisplayAppDescriptor, &app_state, &fixture.service, platform);
    RODAK_CHECK(runtime.AttachToMqtt());

    std::thread actor_thread([&]() {
        runtime.StartOnAppMain();
        runtime.RunLoop();
    });

    uint32_t seen_rev = 0;
    rodak::env_display::EnvDisplayViewSnapshot snap{};
    RODAK_CHECK(WaitUntil([&]() {
        return app_state.view_mailbox.ReadIfChanged(seen_rev, snap);
    }));
    RODAK_CHECK_FALSE(snap.has_sample);
    RODAK_CHECK_EQ(snap.backlight_percent, uint8_t{85});

    fixture.Start();
    fixture.Barrier();
    RODAK_CHECK(WaitUntil([&]() {
        return app_state.view_mailbox.ReadIfChanged(seen_rev, snap) && snap.cloud_connected;
    }));

    // 1. Deferred env.sample_now triggers immediate sample and completes on EventKind::kSensorUpdated.
    Message("devices/test-device/commands/sample-1", R"({"command":"env.sample_now"})");
    RODAK_CHECK(WaitUntil([&]() { return trigger_calls.load() == 1; }));
    // Duplicate replay while in-flight must not trigger another sensor read.
    Message("devices/test-device/commands/sample-1", R"({"command":"env.sample_now"})");
    fixture.Barrier();
    RODAK_CHECK_EQ(trigger_calls.load(), 1u);

    RODAK_CHECK(runtime.PostToApp(rodak::Event{
        .kind = rodak::EventKind::kSensorUpdated,
        .subkind = 0,
        .source_id = 0x38,
        .value_a = 3120,  // 31.20 C >= default 30.0 C threshold -> alarm true!
        .value_b = 5480,  // 54.80 %RH
        .sequence = 5,
    }));

    const std::string sample_ack = WaitAck("sample-1");
    {
        const auto doc = Parse(sample_ack);
        RODAK_CHECK_EQ(std::string(cJSON_GetStringValue(Get(doc.get(), "status"))), "ok");
        const cJSON* res = Get(doc.get(), "result");
        RODAK_CHECK_EQ(Get(res, "temperature_c")->valuedouble, 31.2);
        RODAK_CHECK_EQ(Get(res, "humidity_rh")->valuedouble, 54.8);
        RODAK_CHECK(cJSON_IsTrue(Get(res, "high_temp_alarm")));
        RODAK_CHECK_EQ(Get(res, "sample_seq")->valueint, 5);
    }

    RODAK_CHECK(app_state.view_mailbox.ReadIfChanged(seen_rev, snap));
    RODAK_CHECK(snap.has_sample);
    RODAK_CHECK(snap.high_temp_alarm);

    // 2. Local BOOT button single-click toggles C -> F and publishes updated Device Shadow report.
    const size_t before_btn = Publications().size();
    RODAK_CHECK(runtime.PostToApp(rodak::Event{.kind = rodak::EventKind::kButton}));
    RODAK_CHECK(WaitUntil([&]() {
        const auto reports = TopicSince("devices/test-device/shadow/report", before_btn);
        if (reports.empty()) {
            return false;
        }
        const auto doc = Parse(reports.back());
        const char* unit = cJSON_GetStringValue(Get(doc.get(), "temp_unit"));
        return unit != nullptr && std::string(unit) == "F";
    }));

    // 3. Synchronous env.status reflects Fahrenheit conversion (31.2 C -> 88.2 F).
    const size_t before_status = Publications().size();
    Message("devices/test-device/commands/status-1", R"({"command":"env.status"})");
    const std::string status_ack = WaitAck("status-1", before_status);
    {
        const auto doc = Parse(status_ack);
        const cJSON* res = Get(doc.get(), "result");
        RODAK_CHECK_EQ(std::string(cJSON_GetStringValue(Get(res, "temp_unit"))), "F");
        RODAK_CHECK_EQ(Get(res, "display_temp")->valuedouble, 88.2);
    }

    // 4. Cloud shadow updates temp_alert_threshold_c=35.0 and backlight_percent=60 -> clears alarm!
    const size_t before_desired = Publications().size();
    Message("devices/test-device/shadow/desired",
            R"({"desired":{"temp_alert_threshold_c":35.0,"backlight_percent":60}})");
    RODAK_CHECK(WaitUntil([&]() {
        const auto reports = TopicSince("devices/test-device/shadow/report", before_desired);
        if (reports.empty()) {
            return false;
        }
        const auto doc = Parse(reports.back());
        const cJSON* thresh = Get(doc.get(), "temp_alert_threshold_c");
        const cJSON* bl = Get(doc.get(), "backlight_percent");
        return cJSON_IsNumber(thresh) && thresh->valuedouble == 35.0 &&
               cJSON_IsNumber(bl) && bl->valueint == 60;
    }));
    RODAK_CHECK(WaitUntil([&]() {
        return app_state.view_mailbox.ReadIfChanged(seen_rev, snap) &&
               !snap.high_temp_alarm && snap.backlight_percent == 60;
    }));

    // 5. Broker disconnect delivers EventKind::kCloudDisconnected so view_mailbox reports OFFLINE,
    // and reconnect restores ONLINE.
    Disconnect();
    RODAK_CHECK(WaitUntil([&]() {
        return app_state.view_mailbox.ReadIfChanged(seen_rev, snap) && !snap.cloud_connected;
    }));
    Connect();
    RODAK_CHECK(WaitUntil([&]() {
        return app_state.view_mailbox.ReadIfChanged(seen_rev, snap) && snap.cloud_connected;
    }));

    runtime.RequestStop();
    actor_thread.join();
    // The MQTT worker still reads the runtime's reported-shadow snapshot until Stop() observes
    // worker_running_ cleared, so the service must stop before the runtime is destroyed.
    fixture.service.Stop();
}
