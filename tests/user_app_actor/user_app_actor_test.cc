#include "service_fixture.h"
#include "phone_os/app_actor_loop.h"
#include "phone_os/user_app.h"
#include "phone_os/user_app_runtime.h"

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace mqtt_host;

namespace {

std::string WaitForCommandAck(const std::string& number, size_t start_index = 0) {
    const std::string ack_topic = "devices/test-device/commands/" + number + "/ack";
    std::string payload;
    RODAK_CHECK(WaitUntil([&]() {
        const auto items = Publications();
        for (size_t i = start_index; i < items.size(); ++i) {
            if (items[i].topic == ack_topic) {
                payload = items[i].payload;
                return true;
            }
        }
        return false;
    }));
    return payload;
}

size_t CommandAckCount(const std::string& number) {
    const std::string ack_topic = "devices/test-device/commands/" + number + "/ack";
    size_t count = 0;
    for (const auto& item : Publications()) {
        if (item.topic == ack_topic) {
            ++count;
        }
    }
    return count;
}

std::vector<std::string> TopicPayloadsSince(const std::string& topic, size_t start_index) {
    std::vector<std::string> out;
    const auto items = Publications();
    for (size_t i = start_index; i < items.size(); ++i) {
        if (items[i].topic == topic) {
            out.push_back(items[i].payload);
        }
    }
    return out;
}

std::string JsonStringField(const std::string& json_text, const char* key) {
    const auto doc = Parse(json_text);
    const char* val = cJSON_GetStringValue(Get(doc.get(), key));
    return val != nullptr ? val : "";
}

}  // namespace

