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
// function pointer and context, keeps its request on the caller's stack and allocates nothing.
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
    // the bound target and waits. Returns false without running anything when `work` is null
    // or, for a hand-over, when no target is bound.
    bool RunWithInternalStack(Work work, void* context);
    // Runs `work` on the bound target: at once when the caller is the target, otherwise by
    // hand-over. Returns false without running anything when `work` is null or no target is
    // bound.
    bool RunOnTargetTask(Work work, void* context);

    // The single-argument contract intercepts an empty value only for nullptr, function
    // pointers and wrappers that provide an `== nullptr` emptiness check. The caller guarantees
    // that any other custom function object is callable.
    template <typename Callable>
    bool RunWithInternalStack(Callable&& work) {
        using Target = std::remove_cvref_t<Callable>;
        if constexpr (std::is_null_pointer_v<Target>) {
            return false;
        } else {
            // The thunk is never null, so an empty callable must be caught before it is wrapped.
            // Wrappers are recognised by an operator== they declare, in either operand order,
            // since C++20 rewrites `work == nullptr` to a reversed `nullptr == work` candidate.
            // A captureless lambda only reaches `== nullptr` through its built-in function
            // pointer conversion, which no explicit operator== call finds, so plain lambdas
            // keep a check-free forward.
            if constexpr ((std::is_pointer_v<Target> &&
                           std::is_function_v<std::remove_pointer_t<Target>>) ||
                          ((requires { operator==(work, nullptr); } ||
                            requires { operator==(nullptr, work); } ||
                            requires { work.operator==(nullptr); }) &&
                           requires { static_cast<bool>(work == nullptr); })) {
                if (static_cast<bool>(work == nullptr)) return false;
            }
            return RunWithInternalStack(&Invoke<std::remove_reference_t<Callable>>, Borrow(work));
        }
    }
    template <typename Callable>
    bool RunOnTargetTask(Callable&& work) {
        using Target = std::remove_cvref_t<Callable>;
        if constexpr (std::is_null_pointer_v<Target>) {
            return false;
        } else {
            if constexpr ((std::is_pointer_v<Target> &&
                           std::is_function_v<std::remove_pointer_t<Target>>) ||
                          ((requires { operator==(work, nullptr); } ||
                            requires { operator==(nullptr, work); } ||
                            requires { work.operator==(nullptr); }) &&
                           requires { static_cast<bool>(work == nullptr); })) {
                if (static_cast<bool>(work == nullptr)) return false;
            }
            return RunOnTargetTask(&Invoke<std::remove_reference_t<Callable>>, Borrow(work));
        }
    }

    // Call only on the bound target. Runs at most one pending submission; returns whether it ran.
    bool Pump();

private:
    // Lives on the submitter's stack until its Submit call returns.
    struct Request {
        Work work;
        void* context;
    };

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
    // Held by one submitter from posting until it has seen its own request complete, so a
    // second submitter can neither overwrite an unclaimed request nor reuse the slot before
    // that wake-up. This is what makes "both pointers null" mean "my request completed".
    std::mutex submit_mutex_;
    // Guards request_ and waiter_. Pending: both set. Running: only waiter_ set. Completed:
    // both null again.
    std::mutex slot_mutex_;
    Request* request_ = nullptr;
    TaskHandle_t waiter_ = nullptr;
};

// The OTA, LAN and QR services each embed a slot in internal .bss. It must stay at the size of
// the inline hand-over state it replaced (two mutexes, the request and waiter pointers and the
// target), with no state, ticket or padding added.
static_assert(sizeof(InternalWorkSlot) ==
                  sizeof(std::atomic<TaskHandle_t>) + 2 * sizeof(std::mutex) + 2 * sizeof(void*),
              "InternalWorkSlot must not grow resident internal SRAM");
#if UINTPTR_MAX == UINT32_MAX
static_assert(sizeof(InternalWorkSlot) == 5 * sizeof(void*),
              "InternalWorkSlot must stay 20 bytes on the 32-bit target");
#endif

// Ticks left in a wait of `period` that began at `started`. Samples `now` once, so a
// preemption across the deadline yields 0 instead of an unsigned underflow.
inline TickType_t RemainingWaitTicks(TickType_t started, TickType_t now, TickType_t period) {
    const TickType_t elapsed = now - started;
    return elapsed >= period ? 0 : period - elapsed;
}

}  // namespace rodakos
