#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <type_traits>

namespace rodak {

enum class EventKind : uint8_t {
    kNone = 0,
    kSensorUpdated = 1,
    kButton = 2,
    kUserTimer = 3,
    kCloudConnected = 4,
    kCloudDisconnected = 5,
    kCustom = 6,
};

// Fixed 16-byte POD event payload for zero-allocation edge automation on app_main.
struct Event {
    EventKind kind = EventKind::kNone;
    uint8_t subkind = 0;
    uint16_t source_id = 0;
    int32_t value_a = 0;
    int32_t value_b = 0;
    uint32_t sequence = 0;
};

static_assert(sizeof(Event) == 16, "rodak::Event must remain an exact 16-byte POD");
static_assert(std::is_trivially_copyable_v<Event>, "rodak::Event must be trivially copyable");

// Fixed 16-byte queued command handle referencing pre-allocated command storage in the bridge.
struct ActorCommandItem {
    uint16_t command_index = 0;
    uint16_t slot_index = 0;
    uint32_t sequence = 0;
    uint64_t ticket_tag = 0;
};

static_assert(sizeof(ActorCommandItem) == 16,
              "rodak::ActorCommandItem must remain an exact 16-byte POD");
static_assert(std::is_trivially_copyable_v<ActorCommandItem>,
              "rodak::ActorCommandItem must be trivially copyable");

// Built-in coalesced atomic doorbell bitflags (bits 0..7 reserved for system/runtime signals;
// bits 8..31 available for user coalesced signals).
struct ActorSignalBits {
    static constexpr uint32_t kSystemWork = 1u << 0;
    static constexpr uint32_t kShadowDesired = 1u << 1;
    static constexpr uint32_t kSensorUpdated = 1u << 2;
    static constexpr uint32_t kButtonSingleClick = 1u << 3;
    static constexpr uint32_t kButtonLongPress = 1u << 4;
    static constexpr uint32_t kCloudConnected = 1u << 5;
    static constexpr uint32_t kCloudDisconnected = 1u << 6;
    static constexpr uint32_t kStopRequested = 1u << 7;
    static constexpr uint32_t kUserShift = 8;
};

struct ActorPlatformOps {
    void* context = nullptr;
    int64_t (*now_us)(void* context) = nullptr;
    // Blocks up to timeout_ms waiting for a doorbell notification and clears pending notifications
    // on wakeup (matching FreeRTOS ulTaskNotifyTake(pdTRUE, ticks)).
    bool (*wait_doorbell)(void* context, uint32_t timeout_ms) = nullptr;
    // Wakes wait_doorbell from any task/thread (matching FreeRTOS xTaskNotifyGive).
    void (*ring_doorbell)(void* context) = nullptr;
    // Optional stack high-water mark in free bytes for the actor task; 0 disables checking.
    uint32_t (*read_stack_min_free_bytes)(void* context) = nullptr;
    // Optional diagnostic callback invoked on >50 ms user callbacks or <1.5 KiB stack margin.
    void (*on_warning)(void* context, const char* category, int64_t value) = nullptr;
};

struct ActorCallbacks {
    void* context = nullptr;
    // Rule 1: System internal work (OTA / LAN NVS handoffs). Returns true when a work item ran.
    bool (*pump_internal_work)(void* context) = nullptr;
    // Dispatches one dequeued command item on app_main.
    void (*on_command)(void* context, const ActorCommandItem& item) = nullptr;
    // Dispatches coalesced signal bits (excluding kSystemWork and kStopRequested) on app_main.
    void (*on_coalesced_signals)(void* context, uint32_t signal_bits) = nullptr;
    // Dispatches one discrete 16-byte POD Event on app_main.
    void (*on_event)(void* context, const Event& event) = nullptr;
    // Periodic 100 ms status LED / 1 s housekeeping cadence callback.
    void (*on_led_tick)(void* context, int64_t now_us) = nullptr;
    // Optional periodic UserApp timer callback.
    void (*on_user_timer)(void* context, int64_t now_us) = nullptr;
    // Periodic 30 s Main health diagnostic callback.
    void (*on_health_tick)(void* context, int64_t now_us, uint32_t lowest_stack_free_bytes) = nullptr;
    // Optional earliest auxiliary deadline in microseconds (<= 0 or INT64_MAX when none is active),
    // allowing runtime timers such as deferred-command timeouts to wake the loop even when
    // led_tick_period_us is disabled.
    int64_t (*next_external_deadline_us)(void* context) = nullptr;
};

struct ActorScheduleConfig {
    int64_t led_tick_period_us = 100'000;          // 100 ms status LED cadence
    int64_t user_timer_period_us = 0;              // 0 = disabled
    int64_t health_log_period_us = 30'000'000;     // 30 s Main health log cadence
    int64_t callback_budget_us = 50'000;           // 50 ms Rule 2 non-blocking warning threshold
    uint32_t min_stack_watermark_bytes = 1536;     // ~1.5 KiB Rule 4 stack watermark gate
    size_t max_internal_work_burst = 16;
};

// Converts a millisecond timeout into RTOS ticks using ceiling division so positive sub-tick
// remaining waits (e.g., 1..9 ms at CONFIG_FREERTOS_HZ=100) block for at least 1 tick instead of
// truncating to 0 ticks and busy-spinning the actor task until the deadline.
constexpr uint32_t MsToWaitTicksCeil(uint32_t timeout_ms, uint32_t tick_hz) {
    if (timeout_ms == 0 || tick_hz == 0) {
        return 0;
    }
    const uint64_t ticks =
        (static_cast<uint64_t>(timeout_ms) * static_cast<uint64_t>(tick_hz) + 999ULL) / 1000ULL;
    if (ticks == 0) {
        return 1u;
    }
    return ticks > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(ticks);
}

// Portable std::thread doorbell + monotonic/injectable clock for host ASan/UBSan tests.
class StdThreadDoorbell {
public:
    StdThreadDoorbell() = default;