RODAK_TEST("AppActorLoop enforces system work priority, 50ms callback budget, stack watermark gate, and min-deadline scheduling") {
    struct VirtualHarness {
        int64_t now_us = 1'000'000;
        uint32_t stack_free_bytes = 2400;
        int pending_system_work = 0;
        bool spawn_sys_work_on_cmd1 = false;
        int64_t cmd_sleep_us = 0;

        std::vector<std::string> trace;
        std::vector<std::pair<std::string, int64_t>> warnings;
        uint32_t coalesced_count = 0;
        uint32_t led_ticks = 0;
        uint32_t user_timers = 0;
        uint32_t health_ticks = 0;

        static int64_t NowUs(void* ctx) { return static_cast<VirtualHarness*>(ctx)->now_us; }
        static bool WaitDoorbell(void*, uint32_t) { return false; }
        static void RingDoorbell(void*) {}
        static uint32_t ReadStackFree(void* ctx) {
            return static_cast<VirtualHarness*>(ctx)->stack_free_bytes;
        }
        static void OnWarning(void* ctx, const char* category, int64_t value) {
            static_cast<VirtualHarness*>(ctx)->warnings.emplace_back(category, value);
        }

        static bool PumpSystemWork(void* ctx) {
            auto* self = static_cast<VirtualHarness*>(ctx);
            if (self->pending_system_work <= 0) {
                return false;
            }
            --self->pending_system_work;
            self->trace.push_back("sys");
            return true;
        }
        static void OnCommand(void* ctx, const rodak::ActorCommandItem& item) {
            auto* self = static_cast<VirtualHarness*>(ctx);
            self->trace.push_back("cmd:" + std::to_string(item.sequence));
            self->now_us += self->cmd_sleep_us;
            if (item.sequence == 1 && self->spawn_sys_work_on_cmd1) {
                self->pending_system_work += 1;
            }
        }
        static void OnSignals(void* ctx, uint32_t bits) {
            auto* self = static_cast<VirtualHarness*>(ctx);
            if ((bits & rodak::ActorSignalBits::kSensorUpdated) != 0) {
                ++self->coalesced_count;
                self->trace.push_back("signal:sensor");
            }
        }
        static void OnEvent(void* ctx, const rodak::Event& ev) {
            auto* self = static_cast<VirtualHarness*>(ctx);
            self->trace.push_back("ev:" + std::to_string(ev.value_a));
        }
        static void OnLedTick(void* ctx, int64_t) {
            ++static_cast<VirtualHarness*>(ctx)->led_ticks;
        }
        static void OnUserTimer(void* ctx, int64_t) {
            ++static_cast<VirtualHarness*>(ctx)->user_timers;
        }
        static void OnHealthTick(void* ctx, int64_t, uint32_t) {
            ++static_cast<VirtualHarness*>(ctx)->health_ticks;
        }
    };

    VirtualHarness h;
    rodak::ActorPlatformOps platform{
        .context = &h,
        .now_us = VirtualHarness::NowUs,
        .wait_doorbell = VirtualHarness::WaitDoorbell,
        .ring_doorbell = VirtualHarness::RingDoorbell,
        .read_stack_min_free_bytes = VirtualHarness::ReadStackFree,
        .on_warning = VirtualHarness::OnWarning,
    };
    rodak::ActorCallbacks callbacks{
        .context = &h,
        .pump_internal_work = VirtualHarness::PumpSystemWork,
        .on_command = VirtualHarness::OnCommand,
        .on_coalesced_signals = VirtualHarness::OnSignals,
        .on_event = VirtualHarness::OnEvent,
        .on_led_tick = VirtualHarness::OnLedTick,
        .on_user_timer = VirtualHarness::OnUserTimer,
        .on_health_tick = VirtualHarness::OnHealthTick,
    };
    rodak::ActorScheduleConfig config{
        .led_tick_period_us = 100'000,      // 100 ms
        .user_timer_period_us = 250'000,    // 250 ms
        .health_log_period_us = 30'000'000, // 30 s
        .callback_budget_us = 50'000,       // 50 ms
        .min_stack_watermark_bytes = 1536,  // 1.5 KiB
    };

    rodak::AppActorLoop loop(platform, callbacks, config);

    // 1. Coalescing + Rule 1 system work priority between user callbacks:
    h.pending_system_work = 1;
    h.spawn_sys_work_on_cmd1 = true;
    for (int i = 0; i < 50; ++i) {
        loop.SignalBits(rodak::ActorSignalBits::kSensorUpdated);
    }
    RODAK_CHECK(loop.TryEnqueueCommand({.command_index = 0, .slot_index = 0, .sequence = 1}));
    RODAK_CHECK(loop.TryEnqueueCommand({.command_index = 0, .slot_index = 1, .sequence = 2}));
    RODAK_CHECK(loop.PostEvent({.kind = rodak::EventKind::kCustom, .value_a = 42}));

    const uint32_t wait0_ms = loop.PollOnce();
    // Initial LED tick fired immediately; next deadline is min(100ms LED, 250ms timer, 30s health) = 100ms.
    RODAK_CHECK_EQ(wait0_ms, 100u);
    RODAK_CHECK_EQ(h.coalesced_count, 1u);
    RODAK_CHECK_EQ(h.led_ticks, 1u);
    // System work ran FIRST, then signal, then cmd:1, then newly spawned sys work BEFORE cmd:2, then ev:42!
    RODAK_CHECK(h.trace == (std::vector<std::string>{
                               "sys", "signal:sensor", "cmd:1", "sys", "cmd:2", "ev:42"}));
    RODAK_CHECK_EQ(loop.slow_callback_warnings(), 0u);
    RODAK_CHECK_EQ(loop.stack_watermark_warnings(), 0u);

    // 2. Bounded 8-slot command queue saturation:
    for (uint32_t seq = 10; seq < 10 + rodak::AppActorLoop::kCommandQueueCapacity; ++seq) {
        RODAK_CHECK(loop.TryEnqueueCommand({.sequence = seq}));
    }
    RODAK_CHECK_FALSE(loop.TryEnqueueCommand({.sequence = 99}));
    loop.PollOnce();
    RODAK_CHECK_EQ(loop.queued_commands(), size_t{0});

    // 3. Rule 5 min(led_tick=100ms, user_timer=250ms, health_log=30s) deadline math:
    h.now_us += 100'000; // t = +100 ms (LED due; user_timer due in 150 ms)
    RODAK_CHECK_EQ(loop.PollOnce(), 100u);
    RODAK_CHECK_EQ(h.led_ticks, 2u);
    RODAK_CHECK_EQ(h.user_timers, 0u);

    h.now_us += 100'000; // t = +200 ms (LED due; user_timer due in 50 ms -> next wait must be 50 ms!)
    RODAK_CHECK_EQ(loop.PollOnce(), 50u);
    RODAK_CHECK_EQ(h.led_ticks, 3u);
    RODAK_CHECK_EQ(h.user_timers, 0u);

    h.now_us += 50'000; // t = +250 ms (user_timer fires; next LED due at +300 ms -> wait 50 ms!)
    RODAK_CHECK_EQ(loop.PollOnce(), 50u);
    RODAK_CHECK_EQ(h.user_timers, 1u);

    // 4. Rule 2 (>50 ms callback budget warning) and Rule 4 (<1536 B stack watermark gate):
    h.cmd_sleep_us = 49'000;
    RODAK_CHECK(loop.TryEnqueueCommand({.sequence = 100}));
    loop.PollOnce();
    RODAK_CHECK_EQ(loop.slow_callback_warnings(), 0u);

    h.cmd_sleep_us = 62'000;
    h.stack_free_bytes = 1280; // Below 1536 B threshold
    RODAK_CHECK(loop.TryEnqueueCommand({.sequence = 101}));
    loop.PollOnce();
    RODAK_CHECK_EQ(loop.slow_callback_warnings(), 1u);
    RODAK_CHECK_EQ(loop.stack_watermark_warnings(), 1u);
    RODAK_CHECK_EQ(loop.lowest_stack_free_bytes(), 1280u);

    // Same watermark does not spam duplicate warnings; a deeper dip warns once more.
    h.cmd_sleep_us = 1'000;
    RODAK_CHECK(loop.TryEnqueueCommand({.sequence = 102}));
    loop.PollOnce();
    RODAK_CHECK_EQ(loop.stack_watermark_warnings(), 1u);

    h.stack_free_bytes = 1024;
    RODAK_CHECK(loop.TryEnqueueCommand({.sequence = 103}));
    loop.PollOnce();
    RODAK_CHECK_EQ(loop.stack_watermark_warnings(), 2u);
    RODAK_CHECK_EQ(loop.lowest_stack_free_bytes(), 1024u);
}

