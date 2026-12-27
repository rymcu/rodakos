#include "qemu_smoke_workload.h"

#include "factory_reset.h"
#include "phone_os/app_actor_loop.h"
#include "phone_os/crash_record.h"
#include "phone_os/mqtt_command_ledger.h"
#include "phone_os/product_stage_runner.h"
#include "phone_os/user_app.h"
#include "standard_product_runtime.h"

#if __has_include("iot_kit/sensor_hub_service.h")
#define RODAKOS_QEMU_HAS_SENSOR_HUB 1
#include "iot_kit/sensor_hub_service.h"
#else
#define RODAKOS_QEMU_HAS_SENSOR_HUB 0
#endif

#include <esp_board_device.h>
#include <esp_board_manager.h>
#include <esp_board_periph.h>
#include <esp_err.h>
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

extern "C" {
extern const esp_board_device_desc_t g_esp_board_devices[];
}

namespace rodakos {
namespace {

constexpr const char* TAG = "QemuSmoke";
constexpr uint32_t kTargetRounds = 100;
constexpr uint32_t kCoalescedSignalsPerRound = 16;
constexpr uint32_t kHardStackWatermarkFloorBytes = 1536;
constexpr uint32_t kSmokeRoundEventSubkind = 77;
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
    // Espressif QEMU emulates GPIO and I2C peripheral registers cleanly, while WS2812 RMT TX
    // waits indefinitely for an unemulated RMT EOF interrupt inside led_strip_clear(). Initialize
    // all board peripherals and every non-RMT device so button and I2C sensor offline probing run.
    const esp_err_t periph_err = esp_board_periph_init_all();
    if (periph_err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize board peripherals in QEMU: %s",
                 esp_err_to_name(periph_err));
        return false;
    }
    for (const esp_board_device_desc_t* cur = &g_esp_board_devices[0];
         cur != nullptr && cur->name != nullptr; cur = cur->next) {
        if (cur->sub_type != nullptr && std::strcmp(cur->sub_type, "rmt") == 0) {
            ESP_LOGI(TAG, "Skipping unemulated RMT device '%s' in QEMU mode", cur->name);
            continue;
        }
        const esp_err_t dev_err = esp_board_manager_init_device_by_name(cur->name);
        if (dev_err != ESP_OK) {
            ESP_LOGW(TAG, "Board device '%s' returned %s in QEMU mode", cur->name,
                     esp_err_to_name(dev_err));
        }
    }
    ESP_LOGI("RodakOS", "Board manager initialized");
    return true;
}

void OnQemuBootReady(void*) {
    ESP_LOGI("RodakOS", "RodakOS started successfully");
}