    void Ring();
    bool Wait(uint32_t timeout_ms);
    void Reset();

    static void RingThunk(void* ctx) { static_cast<StdThreadDoorbell*>(ctx)->Ring(); }
    static bool WaitThunk(void* ctx, uint32_t timeout_ms) {
        return static_cast<StdThreadDoorbell*>(ctx)->Wait(timeout_ms);
    }

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    bool signaled_ = false;
};

// Zero-extra-stack single-threaded actor pump running on app_main (Blueprint Section 4.3).
class AppActorLoop {
public:
    static constexpr size_t kCommandQueueCapacity = 8;
    static constexpr size_t kEventQueueCapacity = 16;

    AppActorLoop(const ActorPlatformOps& platform,
                 const ActorCallbacks& callbacks,
                 const ActorScheduleConfig& config = {});
    AppActorLoop(const AppActorLoop&) = delete;
    AppActorLoop& operator=(const AppActorLoop&) = delete;

    // Non-blocking producer APIs (thread-safe; ring the single actor doorbell on admission).
    bool TryEnqueueCommand(const ActorCommandItem& item);
    bool PostEvent(const Event& event);
    void SignalBits(uint32_t bits);
    void NotifyInternalWork();
    void RequestStop();

    // Runs one wakeup cycle (drains system work, inputs, due deadlines) and returns the next wait
    // timeout in milliseconds without sleeping. Useful for deterministic virtual-clock tests.
    uint32_t PollOnce();

    // Runs the actor loop until RequestStop() is signaled.
    void Run();

    size_t queued_commands() const;
    size_t queued_events() const;
    uint32_t pending_signal_bits() const {
        return signal_bits_.load(std::memory_order_acquire);
    }
    uint32_t slow_callback_warnings() const { return slow_callback_warnings_; }
    uint32_t stack_watermark_warnings() const { return stack_watermark_warnings_; }
    uint32_t lowest_stack_free_bytes() const { return lowest_stack_free_bytes_; }
    uint64_t internal_work_runs() const { return internal_work_runs_; }

private:
    int64_t NowUs() const;
    void RingDoorbell();
    void DrainInternalWork();
    void CheckStackWatermark();
    template <typename Fn>
    void RunTimedUserCallback(Fn&& fn);
    bool TryPopCommand(ActorCommandItem& out);
    bool TryPopEvent(Event& out);
    bool HasPendingInputs() const;
    uint32_t ComputeNextWaitMs(int64_t now_us) const;

    ActorPlatformOps platform_;
    ActorCallbacks callbacks_;
    ActorScheduleConfig config_;

    mutable std::mutex queue_mutex_;
    std::array<ActorCommandItem, kCommandQueueCapacity> command_ring_{};
    size_t command_head_ = 0;
    size_t command_count_ = 0;

    std::array<Event, kEventQueueCapacity> event_ring_{};
    size_t event_head_ = 0;
    size_t event_count_ = 0;

    std::atomic<uint32_t> signal_bits_{0};
    std::atomic<bool> stop_requested_{false};

    bool deadlines_initialized_ = false;
    int64_t next_led_tick_us_ = 0;
    int64_t next_user_timer_us_ = 0;
    int64_t next_health_log_us_ = 0;

    uint32_t slow_callback_warnings_ = 0;
    uint32_t stack_watermark_warnings_ = 0;
    uint32_t lowest_stack_free_bytes_ = UINT32_MAX;
    uint32_t last_warned_stack_free_bytes_ = UINT32_MAX;
    uint64_t internal_work_runs_ = 0;
};

}  // namespace rodak

namespace rodakos {
using rodak::ActorCallbacks;
using rodak::ActorCommandItem;
using rodak::ActorPlatformOps;
using rodak::ActorScheduleConfig;
using rodak::ActorSignalBits;
using rodak::AppActorLoop;
using rodak::Event;
using rodak::EventKind;
using rodak::MsToWaitTicksCeil;
using rodak::StdThreadDoorbell;
}  // namespace rodakos