namespace {

struct SampleThermostatApp : rodak::UserApp {
    std::thread::id actor_tid{};
    std::atomic<bool> thread_violation{false};
    std::atomic<uint32_t> ready_calls{0};
    std::atomic<uint32_t> cloud_connect_events{0};
    std::atomic<uint32_t> sync_cmd_calls{0};
    std::atomic<uint32_t> calibrate_cmd_calls{0};

    double target_temp_c = 23.5;
    bool display_on = true;
    double measured_temp_c = 24.2;
    uint32_t sample_seq = 1;
    rodak::DeferredReply pending_calibration;

    void CheckActorThread() {
        const auto current = std::this_thread::get_id();
        if (actor_tid == std::thread::id{}) {
            actor_tid = current;
        } else if (actor_tid != current) {
            thread_violation.store(true, std::memory_order_release);
        }
    }

    static void OnReady(rodak::AppCtx& ctx) {
        auto& app = ctx.State<SampleThermostatApp>();
        app.CheckActorThread();
        app.ready_calls.fetch_add(1, std::memory_order_relaxed);
    }

    static rodak::CmdResult HandleStatus(rodak::AppCtx& ctx, rodak::JsonValueView payload,
                                         rodak::CommandReply& reply, rodak::DeferredReply&) {
        auto& app = ctx.State<SampleThermostatApp>();
        app.CheckActorThread();
        app.sync_cmd_calls.fetch_add(1, std::memory_order_relaxed);
        if (payload.GetField("fail").BoolOr(false)) {
            reply.Fail("invalid_request");
            return rodak::CmdResult::kDone;
        }
        reply.AddNumber("temp_c", app.measured_temp_c);
        reply.AddNumber("target_c", app.target_temp_c);
        reply.AddBool("display_on", app.display_on);
        return rodak::CmdResult::kDone;
    }

    static rodak::CmdResult HandleCalibrate(rodak::AppCtx& ctx, rodak::JsonValueView payload,
                                            rodak::CommandReply& reply,
                                            rodak::DeferredReply& deferred) {
        auto& app = ctx.State<SampleThermostatApp>();
        app.CheckActorThread();
        app.calibrate_cmd_calls.fetch_add(1, std::memory_order_relaxed);
        if (payload.GetField("abandon").BoolOr(false)) {
            // Deliberately do not move `deferred` to verify automatic "command_abandoned" safety net.
            return rodak::CmdResult::kDeferred;
        }
        if (app.pending_calibration.IsPending()) {
            reply.Fail("calibration_already_active");
            return rodak::CmdResult::kDone;
        }
        app.pending_calibration = std::move(deferred);
        return rodak::CmdResult::kDeferred;
    }

