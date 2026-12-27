#include "qemu_smoke_workload.h"

#include "factory_reset.h"
#include "phone_os/app_actor_loop.h"
#include "phone_os/crash_record.h"
#include "phone_os/mqtt_command_ledger.h"
#include "phone_os/product_stage_runner.h"
#include "phone_os/user_app.h"
#include "standard_product_runtime.h"

#include "iot_kit/sensor_hub_service.h"

#include <esp_board_periph.h>
#include <esp_err.h>
#include <esp_event.h>
#include <esp_flash.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs_flash.h>

#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string>
#include <string_view>

namespace rodakos {
namespace {

constexpr const char* TAG = "QemuSmoke";
constexpr uint32_t kTargetRounds = 100;
constexpr uint32_t kCoalescedSignalsPerRound = 16;
constexpr uint32_t kHardStackWatermarkFloorBytes = 1536;
constexpr int64_t kSensorGraceUs = 400'000;
constexpr uint32_t kQemuFaultMarkerFlashOffset = 0x3F0000;
constexpr std::string_view kQemuFaultMarkerPrefix = "RODAK_QEMU_FAULT:";
constexpr const char* kBusyAckJson = "{\"status\":\"error\",\"errorCode\":\"busy\"}";
constexpr const char* kOkAckJson = "{\"status\":\"ok\",\"result\":{\"accepted\":true}}";

#ifndef RODAKOS_QEMU_SMOKE_FAULT_MODE
#define RODAKOS_QEMU_SMOKE_FAULT_MODE ""
#endif

uint32_t ReadCurrentTaskStackMinFreeBytes() {
    return static_cast<uint32_t>(uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t));
}

bool InitNvsAndFactoryResetForQemu(void*) {
    rodak::InitBootCrashRecord();
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    RunPendingFactoryReset();
    return true;
}

bool InitBoardManagerForQemu(void*) {
    // Both DevKits need I2C but have no emulated RMT completion or reliable BOOT input.
    // A floating active-low BOOT can enter the factory-reset path under QEMU.
    ESP_ERROR_CHECK(esp_board_periph_init_all());
    ESP_LOGI("RodakOS", "Board manager initialized");
    return true;
}

__attribute__((noinline)) uint32_t ConsumeStackBelowWatermarkGate(uint32_t depth) {
    volatile uint8_t frame[256];
    for (size_t i = 0; i < sizeof(frame); ++i) {
        frame[i] = static_cast<uint8_t>((depth + i) & 0xFFu);
    }
    const uint32_t min_free = ReadCurrentTaskStackMinFreeBytes();
    // Stop safely above the FreeRTOS stack canary while strictly below the 1,536 B hard gate.
    if (min_free > 1024 && depth < 32) {
        return ConsumeStackBelowWatermarkGate(depth + 1) + frame[0];
    }
    return min_free + frame[sizeof(frame) - 1];
}

struct CommandPipelineRoundHarness {
    struct InFlightSlot {
        bool occupied = false;
        MqttCommandLedger::Ticket ticket{};
    };

    MqttCommandLedger ledger{};
    std::array<InFlightSlot, rodak::AppActorLoop::kCommandQueueCapacity> slots{};
    uint32_t executed_commands = 0;
    uint32_t coalesced_dispatches = 0;
    uint32_t internal_work_pumps = 0;
    int pending_internal_work = 0;

    static int64_t NowUs(void*) { return esp_timer_get_time(); }
    static bool WaitDoorbell(void*, uint32_t) { return false; }
    static void RingDoorbell(void*) {}
    static uint32_t ReadStackMinFree(void*) { return ReadCurrentTaskStackMinFreeBytes(); }

    static bool PumpInternalWork(void* raw) {
        auto* self = static_cast<CommandPipelineRoundHarness*>(raw);
        if (self->pending_internal_work <= 0) {
            return false;
        }
        --self->pending_internal_work;
        ++self->internal_work_pumps;
        return true;
    }

