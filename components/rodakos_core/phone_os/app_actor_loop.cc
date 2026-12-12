#include "phone_os/app_actor_loop.h"

#include <algorithm>
#include <chrono>
#include <limits>

namespace rodak {

void StdThreadDoorbell::Ring() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        signaled_ = true;
    }
    cv_.notify_one();
}

bool StdThreadDoorbell::Wait(uint32_t timeout_ms) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (!signaled_ && timeout_ms > 0) {
        cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms), [this]() { return signaled_; });
    }
    const bool woke_by_signal = signaled_;
    signaled_ = false;
    return woke_by_signal;
}

void StdThreadDoorbell::Reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    signaled_ = false;
}

AppActorLoop::AppActorLoop(const ActorPlatformOps& platform,
                           const ActorCallbacks& callbacks,
                           const ActorScheduleConfig& config)
    : platform_(platform), callbacks_(callbacks), config_(config) {}

int64_t AppActorLoop::NowUs() const {
    if (platform_.now_us != nullptr) {
        return platform_.now_us(platform_.context);
    }
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::microseconds>(now).count();
}

void AppActorLoop::RingDoorbell() {
    if (platform_.ring_doorbell != nullptr) {
        platform_.ring_doorbell(platform_.context);
    }
}

bool AppActorLoop::TryEnqueueCommand(const ActorCommandItem& item) {
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (command_count_ >= kCommandQueueCapacity) {
            return false;
        }
        const size_t tail = (command_head_ + command_count_) % kCommandQueueCapacity;
        command_ring_[tail] = item;
        ++command_count_;
    }
    RingDoorbell();
    return true;
}

bool AppActorLoop::PostEvent(const Event& event) {
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (event_count_ >= kEventQueueCapacity) {
            return false;
        }
        const size_t tail = (event_head_ + event_count_) % kEventQueueCapacity;
        event_ring_[tail] = event;
        ++event_count_;
    }
    RingDoorbell();
    return true;
}

void AppActorLoop::SignalBits(uint32_t bits) {
    if (bits == 0) {
        return;
    }
    signal_bits_.fetch_or(bits, std::memory_order_release);
    if ((bits & ActorSignalBits::kStopRequested) != 0) {
        stop_requested_.store(true, std::memory_order_release);
    }
    RingDoorbell();
}

void AppActorLoop::NotifyInternalWork() {
    SignalBits(ActorSignalBits::kSystemWork);
}

void AppActorLoop::RequestStop() {
    stop_requested_.store(true, std::memory_order_release);
    SignalBits(ActorSignalBits::kStopRequested);
}

size_t AppActorLoop::queued_commands() const {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    return command_count_;
}

size_t AppActorLoop::queued_events() const {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    return event_count_;
}

bool AppActorLoop::TryPopCommand(ActorCommandItem& out) {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    if (command_count_ == 0) {
        return false;
    }
    out = command_ring_[command_head_];
    command_head_ = (command_head_ + 1) % kCommandQueueCapacity;
    --command_count_;
    return true;
}

bool AppActorLoop::TryPopEvent(Event& out) {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    if (event_count_ == 0) {
        return false;
    }
    out = event_ring_[event_head_];
    event_head_ = (event_head_ + 1) % kEventQueueCapacity;
    --event_count_;
    return true;
}

bool AppActorLoop::HasPendingInputs() const {
    const uint32_t mask =
        ~(ActorSignalBits::kSystemWork | ActorSignalBits::kStopRequested);
    if ((signal_bits_.load(std::memory_order_acquire) & mask) != 0) {
        return true;
    }
    std::lock_guard<std::mutex> lock(queue_mutex_);
    return command_count_ > 0 || event_count_ > 0;
}

void AppActorLoop::DrainInternalWork() {
    // Clear kSystemWork bit before pumping so a concurrent NotifyInternalWork sets it again.
    signal_bits_.fetch_and(~ActorSignalBits::kSystemWork, std::memory_order_acq_rel);
    if (callbacks_.pump_internal_work == nullptr) {
        return;
    }
    const size_t limit = config_.max_internal_work_burst > 0 ? config_.max_internal_work_burst : 1;
    for (size_t i = 0; i < limit; ++i) {
        if (!callbacks_.pump_internal_work(callbacks_.context)) {
            break;
        }
        ++internal_work_runs_;
    }
}

