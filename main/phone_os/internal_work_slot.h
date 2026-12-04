#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <type_traits>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace rodakos {

// Flash and NVS access disables the cache, so a task whose stack is in PSRAM must not run it.
// One slot per service hands such work, or deep-stack work such as a TLS credential refresh,
// to one permanent internal-stack target task (app_main). A submission borrows the caller's
// function pointer and context and allocates nothing.
//
// Bind the target once, before any task that can submit is reachable. The owner must stop
// all submitters and the target's Pump calls before it destroys the slot.
class InternalWorkSlot {
public:
    using Work = void (*)(void* context);

    InternalWorkSlot() = default;
    InternalWorkSlot(const InternalWorkSlot&) = delete;
    InternalWorkSlot& operator=(const InternalWorkSlot&) = delete;

    void Bind(TaskHandle_t target) { target_.store(target); }
    TaskHandle_t target() const { return target_.load(); }

    // Runs `work` at once when the current stack is in internal RAM. Otherwise hands it to
    // the bound target and waits. Returns false without running it when no target is bound.
    bool RunWithInternalStack(Work work, void* context);
    // Runs `work` on the bound target: at once when the caller is the target, otherwise by
    // hand-over. Returns false without running it when no target is bound.
    bool RunOnTargetTask(Work work, void* context);

    template <typename Callable>
    bool RunWithInternalStack(Callable&& work) {
        return RunWithInternalStack(&Invoke<std::remove_reference_t<Callable>>, Borrow(work));
    }
    template <typename Callable>
    bool RunOnTargetTask(Callable&& work) {
        return RunOnTargetTask(&Invoke<std::remove_reference_t<Callable>>, Borrow(work));
    }

    // Call only on the bound target. Runs at most one pending submission; returns whether it ran.
    bool Pump();

private:
    enum class State : uint8_t { kIdle, kPending, kRunning };

    template <typename Callable>
    static void Invoke(void* context) {
        (*static_cast<Callable*>(context))();
    }
    template <typename Callable>
    static void* Borrow(Callable& work) {
        return const_cast<void*>(static_cast<const void*>(std::addressof(work)));
    }

    bool Submit(Work work, void* context);

    std::atomic<TaskHandle_t> target_{nullptr};
    // Held by one submitter from posting until it has confirmed its own ticket, so a second
    // submitter can neither overwrite an unclaimed slot nor reuse it before that wake-up.
    std::mutex submit_mutex_;
    std::mutex slot_mutex_;
    State state_ = State::kIdle;
    Work work_ = nullptr;
    void* context_ = nullptr;
    TaskHandle_t waiter_ = nullptr;
    uint32_t next_ticket_ = 0;
    uint32_t pending_ticket_ = 0;
    uint32_t completed_ticket_ = 0;
};

// Ticks left in a wait of `period` that began at `started`. Samples `now` once, so a
// preemption across the deadline yields 0 instead of an unsigned underflow.
inline TickType_t RemainingWaitTicks(TickType_t started, TickType_t now, TickType_t period) {
    const TickType_t elapsed = now - started;
    return elapsed >= period ? 0 : period - elapsed;
}

}  // namespace rodakos