    static void OnCommand(void* raw, const rodak::ActorCommandItem& item) {
        auto* self = static_cast<CommandPipelineRoundHarness*>(raw);
        if (item.slot_index < self->slots.size() && self->slots[item.slot_index].occupied) {
            const MqttCommandLedger::Ticket ticket = self->slots[item.slot_index].ticket;
            self->slots[item.slot_index].occupied = false;
            if (self->ledger.Complete(ticket, kOkAckJson)) {
                ++self->executed_commands;
            }
        }
    }

    static void OnCoalescedSignals(void* raw, uint32_t bits) {
        auto* self = static_cast<CommandPipelineRoundHarness*>(raw);
        if ((bits & rodak::ActorSignalBits::kSensorUpdated) != 0) {
            ++self->coalesced_dispatches;
        }
    }
};

struct QemuSmokeAppState : rodak::UserApp {
    CommandPipelineRoundHarness pipeline{};
    rodak::AppActorLoop cmd_actor;

    std::string fault_mode;
    int64_t sensor_deadline_us = 0;
    bool system_ready_seen = false;
    bool boot_ready = false;
    bool finished = false;
    bool failed = false;
    const char* failure_reason = "";

    uint32_t completed_rounds = 0;
    uint32_t busy_rejections = 0;
    uint32_t inflight_replays = 0;
    uint32_t runtime_user_coalesced_batches = 0;
    uint32_t lowest_observed_stack_bytes = UINT32_MAX;
    int64_t shadow_counter = 0;

    QemuSmokeAppState()
        : cmd_actor(
              rodak::ActorPlatformOps{
                  .context = &pipeline,
                  .now_us = CommandPipelineRoundHarness::NowUs,
                  .wait_doorbell = CommandPipelineRoundHarness::WaitDoorbell,
                  .ring_doorbell = CommandPipelineRoundHarness::RingDoorbell,
                  .read_stack_min_free_bytes = CommandPipelineRoundHarness::ReadStackMinFree,
                  .on_warning = nullptr,
              },
              rodak::ActorCallbacks{
                  .context = &pipeline,
                  .pump_internal_work = CommandPipelineRoundHarness::PumpInternalWork,
                  .on_command = CommandPipelineRoundHarness::OnCommand,
                  .on_coalesced_signals = CommandPipelineRoundHarness::OnCoalescedSignals,
              }) {}

    void RecordFailure(const char* reason) {
        if (!failed) {
            failed = true;
            failure_reason = reason != nullptr ? reason : "unknown";
        }
    }

