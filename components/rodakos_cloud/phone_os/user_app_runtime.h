#pragma once

#include "phone_os/app_actor_loop.h"
#include "phone_os/mqtt_dispatch_handler.h"
#include "phone_os/mqtt_shadow_effects_handler.h"
#include "phone_os/unified_mqtt_service.h"
#include "phone_os/user_app.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#ifndef ESP_PLATFORM
#include <thread>
#endif

namespace rodak {

struct UserServiceEntry {
    std::string_view name;
    void* instance = nullptr;
};

struct UserAppRuntimeHooks {
    void* context = nullptr;
    bool (*pump_internal_work)(void* context) = nullptr;
    void (*on_led_tick)(void* context, int64_t now_us) = nullptr;
    void (*on_health_tick)(void* context, int64_t now_us, uint32_t lowest_stack_free_bytes) = nullptr;
    // Optional callback for system-owned coalesced bits (e.g., sensor update / boot button) so
    // Standard products translate hardware signals into UserApp Events on app_main.
    void (*on_system_signals)(void* context, uint32_t signal_bits, AppCtx& app_ctx) = nullptr;
    // Optional post-dispatch hook invoked on app_main immediately after any command, event,
    // user timer, or coalesced signal turn finishes so compact displays refresh without waiting
    // for the next 100 ms LED tick.
    void (*on_after_dispatch)(void* context, int64_t now_us) = nullptr;
};

// System-layer bridge binding a declarative UserAppDescriptor to UnifiedMqttService and the
// single-threaded app_main AppActorLoop. Exposes only Command, Shadow, and Telemetry (no raw
// MqttTopicRoute in Standard tier per Blueprint Section 4.2).
class UserAppRuntime {
public:
    static constexpr size_t kMaxInlineCommandPayloadBytes = 512;
    static constexpr size_t kCommandSlotCapacity = AppActorLoop::kCommandQueueCapacity + 2;
    static constexpr uint32_t kDefaultDeferredTimeoutMs = 15'000;

    UserAppRuntime(const UserAppDescriptor& descriptor,
                   void* user_state,
                   rodakos::UnifiedMqttService* mqtt_service,
                   const ActorPlatformOps& platform_ops,
                   const UserAppRuntimeHooks& hooks = {},
                   std::span<const UserServiceEntry> services = {},
                   const ActorScheduleConfig& schedule_overrides = {});
    ~UserAppRuntime();
    UserAppRuntime(const UserAppRuntime&) = delete;
    UserAppRuntime& operator=(const UserAppRuntime&) = delete;

    // Registers Command, Shadow, Telemetry, Connected, and Disconnected hooks on
    // UnifiedMqttService. Must be called before UnifiedMqttService::Start().
    bool AttachToMqtt();

    // Overrides the per-command deadline for deferred user commands (0 disables timeout; default is
    // descriptor.deferred_command_timeout_ms when non-zero, otherwise kDefaultDeferredTimeoutMs).
    void SetDeferredCommandTimeoutMs(uint32_t timeout_ms);

    // Executes UserAppDescriptor::on_system_ready on app_main and populates initial reported shadow
    // and telemetry snapshots before UnifiedMqttService::Start() connects.
    void StartOnAppMain();

    // Runs one actor iteration on app_main (for host tests).
    uint32_t PollOnce();

    // Runs the blocking app_main actor loop until RequestStop().
    void RunLoop();
    void RequestStop() { actor_loop_.RequestStop(); }

    AppActorLoop& actor_loop() { return actor_loop_; }
    const AppActorLoop& actor_loop() const { return actor_loop_; }
    AppCtx& app_ctx() { return app_ctx_; }
    const UserAppDescriptor& descriptor() const { return descriptor_; }

    bool PostToApp(const Event& event) { return actor_loop_.PostEvent(event); }
    void SignalSystemBits(uint32_t bits) { actor_loop_.SignalBits(bits); }

    // Refreshes cached shadow/telemetry snapshots on app_main (called automatically after every
    // user callback; exposed for custom hooks).
    void RefreshSnapshotsOnAppMain();

private:
    struct CommandSlot {
        bool occupied = false;
        uint16_t command_index = 0;
        uint32_t sequence = 0;
        rodakos::MqttDeferredCommandToken token{};
        size_t payload_len = 0;
        std::array<char, kMaxInlineCommandPayloadBytes + 1> payload{};
    };

    struct ActiveDeferredSlot {
        bool active = false;
        rodakos::MqttDeferredCommandToken token{};
        int64_t deadline_us = 0;
    };