void OnQemuSystemWarning(void*, const char* message) {
    if (message != nullptr) {
        ESP_LOGW("RodakOS", "%s", message);
    }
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
            (void)self->ledger.Complete(ticket, kOkAckJson);
            ++self->executed_commands;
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

    bool system_ready_seen = false;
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

void ScheduleNextRuntimeTurn(rodak::AppCtx& ctx, uint32_t next_round) {
    // Burst 16 user signal bits onto the live app_main UserAppRuntime so its own AppActorLoop
    // exercises real FreeRTOS xTaskNotifyGive/ulTaskNotifyTake coalescing on every round too.
    for (uint32_t i = 0; i < kCoalescedSignalsPerRound; ++i) {
        ctx.SignalUserBits(0x1u | ((i & 0x3u) << 1));
    }
    (void)ctx.PostToApp(rodak::Event{
        .kind = rodak::EventKind::kCustom,
        .subkind = kSmokeRoundEventSubkind,
        .source_id = 0,
        .value_a = static_cast<int32_t>(next_round),
        .value_b = 0,
        .sequence = next_round,
    });
}

std::string ReadEffectiveFaultMode() {
    const std::string_view compile_fault{RODAKOS_QEMU_SMOKE_FAULT_MODE};
    if (!compile_fault.empty()) {
        return std::string(compile_fault);
    }
    char flash_buf[64] = {};
    if (esp_flash_read(nullptr, flash_buf, kQemuFaultMarkerFlashOffset, sizeof(flash_buf) - 1) !=
        ESP_OK) {
        return {};
    }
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
    app.finished = true;

    const std::string fault_mode = ReadEffectiveFaultMode();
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
    } else if (!fault_mode.empty()) {
        app.RecordFailure("unknown_fault_mode");
    }

#if RODAKOS_QEMU_HAS_SENSOR_HUB
    if (auto* sensor_hub = ctx.Service<SensorHubService>("sensor_hub"); sensor_hub != nullptr) {
        for (int wait_step = 0;
             wait_step < 40 && sensor_hub->GetTempHumiditySnapshot().sequence == 0; ++wait_step) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        const TempHumiditySnapshot snap = sensor_hub->GetTempHumiditySnapshot();
        if (snap.status != SensorReadStatus::kOffline &&
            snap.status != SensorReadStatus::kUnprobed) {
            app.RecordFailure("expected_offline_sensor_degradation");
        }
    } else {
        app.RecordFailure("missing_sensor_hub_service");
    }
#else
    (void)ctx;
#endif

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
        app.runtime_user_coalesced_batches == 0) {
        app.RecordFailure("incomplete_workload_counters");
    }
    if (stack_min_free < kHardStackWatermarkFloorBytes ||
        actor_lowest < kHardStackWatermarkFloorBytes) {
        app.RecordFailure("stack_watermark_below_1536");
    }

    std::printf(
        "RODAKOS_QEMU_SMOKE_METRICS rounds=%u busy_rejections=%u inflight_replays=%u "
        "coalesced_batches=%u runtime_coalesced=%u heap_integrity=%d "
        "stack_min_free=%u actor_lowest_stack=%u\n",
        static_cast<unsigned>(app.completed_rounds),
        static_cast<unsigned>(app.busy_rejections),
        static_cast<unsigned>(app.inflight_replays),
        static_cast<unsigned>(coalesced_total),
        static_cast<unsigned>(app.runtime_user_coalesced_batches),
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
    ScheduleNextRuntimeTurn(ctx, 0);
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

    // Coalesced user bits posted via AppCtx::SignalUserBits arrive as EventKind::kCustom subkind=1.
    if (event.kind == rodak::EventKind::kCustom && event.subkind == 1) {
        ++app.runtime_user_coalesced_batches;
        return;
    }

    if (event.kind != rodak::EventKind::kCustom || event.subkind != kSmokeRoundEventSubkind) {
        return;
    }

    if (!app.system_ready_seen) {
        app.RecordFailure("missing_on_system_ready");
        FinishSmokeWorkload(ctx, app);
        return;
    }

    const uint32_t round_idx = app.completed_rounds;
    if (!app.RunOneDeterministicRound(round_idx)) {
        FinishSmokeWorkload(ctx, app);
        return;
    }
    ++app.completed_rounds;
    app.shadow_counter = static_cast<int64_t>(app.completed_rounds);

    if (app.completed_rounds < kTargetRounds) {
        ScheduleNextRuntimeTurn(ctx, app.completed_rounds);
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
};

const rodak::StandardProductSpec* g_active_headless_spec = nullptr;

bool ComposeQemuSmokeHeadless(rodak::StandardCtx& ctx) {
    if (ctx.ops == nullptr || g_active_headless_spec == nullptr) {
        return false;
    }
    ctx.spec = g_active_headless_spec;
    // Espressif QEMU omits RF PHY radio calibration registers, so Wi-Fi PHY bring-up is skipped
    // while exercising full NVS, Board Manager I2C/GPIO, offline SensorHub degradation, Direct A/B
    // OTA confirmation, UnifiedMqtt/CommandLedger composition, and app_main AppActorLoop execution.
    return ctx.ops->init_cloud_config != nullptr && ctx.ops->init_cloud_config(ctx) &&
           ctx.ops->init_light != nullptr && ctx.ops->init_light(ctx) &&
           ctx.ops->init_status_led != nullptr && ctx.ops->init_status_led(ctx) &&
           ctx.ops->init_temp_humidity_sensor != nullptr &&
           ctx.ops->init_temp_humidity_sensor(ctx) &&
           ctx.ops->init_ota_direct_ab != nullptr && ctx.ops->init_ota_direct_ab(ctx) &&
           ctx.ops->init_unified_mqtt != nullptr && ctx.ops->init_unified_mqtt(ctx) &&
           ctx.ops->init_board_buttons != nullptr && ctx.ops->init_board_buttons(ctx) &&
           ctx.ops->init_lan_onboarding != nullptr && ctx.ops->init_lan_onboarding(ctx) &&
           ctx.ops->init_serial_provisioning != nullptr &&
           ctx.ops->init_serial_provisioning(ctx) &&
           ctx.ops->bind_user_app_runtime != nullptr && ctx.ops->bind_user_app_runtime(ctx);
}

}  // namespace

int RunQemuSmokeHeadlessRodakOs(const rodak::StandardProductSpec& spec) {
    static QemuSmokeAppState smoke_state{};
    g_active_headless_spec = &spec;
    const rodak::ProductSystemOps qemu_system_ops{
        .context = nullptr,
        .on_stage_enter = nullptr,
        .init_nvs_and_factory_reset = InitNvsAndFactoryResetForQemu,
        .init_board_manager = InitBoardManagerForQemu,
        .default_auto_connect_wifi = nullptr,
        .on_boot_ready = OnQemuBootReady,
        .on_system_warning = OnQemuSystemWarning,
    };
    return rodak::RunStandardProductWithSystemOps(kQemuSmokeAppDescriptor, &smoke_state,
                                                  ComposeQemuSmokeHeadless, spec, nullptr,
                                                  &qemu_system_ops);
}

}  // namespace rodakos