    bool RunOneDeterministicRound(uint32_t round_index) {
        pipeline.pending_internal_work = 1;

        std::string first_cmd_no;
        std::string first_payload;

        for (size_t slot = 0; slot < rodak::AppActorLoop::kCommandQueueCapacity; ++slot) {
            char cmd_no_buf[40];
            char payload_buf[96];
            std::snprintf(cmd_no_buf, sizeof(cmd_no_buf), "smoke-r%u-s%u",
                          static_cast<unsigned>(round_index), static_cast<unsigned>(slot));
            std::snprintf(payload_buf, sizeof(payload_buf),
                          "{\"command\":\"smoke.step\",\"round\":%u,\"slot\":%u}",
                          static_cast<unsigned>(round_index), static_cast<unsigned>(slot));
            if (slot == 0) {
                first_cmd_no = cmd_no_buf;
                first_payload = payload_buf;
            }

            const MqttCommandLedger::Admission adm =
                pipeline.ledger.Begin(cmd_no_buf, payload_buf);
            if (adm.disposition != MqttCommandLedger::Disposition::kExecute) {
                RecordFailure("unexpected_ledger_begin_disposition");
                return false;
            }
            pipeline.slots[slot] = {true, adm.ticket};
            const rodak::ActorCommandItem item{
                .command_index = 0,
                .slot_index = static_cast<uint16_t>(slot),
                .sequence = round_index * 16u + static_cast<uint32_t>(slot) + 1u,
                .ticket_tag = adm.ticket.sequence,
            };
            if (!cmd_actor.TryEnqueueCommand(item)) {
                RecordFailure("expected_command_queue_admission");
                return false;
            }
        }

        // 1. In-flight duplicate command replay idempotency while command is still queued.
        const MqttCommandLedger::Admission inflight_adm =
            pipeline.ledger.Begin(first_cmd_no, first_payload);
        if (inflight_adm.disposition != MqttCommandLedger::Disposition::kInFlight) {
            RecordFailure("missing_inflight_replay_idempotency");
            return false;
        }
        ++inflight_replays;

        // 2. Full 8-slot command queue saturation -> busy receipt persisted in CommandLedger.
        char overflow_no[40];
        char overflow_payload[96];
        std::snprintf(overflow_no, sizeof(overflow_no), "smoke-r%u-overflow",
                      static_cast<unsigned>(round_index));
        std::snprintf(overflow_payload, sizeof(overflow_payload),
                      "{\"command\":\"smoke.step\",\"round\":%u,\"overflow\":true}",
                      static_cast<unsigned>(round_index));
        const MqttCommandLedger::Admission overflow_adm =
            pipeline.ledger.Begin(overflow_no, overflow_payload);
        if (overflow_adm.disposition != MqttCommandLedger::Disposition::kExecute) {
            RecordFailure("overflow_ledger_begin_failed");
            return false;
        }
        if (cmd_actor.TryEnqueueCommand({.sequence = 0xFFFF0000u + round_index})) {
            RecordFailure("full_queue_unexpectedly_accepted_9th_command");
            return false;
        }
        if (!pipeline.ledger.Complete(overflow_adm.ticket, kBusyAckJson)) {
            RecordFailure("overflow_busy_ledger_complete_failed");
            return false;
        }
        const MqttCommandLedger::Admission busy_replay =
            pipeline.ledger.Begin(overflow_no, overflow_payload);
        if (busy_replay.disposition != MqttCommandLedger::Disposition::kReplay ||
            busy_replay.acknowledgement != kBusyAckJson) {
            RecordFailure("busy_receipt_replay_mismatch");
            return false;
        }
        ++busy_rejections;

        // 3. High-frequency atomic signal burst coalesced into a single dispatch turn.
        const uint32_t before_coalesced = pipeline.coalesced_dispatches;
        const uint32_t before_executed = pipeline.executed_commands;
        for (uint32_t burst = 0; burst < kCoalescedSignalsPerRound; ++burst) {
            cmd_actor.SignalBits(rodak::ActorSignalBits::kSensorUpdated);
        }

        (void)cmd_actor.PollOnce();

        if (pipeline.coalesced_dispatches != before_coalesced + 1u) {
            RecordFailure("atomic_signal_coalescing_failed");
            return false;
        }
        if (pipeline.executed_commands !=
            before_executed + static_cast<uint32_t>(rodak::AppActorLoop::kCommandQueueCapacity)) {
            RecordFailure("command_drain_count_mismatch");
            return false;
        }

        // 4. Completed command replay returns cached ok receipt without re-running handler.
        const MqttCommandLedger::Admission ok_replay =
            pipeline.ledger.Begin(first_cmd_no, first_payload);
        if (ok_replay.disposition != MqttCommandLedger::Disposition::kReplay ||
            ok_replay.acknowledgement != kOkAckJson ||
            pipeline.executed_commands !=
                before_executed +
                    static_cast<uint32_t>(rodak::AppActorLoop::kCommandQueueCapacity)) {
            RecordFailure("completed_command_replay_mismatch");
            return false;
        }

        // Reset bounded 64-entry ledger authority every 4 rounds so 100 rounds x 9 tickets never
        // collide with evicted window state while preserving per-round replay checks.
        if ((round_index + 1u) % 4u == 0u) {
            pipeline.ledger.ResetAuthority();
        }
        return true;
    }
};

rodak::CmdResult HandleSmokeNoopCommand(rodak::AppCtx&,
                                        rodak::JsonValueView,
                                        rodak::CommandReply& reply,
                                        rodak::DeferredReply&) {
    reply.AddBool("ok", true);
    return rodak::CmdResult::kDone;
}

bool ApplySmokeShadowCounter(rodak::AppCtx& ctx, rodak::JsonValueView value) {
    ctx.State<QemuSmokeAppState>().shadow_counter = value.IntOr(0);
    return true;
}

void ReportSmokeShadowCounter(rodak::AppCtx& ctx, rodak::ShadowFieldWriter& out) {
    out.SetInt(ctx.State<QemuSmokeAppState>().shadow_counter);
}

void ReportSmokeTelemetry(rodak::AppCtx& ctx, rodak::TelemetryWriter& out) {
    const auto& app = ctx.State<QemuSmokeAppState>();
    out.AddInt("smoke_rounds", static_cast<int64_t>(app.completed_rounds));
}

void ScheduleNextRuntimeTurn(rodak::AppCtx& ctx) {
    // A queued custom event can run again in the same PollOnce. Drive each round from
    // the coalesced notification instead so each burst crosses a real actor turn.
    for (uint32_t i = 0; i < kCoalescedSignalsPerRound; ++i) {
        ctx.SignalUserBits(1u << (i % 3u));
    }
}

std::string ReadEffectiveFaultMode() {
    const std::string_view compile_fault{RODAKOS_QEMU_SMOKE_FAULT_MODE};
    if (!compile_fault.empty()) {
        return std::string(compile_fault);
    }
    char flash_buf[64] = {};
    ESP_ERROR_CHECK(esp_flash_read(nullptr, flash_buf, kQemuFaultMarkerFlashOffset,
                                   sizeof(flash_buf) - 1));
    flash_buf[sizeof(flash_buf) - 1] = '\0';
    if (std::memcmp(flash_buf, kQemuFaultMarkerPrefix.data(), kQemuFaultMarkerPrefix.size()) != 0) {
        return {};
    }
    const char* raw_mode = flash_buf + kQemuFaultMarkerPrefix.size();
    size_t len = 0;
    while (len < 32 && raw_mode[len] != '\0' && raw_mode[len] != '\n' && raw_mode[len] != '\r' &&
           static_cast<uint8_t>(raw_mode[len]) != 0xFFu) {
        ++len;
    }
    return std::string(raw_mode, len);
}

void FinishSmokeWorkload(rodak::AppCtx& ctx, QemuSmokeAppState& app) {
    const std::string_view fault_mode = app.fault_mode;
    auto* hub = ctx.Service<SensorHubService>("sensor_hub");
    TempHumiditySnapshot sample{};
    if (hub == nullptr) {
        app.RecordFailure("missing_sensor_hub_service");
    } else if (!hub->IsRunning() || fault_mode == "sensor_not_started") {
        app.RecordFailure("sensor_not_started");
    } else {
        if (fault_mode != "sensor_unprobed") {
            sample = hub->GetTempHumiditySnapshot();
        }
        if (sample.sequence == 0 || sample.status == SensorReadStatus::kUnprobed) {
            const int64_t now = esp_timer_get_time();
            if (app.sensor_deadline_us == 0) {
                app.sensor_deadline_us = now + kSensorGraceUs;
            }
            if (!app.failed && now < app.sensor_deadline_us) {
                return;
            }
            app.RecordFailure("sensor_unprobed");
        } else if (sample.status != SensorReadStatus::kOffline) {
            app.RecordFailure("expected_offline_sensor_degradation");
        }
    }
    app.finished = true;

    if (fault_mode == "infinite_loop") {
        ESP_LOGW(TAG, "Injecting infinite_loop fault mode (withholding PASS marker)");
        std::fflush(stdout);
        for (;;) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }
    if (fault_mode == "assert_fail") {
        ESP_LOGE(TAG, "Injecting assert_fail fault mode");
        std::fflush(stdout);
        assert(false && "RODAKOS_QEMU_SMOKE_FAULT assert_fail");
        std::abort();
    }
    if (fault_mode == "low_stack") {
        const uint32_t touched = ConsumeStackBelowWatermarkGate(0);
        ESP_LOGW(TAG, "Injected low_stack fault mode (marker=%u)", static_cast<unsigned>(touched));
    } else if (!fault_mode.empty() && fault_mode != "sensor_not_started" &&
               fault_mode != "sensor_unprobed") {
        app.RecordFailure("unknown_fault_mode");
    }

    const bool heap_ok = heap_caps_check_integrity_all(true);
    if (!heap_ok) {
        app.RecordFailure("heap_integrity_failed");
    }

    const uint32_t stack_min_free = ReadCurrentTaskStackMinFreeBytes();
    if (stack_min_free < app.lowest_observed_stack_bytes) {
        app.lowest_observed_stack_bytes = stack_min_free;
    }
    const uint32_t cmd_actor_lowest = app.cmd_actor.lowest_stack_free_bytes();
    if (cmd_actor_lowest != UINT32_MAX && cmd_actor_lowest < app.lowest_observed_stack_bytes) {
        app.lowest_observed_stack_bytes = cmd_actor_lowest;
    }
    const uint32_t actor_lowest = app.lowest_observed_stack_bytes == UINT32_MAX
                                      ? stack_min_free
                                      : app.lowest_observed_stack_bytes;

    const uint32_t coalesced_total = app.pipeline.coalesced_dispatches;
    if (app.completed_rounds != kTargetRounds || app.busy_rejections != kTargetRounds ||
        app.inflight_replays != kTargetRounds || coalesced_total != kTargetRounds ||
        app.runtime_user_coalesced_batches != kTargetRounds ||
        app.pipeline.internal_work_pumps != kTargetRounds) {
        app.RecordFailure("incomplete_workload_counters");
    }
    if (stack_min_free < kHardStackWatermarkFloorBytes ||
        actor_lowest < kHardStackWatermarkFloorBytes) {
        app.RecordFailure("stack_watermark_below_1536");
    }

    std::printf(
        "RODAKOS_QEMU_SMOKE_METRICS rounds=%u busy_rejections=%u inflight_replays=%u "
        "coalesced_batches=%u runtime_coalesced=%u sensor_sequence=%u sensor_offline=%d "
        "heap_integrity=%d "
        "stack_min_free=%u actor_lowest_stack=%u\n",
        static_cast<unsigned>(app.completed_rounds),
        static_cast<unsigned>(app.busy_rejections),
        static_cast<unsigned>(app.inflight_replays),
        static_cast<unsigned>(coalesced_total),
        static_cast<unsigned>(app.runtime_user_coalesced_batches),
        static_cast<unsigned>(sample.sequence),
        sample.status == SensorReadStatus::kOffline ? 1 : 0,
        heap_ok ? 1 : 0,
        static_cast<unsigned>(stack_min_free),
        static_cast<unsigned>(actor_lowest));

    if (app.failed) {
        std::printf("RODAKOS_QEMU_SMOKE_FAIL reason=%s stack_min_free=%u actor_lowest_stack=%u\n",
                    app.failure_reason,
                    static_cast<unsigned>(stack_min_free),
                    static_cast<unsigned>(actor_lowest));
    } else {
        std::printf("RODAKOS_QEMU_SMOKE_PASS\n");
    }
    std::fflush(stdout);
}

void OnSmokeSystemReady(rodak::AppCtx& ctx) {
    auto& app = ctx.State<QemuSmokeAppState>();
    app.system_ready_seen = true;
    const uint32_t boot_stack = ReadCurrentTaskStackMinFreeBytes();
    app.lowest_observed_stack_bytes = boot_stack;
    ScheduleNextRuntimeTurn(ctx);
}

void OnSmokeEvent(rodak::AppCtx& ctx, const rodak::Event& event) {
    auto& app = ctx.State<QemuSmokeAppState>();
    if (app.finished) {
        return;
    }

    const uint32_t cur_stack = ReadCurrentTaskStackMinFreeBytes();
    if (cur_stack < app.lowest_observed_stack_bytes) {
        app.lowest_observed_stack_bytes = cur_stack;
    }

    if (app.sensor_deadline_us != 0) {
        if (event.kind == rodak::EventKind::kUserTimer) {
            FinishSmokeWorkload(ctx, app);
        }
        return;
    }
    if (event.kind != rodak::EventKind::kCustom || event.subkind != 1) {
        return;
    }
    if (!app.system_ready_seen || !app.boot_ready || event.value_a != 0x7) {
        app.RecordFailure("unexpected_actor_signal");
        FinishSmokeWorkload(ctx, app);
        return;
    }
    ++app.runtime_user_coalesced_batches;
    const uint32_t round_idx = app.completed_rounds;
    if (!app.RunOneDeterministicRound(round_idx)) {
        FinishSmokeWorkload(ctx, app);
        return;
    }
    ++app.completed_rounds;
    app.shadow_counter = static_cast<int64_t>(app.completed_rounds);

    if (app.completed_rounds < kTargetRounds) {
        ScheduleNextRuntimeTurn(ctx);
        return;
    }
    FinishSmokeWorkload(ctx, app);
}

constexpr rodak::CommandDef kSmokeCommands[] = {
    {.name = "smoke.noop", .handler = HandleSmokeNoopCommand},
};

constexpr rodak::ShadowFieldDef kSmokeShadow[] = {
    {
        .key = "smoke_counter",
        .apply = ApplySmokeShadowCounter,
        .report = ReportSmokeShadowCounter,
    },
};

constexpr rodak::UserAppDescriptor kQemuSmokeAppDescriptor{
    .app_name = "qemu_smoke_self_test",
    .commands = std::span<const rodak::CommandDef>(kSmokeCommands),
    .shadow = std::span<const rodak::ShadowFieldDef>(kSmokeShadow),
    .on_system_ready = OnSmokeSystemReady,
    .on_telemetry = ReportSmokeTelemetry,
    .on_event = OnSmokeEvent,
    .timer_period_ms = 20,
};

QemuSmokeAppState& SmokeState() {
    static QemuSmokeAppState state{};
    return state;
}

bool ComposeQemuSmokeHeadless(rodak::StandardCtx& ctx) {
    if (ctx.ops == nullptr || ctx.spec == nullptr) {
        return false;
    }
    // Read the flash marker before the worker tasks start. The MQTT listener needs the
    // default event loop even though no RF PHY or access point exists in QEMU.
    SmokeState().fault_mode = ReadEffectiveFaultMode();
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    return ctx.ops->init_cloud_config != nullptr && ctx.ops->init_cloud_config(ctx) &&
           ctx.ops->init_temp_humidity_sensor != nullptr &&
           ctx.ops->init_temp_humidity_sensor(ctx) &&
           ctx.ops->init_ota_direct_ab != nullptr && ctx.ops->init_ota_direct_ab(ctx) &&
           ctx.ops->init_unified_mqtt != nullptr && ctx.ops->init_unified_mqtt(ctx) &&
           ctx.ops->init_lan_onboarding != nullptr && ctx.ops->init_lan_onboarding(ctx) &&
           ctx.ops->init_serial_provisioning != nullptr &&
           ctx.ops->init_serial_provisioning(ctx) &&
           ctx.ops->bind_user_app_runtime != nullptr && ctx.ops->bind_user_app_runtime(ctx);
}

}  // namespace

const rodak::ProductSystemOps& QemuSmokeSystemOps() {
    static const rodak::ProductSystemOps ops{
        .init_nvs_and_factory_reset = InitNvsAndFactoryResetForQemu,
        .init_board_manager = InitBoardManagerForQemu,
        .on_boot_ready = [](void*) {
            SmokeState().boot_ready = true;
            ESP_LOGI("RodakOS", "RodakOS started successfully");
        },
        .on_system_warning = [](void*, const char* message) {
            ESP_LOGW(TAG, "%s", message);
            SmokeState().RecordFailure("system_start_failed");
        },
    };
    return ops;
}

int RunQemuSmokeHeadlessRodakOs(const rodak::StandardProductSpec& spec) {
    auto smoke_spec = spec;
    smoke_spec.capabilities.status_led = false;
    smoke_spec.capabilities.board_buttons = false;
    return rodak::RunStandardProduct(kQemuSmokeAppDescriptor, &SmokeState(),
                                     ComposeQemuSmokeHeadless, smoke_spec);
}

}  // namespace rodakos