    static bool ApplyTargetTemp(rodak::AppCtx& ctx, rodak::JsonValueView desired) {
        auto& app = ctx.State<SampleThermostatApp>();
        app.CheckActorThread();
        if (!desired.IsNumber()) {
            return false;
        }
        const double val = desired.NumberOr();
        if (val < 5.0 || val > 40.0) {
            return false;
        }
        app.target_temp_c = val;
        return true;
    }

    static void ReportTargetTemp(rodak::AppCtx& ctx, rodak::ShadowFieldWriter& out) {
        auto& app = ctx.State<SampleThermostatApp>();
        app.CheckActorThread();
        out.SetNumber(app.target_temp_c);
    }

    static bool ApplyDisplayOn(rodak::AppCtx& ctx, rodak::JsonValueView desired) {
        auto& app = ctx.State<SampleThermostatApp>();
        app.CheckActorThread();
        if (!desired.IsBool()) {
            return false;
        }
        app.display_on = desired.BoolOr(true);
        return true;
    }

    static void ReportDisplayOn(rodak::AppCtx& ctx, rodak::ShadowFieldWriter& out) {
        auto& app = ctx.State<SampleThermostatApp>();
        app.CheckActorThread();
        out.SetBool(app.display_on);
    }

    static void OnTelemetry(rodak::AppCtx& ctx, rodak::TelemetryWriter& out) {
        auto& app = ctx.State<SampleThermostatApp>();
        app.CheckActorThread();
        out.AddNumber("env_temp_c", app.measured_temp_c);
        out.AddInt("sample_seq", static_cast<int64_t>(app.sample_seq));
    }