    struct RuntimeLifetimeCell {
        std::recursive_mutex mutex;
        UserAppRuntime* runtime = nullptr;
    };

    static ActorCallbacks MakeActorCallbacks(UserAppRuntime* self);
    static ActorScheduleConfig MakeScheduleConfig(const UserAppDescriptor& descriptor,
                                                  const ActorScheduleConfig& overrides);

    // UnifiedMqttService callbacks (execute on mqtt_worker; never run UserApp code directly).
    static rodakos::MqttCommandExecOutcome OnMqttCommand(
        void* context, std::string_view command_name, std::string_view command_no,
        std::string_view raw_payload, const rodakos::MqttCommandRequest& request,
        const rodakos::MqttDeferredCommandToken& token, cJSON* result, std::string& error_code);
    static bool OnMqttDesiredShadow(void* context, const cJSON* desired_object);
    static void OnMqttAddReportedShadow(void* context, cJSON* reported_root);
    static void OnMqttAddTelemetry(void* context, cJSON* telemetry_root);
    static void OnMqttConnected(void* context);
    static void OnMqttDisconnected(void* context);

    // DeferredReply completion callback (safe from app_main, background threads, or after teardown).
    static bool CompleteDeferredFromApp(const std::weak_ptr<void>& lifetime_guard,
                                        uint64_t authority, uint64_t sequence,
                                        uint32_t binding_epoch, bool binding_scoped_replay,
                                        bool success, std::string_view json_or_error);

    // AppActorLoop callbacks (execute serially on app_main).
    static bool PumpInternalWorkThunk(void* context);
    static void OnActorCommandThunk(void* context, const ActorCommandItem& item);
    static void OnActorSignalsThunk(void* context, uint32_t signal_bits);
    static void OnActorEventThunk(void* context, const Event& event);
    static void OnActorLedTickThunk(void* context, int64_t now_us);
    static void OnActorUserTimerThunk(void* context, int64_t now_us);
    static void OnActorHealthTickThunk(void* context, int64_t now_us, uint32_t lowest_stack_free);
    static int64_t NextExternalDeadlineUsThunk(void* context);

    int64_t NowUs() const;
    void BindActorThread();
    int64_t EarliestDeferredDeadlineUs();
    void TrackDeferredDeadline(const rodakos::MqttDeferredCommandToken& token);
    void ClearActiveDeferredLocked(uint64_t authority, uint64_t sequence);
    bool SweepExpiredDeferredCommandsOnAppMain();
    void HandleActorCommand(const ActorCommandItem& item);
    void HandleActorSignals(uint32_t signal_bits);
    void ApplyPendingDesiredShadowOnAppMain();
    void FlushPendingPublishRequestsOnAppMain();
    int FindCommandIndex(std::string_view name) const;

    const UserAppDescriptor& descriptor_;
    rodakos::UnifiedMqttService* mqtt_service_ = nullptr;
    ActorPlatformOps platform_ops_{};
    UserAppRuntimeHooks hooks_{};
    std::span<const UserServiceEntry> services_{};
    AppCtx app_ctx_;
    AppActorLoop actor_loop_;

    std::mutex command_slot_mutex_;
    std::array<CommandSlot, kCommandSlotCapacity> command_slots_{};
    uint32_t next_command_seq_ = 0;

    std::shared_ptr<RuntimeLifetimeCell> lifetime_cell_;
    std::mutex deferred_mutex_;
    std::array<ActiveDeferredSlot, rodakos::UnifiedMqttService::kMaxUserInFlightCommands>
        active_deferred_{};
    int64_t deferred_timeout_us_ = static_cast<int64_t>(kDefaultDeferredTimeoutMs) * 1000;
#ifdef ESP_PLATFORM
    using ActorThreadId = void*;
#else
    using ActorThreadId = std::thread::id;
#endif
    static ActorThreadId CurrentActorThreadId();
    ActorThreadId actor_thread_id_{};
    bool actor_thread_bound_ = false;
    std::atomic<bool> off_thread_completion_pending_{false};

    std::mutex snapshot_mutex_;
    std::string pending_desired_shadow_json_;
    std::string cached_reported_shadow_json_{"{}"};
    std::string cached_telemetry_json_{"{}"};

    bool shadow_report_requested_ = false;
    bool telemetry_publish_requested_ = false;
    bool started_on_app_main_ = false;
};

}  // namespace rodak

namespace rodakos {
using rodak::UserAppRuntime;
using rodak::UserAppRuntimeHooks;
using rodak::UserServiceEntry;
}  // namespace rodakos