void AppActorLoop::CheckStackWatermark() {
    if (platform_.read_stack_min_free_bytes == nullptr || config_.min_stack_watermark_bytes == 0) {
        return;
    }
    const uint32_t min_free = platform_.read_stack_min_free_bytes(platform_.context);
    if (min_free == 0) {
        return;
    }
    if (min_free < lowest_stack_free_bytes_) {
        lowest_stack_free_bytes_ = min_free;
    }
    if (min_free < config_.min_stack_watermark_bytes &&
        min_free < last_warned_stack_free_bytes_) {
        last_warned_stack_free_bytes_ = min_free;
        ++stack_watermark_warnings_;
        if (platform_.on_warning != nullptr) {
            platform_.on_warning(platform_.context, "stack_watermark_low_bytes",
                                 static_cast<int64_t>(min_free));
        }
    }
}

template <typename Fn>
void AppActorLoop::RunTimedUserCallback(Fn&& fn) {
    const int64_t started_us = NowUs();
    fn();
    const int64_t elapsed_us = NowUs() - started_us;
    if (config_.callback_budget_us > 0 && elapsed_us > config_.callback_budget_us) {
        ++slow_callback_warnings_;
        if (platform_.on_warning != nullptr) {
            platform_.on_warning(platform_.context, "callback_budget_exceeded_us", elapsed_us);
        }
    }
    // Rule 1 & Rule 4: Re-check high-priority internal system work and stack watermark after every
    // user callback so multi-item bursts cannot delay OTA/LAN handoffs.
    DrainInternalWork();
    CheckStackWatermark();
}

uint32_t AppActorLoop::ComputeNextWaitMs(int64_t now_us) const {
    if (stop_requested_.load(std::memory_order_acquire) || HasPendingInputs() ||
        (signal_bits_.load(std::memory_order_acquire) & ActorSignalBits::kSystemWork) != 0) {
        return 0;
    }
    int64_t earliest_us = std::numeric_limits<int64_t>::max();
    if (config_.led_tick_period_us > 0) {
        earliest_us = std::min(earliest_us, next_led_tick_us_);
    }
    if (config_.user_timer_period_us > 0 && callbacks_.on_user_timer != nullptr) {
        earliest_us = std::min(earliest_us, next_user_timer_us_);
    }
    if (config_.health_log_period_us > 0 && callbacks_.on_health_tick != nullptr) {
        earliest_us = std::min(earliest_us, next_health_log_us_);
    }
    if (callbacks_.next_external_deadline_us != nullptr) {
        const int64_t external_deadline_us =
            callbacks_.next_external_deadline_us(callbacks_.context);
        if (external_deadline_us > 0) {
            earliest_us = std::min(earliest_us, external_deadline_us);
        }
    }
    if (earliest_us == std::numeric_limits<int64_t>::max()) {
        return 100;
    }
    if (earliest_us <= now_us) {
        return 0;
    }
    const int64_t remaining_us = earliest_us - now_us;
    const int64_t wait_ms = (remaining_us + 999) / 1000;
    if (wait_ms > static_cast<int64_t>(std::numeric_limits<uint32_t>::max())) {
        return std::numeric_limits<uint32_t>::max();
    }
    return static_cast<uint32_t>(wait_ms);
}