    static void OnEvent(rodak::AppCtx& ctx, const rodak::Event& event) {
        auto& app = ctx.State<SampleThermostatApp>();
        app.CheckActorThread();
        if (event.kind == rodak::EventKind::kCloudConnected) {
            app.cloud_connect_events.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (event.kind == rodak::EventKind::kSensorUpdated) {
            app.measured_temp_c = static_cast<double>(event.value_a) / 100.0;
            app.sample_seq = event.sequence;
            if (app.pending_calibration.IsPending()) {
                const double calibrated = app.measured_temp_c;
                const uint32_t seq = app.sample_seq;
                app.pending_calibration.CompleteOk([&](rodak::JsonObjectWriter& res) {
                    res.AddNumber("calibrated_c", calibrated);
                    res.AddInt("seq", static_cast<int64_t>(seq));
                });
            }
            ctx.RequestTelemetryPublish();
            ctx.RequestShadowReport();
        }
    }
};

constexpr rodak::CommandDef kThermostatCommands[] = {
    {"thermostat.status", SampleThermostatApp::HandleStatus},
    {"thermostat.calibrate", SampleThermostatApp::HandleCalibrate},
};

constexpr rodak::ShadowFieldDef kThermostatShadow[] = {
    {"target_temp_c", SampleThermostatApp::ApplyTargetTemp, SampleThermostatApp::ReportTargetTemp},
    {"display_on", SampleThermostatApp::ApplyDisplayOn, SampleThermostatApp::ReportDisplayOn},
};

constexpr rodak::UserAppDescriptor kThermostatDescriptor{
    .app_name = "sample_thermostat",
    .commands = kThermostatCommands,
    .shadow = kThermostatShadow,
    .on_system_ready = SampleThermostatApp::OnReady,
    .on_telemetry = SampleThermostatApp::OnTelemetry,
    .on_event = SampleThermostatApp::OnEvent,
    .timer_period_ms = 0,
};

static_assert(kThermostatDescriptor.commands.size() == 2);
static_assert(kThermostatDescriptor.shadow.size() == 2);

}  // namespace

RODAK_TEST("UserAppRuntime executes all UserApp callbacks on app_main thread, deduplicates in-flight deferred commands, caches queue-full busy in CommandLedger, and syncs declarative shadow and telemetry") {
    Fixture fixture;
    SampleThermostatApp app_state;
    rodak::StdThreadDoorbell doorbell;

    std::atomic<bool> hold_actor{false};
    rodak::UserAppRuntimeHooks runtime_hooks{
        .context = &hold_actor,
        .pump_internal_work = [](void* ctx) -> bool {
            auto* hold = static_cast<std::atomic<bool>*>(ctx);
            while (hold->load(std::memory_order_acquire)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            return false;
        },
    };

    rodak::ActorPlatformOps platform{
        .context = &doorbell,
        .now_us = nullptr,
        .wait_doorbell = rodak::StdThreadDoorbell::WaitThunk,
        .ring_doorbell = rodak::StdThreadDoorbell::RingThunk,
    };

    rodak::UserAppRuntime runtime(
        kThermostatDescriptor, &app_state, &fixture.service, platform, runtime_hooks);
    RODAK_CHECK(runtime.AttachToMqtt());

    std::thread actor_thread([&]() {
        app_state.actor_tid = std::this_thread::get_id();
        runtime.StartOnAppMain();
        runtime.RunLoop();
    });

    RODAK_CHECK(WaitUntil([&]() { return app_state.ready_calls.load() == 1; }));
    fixture.Start();
    fixture.Barrier();
    RODAK_CHECK(WaitUntil([&]() { return app_state.cloud_connect_events.load() == 1; }));

    // 1. Initial connect published initial UserApp shadow & telemetry snapshots built on app_main.
    const auto initial_shadows = TopicPayloadsSince("devices/test-device/shadow/report", 0);
    const auto initial_telemetry = TopicPayloadsSince("devices/test-device/telemetry", 0);
    RODAK_CHECK(!initial_shadows.empty());
    RODAK_CHECK(!initial_telemetry.empty());
    {
        const auto sdoc = Parse(initial_shadows.back());
        RODAK_CHECK_EQ(Get(sdoc.get(), "target_temp_c")->valuedouble, 23.5);
        RODAK_CHECK(cJSON_IsTrue(Get(sdoc.get(), "display_on")));
        const auto tdoc = Parse(initial_telemetry.back());
        RODAK_CHECK_EQ(Get(tdoc.get(), "env_temp_c")->valuedouble, 24.2);
        RODAK_CHECK_EQ(Get(tdoc.get(), "sample_seq")->valueint, 1);
    }

    // 2. Synchronous command executes on app_main and replays from MqttCommandLedger.
    Message("devices/test-device/commands/c-status-1", R"({"command":"thermostat.status"})");
    const std::string status_ack = WaitForCommandAck("c-status-1");
    RODAK_CHECK_EQ(JsonStringField(status_ack, "status"), "ok");
    RODAK_CHECK_EQ(app_state.sync_cmd_calls.load(), 1u);

    const size_t before_replay = Publications().size();
    Message("devices/test-device/commands/c-status-1", R"({"command":"thermostat.status"})");
    RODAK_CHECK_EQ(WaitForCommandAck("c-status-1", before_replay), status_ack);
    RODAK_CHECK_EQ(app_state.sync_cmd_calls.load(), 1u);

    // 3. Deferred command + move-only DeferredReply + duplicate replay while kInFlight:
    Message("devices/test-device/commands/c-cal-1", R"({"command":"thermostat.calibrate"})");
    RODAK_CHECK(WaitUntil([&]() { return app_state.calibrate_cmd_calls.load() == 1; }));
    fixture.Barrier();
    RODAK_CHECK_EQ(CommandAckCount("c-cal-1"), size_t{0});

    // Replaying c-cal-1 while still kInFlight must neither execute a second time nor send premature ACK.
    Message("devices/test-device/commands/c-cal-1", R"({"command":"thermostat.calibrate"})");
    fixture.Barrier();
    RODAK_CHECK_EQ(app_state.calibrate_cmd_calls.load(), 1u);
    RODAK_CHECK_EQ(CommandAckCount("c-cal-1"), size_t{0});

    // Post 16-byte POD sensor event -> completes DeferredReply on app_main!
    RODAK_CHECK(runtime.PostToApp(rodak::Event{
        .kind = rodak::EventKind::kSensorUpdated,
        .value_a = 2515, // 25.15 C
        .sequence = 2,
    }));
    const std::string cal_ack = WaitForCommandAck("c-cal-1");
    RODAK_CHECK_EQ(JsonStringField(cal_ack, "status"), "ok");
    {
        const auto cdoc = Parse(cal_ack);
        RODAK_CHECK_EQ(Get(Get(cdoc.get(), "result"), "seq")->valueint, 2);
    }

    // Replaying c-cal-1 after completion returns the cached deferred result without re-executing.
    const size_t before_cal_replay = Publications().size();
    Message("devices/test-device/commands/c-cal-1", R"({"command":"thermostat.calibrate"})");
    RODAK_CHECK_EQ(WaitForCommandAck("c-cal-1", before_cal_replay), cal_ack);
    RODAK_CHECK_EQ(app_state.calibrate_cmd_calls.load(), 1u);

    // 4. Abandoned DeferredReply safety net completes with "command_abandoned".
    Message("devices/test-device/commands/c-abandon-1",
            R"({"command":"thermostat.calibrate","abandon":true})");
    const std::string abandon_ack = WaitForCommandAck("c-abandon-1");
    RODAK_CHECK_EQ(JsonStringField(abandon_ack, "errorCode"), "command_abandoned");

    // 5. Queue-full (8 slots) records "busy" in MqttCommandLedger BEFORE ACKing so replay matches.
    hold_actor.store(true, std::memory_order_release);
    doorbell.Ring();
    std::this_thread::sleep_for(std::chrono::milliseconds(15));

    const size_t before_burst = Publications().size();
    for (int i = 0; i < 8; ++i) {
        Message("devices/test-device/commands/c-burst-" + std::to_string(i),
                R"({"command":"thermostat.status"})");
    }
    fixture.Barrier();
    // 9th command overflows the 8-slot non-blocking queue and immediately ACKs "busy".
    Message("devices/test-device/commands/c-burst-overflow", R"({"command":"thermostat.status"})");
    const std::string overflow_ack = WaitForCommandAck("c-burst-overflow", before_burst);
    RODAK_CHECK_EQ(JsonStringField(overflow_ack, "errorCode"), "busy");

    // Release actor thread so all 8 queued commands drain cleanly.
    hold_actor.store(false, std::memory_order_release);
    for (int i = 0; i < 8; ++i) {
        RODAK_CHECK_EQ(JsonStringField(WaitForCommandAck("c-burst-" + std::to_string(i), before_burst),
                                       "status"),
                       "ok");
    }
    const uint32_t calls_after_drain = app_state.sync_cmd_calls.load();

    // Replaying c-burst-overflow now that the queue is empty MUST still replay "busy" from ledger!
    const size_t before_overflow_replay = Publications().size();
    Message("devices/test-device/commands/c-burst-overflow", R"({"command":"thermostat.status"})");
    RODAK_CHECK_EQ(WaitForCommandAck("c-burst-overflow", before_overflow_replay), overflow_ack);
    RODAK_CHECK_EQ(app_state.sync_cmd_calls.load(), calls_after_drain);

    // 6. Declarative shadow desired delta applies on app_main and echoes reported state.
    const size_t before_shadow = Publications().size();
    Message("devices/test-device/shadow/desired",
            R"({"desired":{"target_temp_c":26.5,"display_on":false}})");
    RODAK_CHECK(WaitUntil([&]() {
        const auto reports = TopicPayloadsSince("devices/test-device/shadow/report", before_shadow);
        if (reports.empty()) {
            return false;
        }
        const auto doc = Parse(reports.back());
        const cJSON* target = Get(doc.get(), "target_temp_c");
        const cJSON* disp = Get(doc.get(), "display_on");
        return cJSON_IsNumber(target) && target->valuedouble == 26.5 && cJSON_IsFalse(disp);
    }));

    // 7. Reconnect fires repeatable EventKind::kCloudConnected on app_main.
    Disconnect();
    Connect();
    RODAK_CHECK(WaitUntil([&]() { return app_state.cloud_connect_events.load() == 2; }));

    runtime.RequestStop();
    actor_thread.join();
    RODAK_CHECK_FALSE(app_state.thread_violation.load());
}