uint32_t AppActorLoop::PollOnce() {
    const int64_t initial_now_us = NowUs();
    if (!deadlines_initialized_) {
        deadlines_initialized_ = true;
        // Fire the initial status LED tick immediately at boot, matching RunHeadlessMainLoop.
        next_led_tick_us_ = initial_now_us;
        next_user_timer_us_ = config_.user_timer_period_us > 0
                                  ? initial_now_us + config_.user_timer_period_us
                                  : std::numeric_limits<int64_t>::max();
        next_health_log_us_ = config_.health_log_period_us > 0
                                  ? initial_now_us + config_.health_log_period_us
                                  : std::numeric_limits<int64_t>::max();
    }

    // Rule 1: Drain internal system work first on every wakeup.
    DrainInternalWork();
    CheckStackWatermark();

    // Inspect coalesced atomic bitflags (Rule 3).
    const uint32_t actionable_mask =
        ~(ActorSignalBits::kSystemWork | ActorSignalBits::kStopRequested);
    const uint32_t claimed_bits =
        signal_bits_.fetch_and(~actionable_mask, std::memory_order_acq_rel) & actionable_mask;
    if (claimed_bits != 0 && callbacks_.on_coalesced_signals != nullptr) {
        RunTimedUserCallback([&]() {
            callbacks_.on_coalesced_signals(callbacks_.context, claimed_bits);
        });
    }

    // Drain bounded command queue (Rule 1 re-drains internal work after each command).
    for (size_t processed = 0; processed < kCommandQueueCapacity; ++processed) {
        if (stop_requested_.load(std::memory_order_acquire)) {
            break;
        }
        ActorCommandItem cmd{};
        if (!TryPopCommand(cmd)) {
            break;
        }
        if (callbacks_.on_command != nullptr) {
            RunTimedUserCallback([&]() { callbacks_.on_command(callbacks_.context, cmd); });
        }
    }

    // Drain discrete 16-byte POD events (Rule 1 re-drains internal work after each event).
    for (size_t processed = 0; processed < kEventQueueCapacity; ++processed) {
        if (stop_requested_.load(std::memory_order_acquire)) {
            break;
        }
        Event event{};
        if (!TryPopEvent(event)) {
            break;
        }
        if (callbacks_.on_event != nullptr) {
            RunTimedUserCallback([&]() { callbacks_.on_event(callbacks_.context, event); });
        }
    }

    // Deadline scheduling: min(led_tick, user_timer, health_log).
    const int64_t now_us = NowUs();
    if (config_.led_tick_period_us > 0 && now_us >= next_led_tick_us_) {
        const int64_t periods =
            ((now_us - next_led_tick_us_) / config_.led_tick_period_us) + 1;
        next_led_tick_us_ += periods * config_.led_tick_period_us;
        if (callbacks_.on_led_tick != nullptr) {
            callbacks_.on_led_tick(callbacks_.context, now_us);
        }
        DrainInternalWork();
        CheckStackWatermark();
    }

    if (config_.user_timer_period_us > 0 && callbacks_.on_user_timer != nullptr &&
        now_us >= next_user_timer_us_) {
        const int64_t periods =
            ((now_us - next_user_timer_us_) / config_.user_timer_period_us) + 1;
        next_user_timer_us_ += periods * config_.user_timer_period_us;
        RunTimedUserCallback([&]() { callbacks_.on_user_timer(callbacks_.context, now_us); });
    }

    if (config_.health_log_period_us > 0 && callbacks_.on_health_tick != nullptr &&
        now_us >= next_health_log_us_) {
        const int64_t periods =
            ((now_us - next_health_log_us_) / config_.health_log_period_us) + 1;
        next_health_log_us_ += periods * config_.health_log_period_us;
        CheckStackWatermark();
        callbacks_.on_health_tick(callbacks_.context, now_us,
                                  lowest_stack_free_bytes_ == UINT32_MAX
                                      ? 0
                                      : lowest_stack_free_bytes_);
    }

    return ComputeNextWaitMs(NowUs());
}

void AppActorLoop::Run() {
    while (!stop_requested_.load(std::memory_order_acquire)) {
        const uint32_t wait_ms = PollOnce();
        if (stop_requested_.load(std::memory_order_acquire)) {
            break;
        }
        if (platform_.wait_doorbell != nullptr) {
            platform_.wait_doorbell(platform_.context, wait_ms);
        }
    }
    // Final system work drain before exit in host tests.
    DrainInternalWork();
}

}  // namespace rodak
