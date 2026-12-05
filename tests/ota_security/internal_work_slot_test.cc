#include "test_framework.h"
#include "ota_report_host.h"

#include "phone_os/internal_work_slot.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

using rodakos::InternalWorkSlot;

// Pumps one slot on its own target task identity, like the app_main loop.
class TargetPump {
public:
    explicit TargetPump(InternalWorkSlot& slot) : slot_(slot) {
        task_ = ota_report_host::CreateTask("app_main", true);
        slot_.Bind(task_);
        thread_ = std::thread([this]() {
            ota_report_host::SetCurrentTask(task_);
            while (!stop_.load()) {
                ulTaskNotifyTake(pdTRUE, 5);
                while (slot_.Pump()) {
                }
            }
            ota_report_host::SetCurrentTask(nullptr);
        });
    }
    ~TargetPump() {
        stop_.store(true);
        xTaskNotifyGive(task_);
        thread_.join();
        slot_.Bind(nullptr);
        ota_report_host::DestroyTask(task_);
    }
    TaskHandle_t task() const { return task_; }

private:
    InternalWorkSlot& slot_;
    TaskHandle_t task_ = nullptr;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

bool WaitFor(const std::function<bool()>& predicate, int timeout_ms = 2000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (!predicate()) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

}  // namespace

RODAK_TEST("InternalWorkSlot refuses an unbound hand-over from a PSRAM stack without running it") {
    InternalWorkSlot slot;
    TaskHandle_t psram = ota_report_host::CreateTask("ota_download", false);
    bool ran = true;
    bool result = true;
    std::thread caller([&]() {
        ota_report_host::SetCurrentTask(psram);
        ran = false;
        result = slot.RunWithInternalStack([&]() { ran = true; });
        ota_report_host::SetCurrentTask(nullptr);
    });
    caller.join();
    RODAK_CHECK_FALSE(result);
    RODAK_CHECK_FALSE(ran);
    ota_report_host::DestroyTask(psram);
}

RODAK_TEST("InternalWorkSlot refuses an unbound target hand-over even on an internal stack") {
    InternalWorkSlot slot;
    bool ran = false;
    RODAK_CHECK_FALSE(slot.RunOnTargetTask([&]() { ran = true; }));
    RODAK_CHECK_FALSE(ran);
    RODAK_CHECK_FALSE(slot.Pump());
}

RODAK_TEST("InternalWorkSlot runs internal-stack work inline and target work on the target") {
    InternalWorkSlot slot;
    TargetPump pump(slot);
    TaskHandle_t worker = ota_report_host::CreateTask("ota_report", true);
    TaskHandle_t inline_task = nullptr;
    TaskHandle_t target_task = nullptr;
    bool inline_ok = false;
    bool target_ok = false;
    std::thread caller([&]() {
        ota_report_host::SetCurrentTask(worker);
        inline_ok = slot.RunWithInternalStack([&]() { inline_task = xTaskGetCurrentTaskHandle(); });
        target_ok = slot.RunOnTargetTask([&]() { target_task = xTaskGetCurrentTaskHandle(); });
        ota_report_host::SetCurrentTask(nullptr);
    });
    caller.join();
    RODAK_CHECK(inline_ok);
    RODAK_CHECK(target_ok);
    RODAK_CHECK_EQ(inline_task, worker);
    RODAK_CHECK_EQ(target_task, pump.task());
    ota_report_host::DestroyTask(worker);
}

RODAK_TEST("InternalWorkSlot hands PSRAM-stack work to the bound target") {
    InternalWorkSlot slot;
    TargetPump pump(slot);
    TaskHandle_t psram = ota_report_host::CreateTask("ota_download", false);
    TaskHandle_t ran_on = nullptr;
    bool ok = false;
    std::thread caller([&]() {
        ota_report_host::SetCurrentTask(psram);
        ok = slot.RunWithInternalStack([&]() { ran_on = xTaskGetCurrentTaskHandle(); });
        ota_report_host::SetCurrentTask(nullptr);
    });
    caller.join();
    RODAK_CHECK(ok);
    RODAK_CHECK_EQ(ran_on, pump.task());
    ota_report_host::DestroyTask(psram);
}

RODAK_TEST("InternalWorkSlot runs re-entrant work directly on the target instead of deadlocking") {
    InternalWorkSlot slot;
    TargetPump pump(slot);
    TaskHandle_t psram = ota_report_host::CreateTask("ota_download", false);
    TaskHandle_t outer = nullptr;
    TaskHandle_t nested_target = nullptr;
    TaskHandle_t nested_internal = nullptr;
    bool nested_ok = false;
    bool ok = false;
    std::thread caller([&]() {
        ota_report_host::SetCurrentTask(psram);
        ok = slot.RunOnTargetTask([&]() {
            outer = xTaskGetCurrentTaskHandle();
            nested_ok = slot.RunOnTargetTask([&]() { nested_target = xTaskGetCurrentTaskHandle(); }) &&
                        slot.RunWithInternalStack(
                            [&]() { nested_internal = xTaskGetCurrentTaskHandle(); });
        });
        ota_report_host::SetCurrentTask(nullptr);
    });
    caller.join();
    RODAK_CHECK(ok);
    RODAK_CHECK(nested_ok);
    RODAK_CHECK_EQ(outer, pump.task());
    RODAK_CHECK_EQ(nested_target, pump.task());
    RODAK_CHECK_EQ(nested_internal, pump.task());
    ota_report_host::DestroyTask(psram);
}

RODAK_TEST("InternalWorkSlot waiter ignores unrelated and stale notifications while its request is pending") {
    InternalWorkSlot slot;
    TaskHandle_t target = ota_report_host::CreateTask("app_main", true);
    slot.Bind(target);
    TaskHandle_t waiter = ota_report_host::CreateTask("ota_download", false);
    // A stale count from earlier use must not end the wait early.
    xTaskNotifyGive(waiter);
    std::atomic<bool> returned{false};
    std::atomic<int> runs{0};
    bool ok = false;
    std::thread caller([&]() {
        ota_report_host::SetCurrentTask(waiter);
        ok = slot.RunWithInternalStack([&]() { runs.fetch_add(1); });
        returned.store(true);
        ota_report_host::SetCurrentTask(nullptr);
    });
    RODAK_CHECK(WaitFor([&]() { return ota_report_host::PendingNotifications(target) > 0; }));
    for (int i = 0; i < 5; ++i) {
        xTaskNotifyGive(waiter);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    RODAK_CHECK_FALSE(returned.load());
    RODAK_CHECK_EQ(runs.load(), 0);

    ota_report_host::SetCurrentTask(target);
    RODAK_CHECK(slot.Pump());
    RODAK_CHECK_FALSE(slot.Pump());
    ota_report_host::SetCurrentTask(nullptr);
    caller.join();
    RODAK_CHECK(ok);
    RODAK_CHECK(returned.load());
    RODAK_CHECK_EQ(runs.load(), 1);
    ota_report_host::DestroyTask(waiter);
    ota_report_host::DestroyTask(target);
}

RODAK_TEST("InternalWorkSlot serializes concurrent submitters without overwriting a pending slot") {
    InternalWorkSlot slot;
    TargetPump pump(slot);
    constexpr int kSubmitters = 3;
    constexpr int kRounds = 200;
    std::atomic<int> in_work{0};
    std::atomic<int> max_in_work{0};
    std::atomic<int> failures{0};
    std::vector<int> totals(kSubmitters, 0);
    std::vector<std::thread> threads;
    std::vector<TaskHandle_t> tasks;
    for (int i = 0; i < kSubmitters; ++i) {
        tasks.push_back(ota_report_host::CreateTask("submitter", i % 2 == 0));
    }
    for (int i = 0; i < kSubmitters; ++i) {
        threads.emplace_back([&, i]() {
            ota_report_host::SetCurrentTask(tasks[i]);
            for (int round = 0; round < kRounds; ++round) {
                int value = 0;
                const bool ok = slot.RunOnTargetTask([&]() {
                    const int now = in_work.fetch_add(1) + 1;
                    int seen = max_in_work.load();
                    while (now > seen && !max_in_work.compare_exchange_weak(seen, now)) {
                    }
                    if (xTaskGetCurrentTaskHandle() != pump.task()) failures.fetch_add(1);
                    value = round + 1;
                    in_work.fetch_sub(1);
                });
                // Each waiter must see its own result, never a later submitter's.
                if (!ok || value != round + 1) failures.fetch_add(1);
                totals[i] += value;
            }
            ota_report_host::SetCurrentTask(nullptr);
        });
    }
    for (auto& thread : threads) thread.join();
    RODAK_CHECK_EQ(failures.load(), 0);
    RODAK_CHECK_EQ(max_in_work.load(), 1);
    for (int i = 0; i < kSubmitters; ++i) {
        RODAK_CHECK_EQ(totals[i], kRounds * (kRounds + 1) / 2);
    }
    for (TaskHandle_t task : tasks) ota_report_host::DestroyTask(task);
}

RODAK_TEST("InternalWorkSlot target never touches a waiter that deletes itself right after return") {
    InternalWorkSlot slot;
    TargetPump pump(slot);
    for (int round = 0; round < 200; ++round) {
        bool ok = false;
        int value = 0;
        std::thread caller([&]() {
            TaskHandle_t self = ota_report_host::CreateTask("ota_report", true);
            ota_report_host::SetCurrentTask(self);
            ok = slot.RunOnTargetTask([&]() { value = round; });
            // Like vTaskDelete(nullptr): the TCB is gone the moment the waiter returns.
            ota_report_host::DestroyTask(self);
        });
        caller.join();
        RODAK_CHECK(ok);
        RODAK_CHECK_EQ(value, round);
    }
}

RODAK_TEST("InternalWorkSlot publishes completion and wakes the waiter in one locked step") {
    InternalWorkSlot slot;
    TaskHandle_t target = ota_report_host::CreateTask("app_main", true);
    slot.Bind(target);
    std::atomic<TaskHandle_t> waiter{nullptr};
    std::atomic<bool> waiter_gone{false};
    std::atomic<bool> early_wake_sent{false};
    std::atomic<bool> waiter_returned_inside_notify{false};
    // When Pump notifies the waiter, first wake it early, as an unrelated notification would.
    // Then give it time to observe completion and delete itself. The completion and the
    // notification must be under one lock, so the waiter cannot return before the notify.
    ota_report_host::SetNotifyHook([&](TaskHandle_t task) {
        if (task != waiter.load() || early_wake_sent.exchange(true)) return;
        ota_report_host::RawNotify(task);
        if (WaitFor([&]() { return waiter_gone.load(); }, 50)) {
            waiter_returned_inside_notify.store(true);
        }
    });
    bool ok = false;
    std::thread caller([&]() {
        TaskHandle_t self = ota_report_host::CreateTask("ota_report", true);
        waiter.store(self);
        ota_report_host::SetCurrentTask(self);
        ok = slot.RunOnTargetTask([]() {});
        ota_report_host::DestroyTask(self);
        waiter_gone.store(true);
    });
    RODAK_CHECK(WaitFor([&]() { return ota_report_host::PendingNotifications(target) > 0; }));
    ota_report_host::SetCurrentTask(target);
    RODAK_CHECK(slot.Pump());
    ota_report_host::SetCurrentTask(nullptr);
    caller.join();
    ota_report_host::SetNotifyHook(nullptr);
    RODAK_CHECK(ok);
    RODAK_CHECK(early_wake_sent.load());
    RODAK_CHECK_FALSE(waiter_returned_inside_notify.load());
    ota_report_host::DestroyTask(target);
}

RODAK_TEST("InternalWorkSlot rejects null work on every entry without posting it") {
    InternalWorkSlot slot;
    TaskHandle_t target = ota_report_host::CreateTask("app_main", true);
    slot.Bind(target);
    TaskHandle_t internal = ota_report_host::CreateTask("ota_report", true);
    TaskHandle_t psram = ota_report_host::CreateTask("ota_download", false);
    int context = 0;
    bool results[5] = {true, true, true, true, true};
    std::thread caller([&]() {
        ota_report_host::SetCurrentTask(internal);
        results[0] = slot.RunWithInternalStack(nullptr, &context);
        results[1] = slot.RunOnTargetTask(nullptr, &context);
        ota_report_host::SetCurrentTask(psram);
        results[2] = slot.RunWithInternalStack(nullptr, &context);
        results[3] = slot.RunOnTargetTask(nullptr, &context);
        ota_report_host::SetCurrentTask(target);
        results[4] = slot.RunOnTargetTask(nullptr, &context);
        ota_report_host::SetCurrentTask(nullptr);
    });
    caller.join();
    for (bool result : results) RODAK_CHECK_FALSE(result);
    RODAK_CHECK_EQ(ota_report_host::PendingNotifications(target), 0U);
    ota_report_host::SetCurrentTask(target);
    RODAK_CHECK_FALSE(slot.Pump());
    ota_report_host::SetCurrentTask(nullptr);
    ota_report_host::DestroyTask(psram);
    ota_report_host::DestroyTask(internal);
    ota_report_host::DestroyTask(target);
}

namespace {

std::atomic<int> g_plain_function_runs{0};
void CountPlainFunctionRun() { g_plain_function_runs.fetch_add(1); }

// Calls both single-argument entries with every empty callable form from `task`. The empty
// forms are nullptr, a null function pointer and an empty std::function (as lvalue, const
// lvalue and rvalue). Fills `results` and reports whether the caller came back by itself: an
// empty callable that was posted would park the caller in the slot's wait instead.
bool RunEmptyCallables(InternalWorkSlot& slot, TaskHandle_t task, std::vector<bool>& results) {
    std::atomic<bool> done{false};
    std::thread caller([&]() {
        ota_report_host::SetCurrentTask(task);
        void (*null_fn)() = nullptr;
        std::function<void()> empty;
        const std::function<void()> const_empty;
        results.push_back(slot.RunWithInternalStack(nullptr));
        results.push_back(slot.RunOnTargetTask(nullptr));
        results.push_back(slot.RunWithInternalStack(null_fn));
        results.push_back(slot.RunOnTargetTask(null_fn));
        results.push_back(slot.RunWithInternalStack(static_cast<void (*)()>(nullptr)));
        results.push_back(slot.RunOnTargetTask(static_cast<void (*)()>(nullptr)));
        results.push_back(slot.RunWithInternalStack(empty));
        results.push_back(slot.RunOnTargetTask(empty));
        results.push_back(slot.RunWithInternalStack(const_empty));
        results.push_back(slot.RunOnTargetTask(const_empty));
        results.push_back(slot.RunWithInternalStack(std::function<void()>()));
        results.push_back(slot.RunOnTargetTask(std::function<void()>()));
        ota_report_host::SetCurrentTask(nullptr);
        done.store(true);
    });
    const bool returned = WaitFor([&]() { return done.load(); });
    caller.join();
    return returned;
}

}  // namespace

RODAK_TEST("InternalWorkSlot single-argument entries reject empty callables without posting them") {
    constexpr size_t kForms = 12;
    for (const bool bound : {false, true}) {
        InternalWorkSlot slot;
        TaskHandle_t target = ota_report_host::CreateTask("app_main", true);
        if (bound) slot.Bind(target);
        TaskHandle_t internal = ota_report_host::CreateTask("ota_report", true);
        TaskHandle_t psram = ota_report_host::CreateTask("ota_download", false);
        std::vector<TaskHandle_t> callers{internal, psram};
        if (bound) callers.push_back(target);
        for (TaskHandle_t task : callers) {
            std::vector<bool> results;
            RODAK_CHECK(RunEmptyCallables(slot, task, results));
            RODAK_CHECK_EQ(results.size(), kForms);
            for (bool result : results) RODAK_CHECK_FALSE(result);
            RODAK_CHECK_EQ(ota_report_host::PendingNotifications(target), 0U);
            RODAK_CHECK_EQ(ota_report_host::PendingNotifications(task), 0U);
        }
        ota_report_host::SetCurrentTask(target);
        RODAK_CHECK_FALSE(slot.Pump());
        ota_report_host::SetCurrentTask(nullptr);
        RODAK_CHECK_EQ(slot.target(), bound ? target : nullptr);
        ota_report_host::DestroyTask(psram);
        ota_report_host::DestroyTask(internal);
        ota_report_host::DestroyTask(target);
    }
}

RODAK_TEST("InternalWorkSlot single-argument entries still run non-empty pointers and wrappers") {
    InternalWorkSlot slot;
    TargetPump pump(slot);
    TaskHandle_t internal = ota_report_host::CreateTask("ota_report", true);
    TaskHandle_t psram = ota_report_host::CreateTask("ota_download", false);
    std::vector<TaskHandle_t> ran_on;
    bool all_ok = true;
    g_plain_function_runs.store(0);
    std::thread caller([&]() {
        void (*fn)() = &CountPlainFunctionRun;
        const std::function<void()> wrapped = [&]() { ran_on.push_back(xTaskGetCurrentTaskHandle()); };
        for (TaskHandle_t task : {internal, psram}) {
            ota_report_host::SetCurrentTask(task);
            all_ok = slot.RunWithInternalStack(fn) && all_ok;
            all_ok = slot.RunOnTargetTask(fn) && all_ok;
            all_ok = slot.RunWithInternalStack(wrapped) && all_ok;
            all_ok = slot.RunOnTargetTask(wrapped) && all_ok;
            all_ok = slot.RunOnTargetTask(std::function<void()>(&CountPlainFunctionRun)) && all_ok;
        }
        ota_report_host::SetCurrentTask(nullptr);
    });
    caller.join();
    RODAK_CHECK(all_ok);
    RODAK_CHECK_EQ(g_plain_function_runs.load(), 6);
    RODAK_CHECK_EQ(ran_on.size(), 4U);
    if (ran_on.size() == 4U) {
        RODAK_CHECK_EQ(ran_on[0], internal);
        RODAK_CHECK_EQ(ran_on[1], pump.task());
        RODAK_CHECK_EQ(ran_on[2], pump.task());
        RODAK_CHECK_EQ(ran_on[3], pump.task());
    }
    ota_report_host::DestroyTask(psram);
    ota_report_host::DestroyTask(internal);
}

namespace {

std::atomic<int> g_reversed_wrapper_runs{0};

// Declares only the reversed comparison, so `work == nullptr` compiles solely through the C++20
// rewrite to `nullptr == work`. Empty when it has no counter.
struct ReversedNullWrapper {
    std::atomic<int>* counter = nullptr;
    void operator()() const {
        g_reversed_wrapper_runs.fetch_add(1);
        if (counter != nullptr) counter->fetch_add(1);
    }
    friend bool operator==(std::nullptr_t, const ReversedNullWrapper& wrapper) {
        return wrapper.counter == nullptr;
    }
};
static_assert(requires(const ReversedNullWrapper& wrapper) {
    static_cast<bool>(wrapper == nullptr);
});

struct EmptyWrapperCall {
    std::vector<bool> results;
    uint32_t target_notifications = 0;
    uint32_t caller_notifications = 0;
    bool returned = false;
};

// Calls both single-argument entries from `task` with an empty ReversedNullWrapper as lvalue,
// const lvalue and rvalue. A regression that posts one would park the caller in the slot's
// wait with no pump running, so after a bounded wait the posted requests are pumped here as the
// target until the caller comes back, and the join never waits on a blocked thread.
EmptyWrapperCall CallWithEmptyWrapper(InternalWorkSlot& slot, TaskHandle_t target,
                                      TaskHandle_t task) {
    EmptyWrapperCall call;
    std::atomic<bool> done{false};
    std::thread caller([&]() {
        ota_report_host::SetCurrentTask(task);
        ReversedNullWrapper empty;
        const ReversedNullWrapper const_empty;
        call.results.push_back(slot.RunWithInternalStack(empty));
        call.results.push_back(slot.RunOnTargetTask(empty));
        call.results.push_back(slot.RunWithInternalStack(const_empty));
        call.results.push_back(slot.RunOnTargetTask(const_empty));
        call.results.push_back(slot.RunWithInternalStack(ReversedNullWrapper{}));
        call.results.push_back(slot.RunOnTargetTask(ReversedNullWrapper{}));
        ota_report_host::SetCurrentTask(nullptr);
        done.store(true);
    });
    call.returned = WaitFor([&]() { return done.load(); }, 500);
    call.target_notifications = ota_report_host::PendingNotifications(target);
    call.caller_notifications = ota_report_host::PendingNotifications(task);
    if (!call.returned) {
        ota_report_host::SetCurrentTask(target);
        const bool drained = WaitFor([&]() {
            while (slot.Pump()) {
            }
            return done.load();
        });
        ota_report_host::SetCurrentTask(nullptr);
        if (!drained) {
            std::fprintf(stderr, "empty wrapper caller stayed blocked after draining the slot\n");
            std::abort();
        }
    }
    caller.join();
    return call;
}

}  // namespace

RODAK_TEST("InternalWorkSlot single-argument entries reject a reversed-comparison empty wrapper") {
    constexpr size_t kCalls = 6;
    // Every identity is exercised and cleaned up before any check can throw, so one regression
    // still reaches the bound hand-over cases and leaves no task behind.
    int blocked = 0;
    int accepted = 0;
    int missing = 0;
    int runs = 0;
    uint32_t notifications = 0;
    int pumped_after = 0;
    int wrong_target = 0;
    for (const bool bound : {false, true}) {
        InternalWorkSlot slot;
        TaskHandle_t target = ota_report_host::CreateTask("app_main", true);
        if (bound) slot.Bind(target);
        TaskHandle_t internal = ota_report_host::CreateTask("ota_report", true);
        TaskHandle_t psram = ota_report_host::CreateTask("ota_download", false);
        std::vector<TaskHandle_t> callers{internal, psram};
        if (bound) callers.push_back(target);
        for (TaskHandle_t task : callers) {
            g_reversed_wrapper_runs.store(0);
            const EmptyWrapperCall call = CallWithEmptyWrapper(slot, target, task);
            if (!call.returned) ++blocked;
            if (call.results.size() != kCalls) ++missing;
            for (bool result : call.results) {
                if (result) ++accepted;
            }
            runs += g_reversed_wrapper_runs.load();
            notifications += call.target_notifications + call.caller_notifications;
        }
        ota_report_host::SetCurrentTask(target);
        if (slot.Pump()) ++pumped_after;
        ota_report_host::SetCurrentTask(nullptr);
        if (slot.target() != (bound ? target : nullptr)) ++wrong_target;
        ota_report_host::DestroyTask(psram);
        ota_report_host::DestroyTask(internal);
        ota_report_host::DestroyTask(target);
    }
    RODAK_CHECK_EQ(blocked, 0);
    RODAK_CHECK_EQ(missing, 0);
    RODAK_CHECK_EQ(accepted, 0);
    RODAK_CHECK_EQ(runs, 0);
    RODAK_CHECK_EQ(notifications, 0U);
    RODAK_CHECK_EQ(pumped_after, 0);
    RODAK_CHECK_EQ(wrong_target, 0);
}

RODAK_TEST("InternalWorkSlot single-argument entries still run a non-empty reversed-comparison wrapper") {
    InternalWorkSlot slot;
    TargetPump pump(slot);
    TaskHandle_t internal = ota_report_host::CreateTask("ota_report", true);
    TaskHandle_t psram = ota_report_host::CreateTask("ota_download", false);
    std::atomic<int> runs{0};
    bool all_ok = true;
    g_reversed_wrapper_runs.store(0);
    std::thread caller([&]() {
        const ReversedNullWrapper wrapper{&runs};
        for (TaskHandle_t task : {internal, psram}) {
            ota_report_host::SetCurrentTask(task);
            all_ok = slot.RunWithInternalStack(wrapper) && all_ok;
            all_ok = slot.RunOnTargetTask(wrapper) && all_ok;
            all_ok = slot.RunWithInternalStack(ReversedNullWrapper{&runs}) && all_ok;
            all_ok = slot.RunOnTargetTask(ReversedNullWrapper{&runs}) && all_ok;
        }
        ota_report_host::SetCurrentTask(nullptr);
    });
    caller.join();
    RODAK_CHECK(all_ok);
    RODAK_CHECK_EQ(runs.load(), 8);
    RODAK_CHECK_EQ(g_reversed_wrapper_runs.load(), 8);
    ota_report_host::DestroyTask(psram);
    ota_report_host::DestroyTask(internal);
}

namespace {

// Only an explicit conversion turns a scoped enum into bool, so an emptiness check that relies
// on the contextual conversion of `if (work == nullptr)` fails to instantiate for this result.
enum class NullState { kPresent = 0, kEmpty = 1 };
static_assert(!std::is_constructible_v<bool, NullState>);

std::atomic<int> g_scoped_enum_runs{0};
std::atomic<int> g_scoped_enum_comparisons{0};

// Its `== nullptr` yields NullState instead of bool. Empty when it has no counter.
struct ScopedEnumNullWrapper {
    std::atomic<int>* counter = nullptr;
    std::vector<TaskHandle_t>* ran_on = nullptr;
    void operator()() const {
        g_scoped_enum_runs.fetch_add(1);
        if (counter != nullptr) counter->fetch_add(1);
        if (ran_on != nullptr) ran_on->push_back(xTaskGetCurrentTaskHandle());
    }
    NullState operator==(std::nullptr_t) const {
        g_scoped_enum_comparisons.fetch_add(1);
        return counter == nullptr ? NullState::kEmpty : NullState::kPresent;
    }
};
static_assert(requires(const ScopedEnumNullWrapper& wrapper) {
    static_cast<bool>(wrapper == nullptr);
});

enum class SlotEntry { kRunWithInternalStack, kRunOnTargetTask };

template <typename Callable>
bool CallSingleArgumentEntry(InternalWorkSlot& slot, SlotEntry entry, Callable&& work) {
    return entry == SlotEntry::kRunWithInternalStack
               ? slot.RunWithInternalStack(std::forward<Callable>(work))
               : slot.RunOnTargetTask(std::forward<Callable>(work));
}

// Calls one single-argument entry from `task` with an empty ScopedEnumNullWrapper as lvalue,
// const lvalue and rvalue. As in CallWithEmptyWrapper, a wrongly posted request is pumped here
// as the target after a bounded wait, so a regression fails without blocking the join.
EmptyWrapperCall CallEntryWithScopedEnumEmpty(InternalWorkSlot& slot, SlotEntry entry,
                                              TaskHandle_t target, TaskHandle_t task) {
    EmptyWrapperCall call;
    std::atomic<bool> done{false};
    std::thread caller([&]() {
        ota_report_host::SetCurrentTask(task);
        ScopedEnumNullWrapper empty;
        const ScopedEnumNullWrapper const_empty;
        call.results.push_back(CallSingleArgumentEntry(slot, entry, empty));
        call.results.push_back(CallSingleArgumentEntry(slot, entry, const_empty));
        call.results.push_back(CallSingleArgumentEntry(slot, entry, ScopedEnumNullWrapper{}));
        ota_report_host::SetCurrentTask(nullptr);
        done.store(true);
    });
    call.returned = WaitFor([&]() { return done.load(); }, 500);
    call.target_notifications = ota_report_host::PendingNotifications(target);
    call.caller_notifications = ota_report_host::PendingNotifications(task);
    if (!call.returned) {
        ota_report_host::SetCurrentTask(target);
        const bool drained = WaitFor([&]() {
            while (slot.Pump()) {
            }
            return done.load();
        });
        ota_report_host::SetCurrentTask(nullptr);
        if (!drained) {
            std::fprintf(stderr, "scoped-enum empty caller stayed blocked after draining the slot\n");
            std::abort();
        }
    }
    caller.join();
    return call;
}

void CheckScopedEnumEmptyRejected(SlotEntry entry) {
    constexpr size_t kCalls = 3;
    // Every identity is exercised and cleaned up before any check can throw.
    int callers_run = 0;
    int blocked = 0;
    int accepted = 0;
    int missing = 0;
    int runs = 0;
    int comparisons = 0;
    uint32_t notifications = 0;
    int pumped_after = 0;
    int wrong_target = 0;
    for (const bool bound : {false, true}) {
        InternalWorkSlot slot;
        TaskHandle_t target = ota_report_host::CreateTask("app_main", true);
        if (bound) slot.Bind(target);
        TaskHandle_t internal = ota_report_host::CreateTask("ota_report", true);
        TaskHandle_t psram = ota_report_host::CreateTask("ota_download", false);
        std::vector<TaskHandle_t> callers{internal, psram};
        if (bound) callers.push_back(target);
        for (TaskHandle_t task : callers) {
            g_scoped_enum_runs.store(0);
            g_scoped_enum_comparisons.store(0);
            const EmptyWrapperCall call = CallEntryWithScopedEnumEmpty(slot, entry, target, task);
            ++callers_run;
            if (!call.returned) ++blocked;
            if (call.results.size() != kCalls) ++missing;
            for (bool result : call.results) {
                if (result) ++accepted;
            }
            runs += g_scoped_enum_runs.load();
            comparisons += g_scoped_enum_comparisons.load();
            notifications += call.target_notifications + call.caller_notifications;
        }
        ota_report_host::SetCurrentTask(target);
        if (slot.Pump()) ++pumped_after;
        ota_report_host::SetCurrentTask(nullptr);
        if (slot.target() != (bound ? target : nullptr)) ++wrong_target;
        ota_report_host::DestroyTask(psram);
        ota_report_host::DestroyTask(internal);
        ota_report_host::DestroyTask(target);
    }
    RODAK_CHECK_EQ(callers_run, 5);
    RODAK_CHECK_EQ(blocked, 0);
    RODAK_CHECK_EQ(missing, 0);
    RODAK_CHECK_EQ(accepted, 0);
    RODAK_CHECK_EQ(runs, 0);
    // One evaluated comparison per call shows that the emptiness check is what refused it.
    RODAK_CHECK_EQ(comparisons, static_cast<int>(5 * kCalls));
    RODAK_CHECK_EQ(notifications, 0U);
    RODAK_CHECK_EQ(pumped_after, 0);
    RODAK_CHECK_EQ(wrong_target, 0);
}

void CheckScopedEnumPresentRuns(SlotEntry entry) {
    InternalWorkSlot slot;
    TargetPump pump(slot);
    TaskHandle_t internal = ota_report_host::CreateTask("ota_report", true);
    TaskHandle_t psram = ota_report_host::CreateTask("ota_download", false);
    std::atomic<int> runs{0};
    std::vector<TaskHandle_t> ran_on;
    bool all_ok = true;
    g_scoped_enum_runs.store(0);
    g_scoped_enum_comparisons.store(0);
    std::thread caller([&]() {
        ScopedEnumNullWrapper wrapper{&runs, &ran_on};
        const ScopedEnumNullWrapper const_wrapper{&runs, &ran_on};
        for (TaskHandle_t task : {internal, psram}) {
            ota_report_host::SetCurrentTask(task);
            all_ok = CallSingleArgumentEntry(slot, entry, wrapper) && all_ok;
            all_ok = CallSingleArgumentEntry(slot, entry, const_wrapper) && all_ok;
            all_ok = CallSingleArgumentEntry(slot, entry, ScopedEnumNullWrapper{&runs, &ran_on}) &&
                     all_ok;
        }
        ota_report_host::SetCurrentTask(nullptr);
    });
    caller.join();
    const TaskHandle_t internal_runner =
        entry == SlotEntry::kRunWithInternalStack ? internal : pump.task();
    const std::vector<TaskHandle_t> expected_ran_on{internal_runner, internal_runner,
                                                    internal_runner, pump.task(),
                                                    pump.task(),     pump.task()};
    const bool ran_where_expected = ran_on == expected_ran_on;
    ota_report_host::DestroyTask(psram);
    ota_report_host::DestroyTask(internal);
    RODAK_CHECK(all_ok);
    RODAK_CHECK_EQ(runs.load(), 6);
    RODAK_CHECK_EQ(g_scoped_enum_runs.load(), 6);
    RODAK_CHECK_EQ(g_scoped_enum_comparisons.load(), 6);
    RODAK_CHECK_EQ(ran_on.size(), 6U);
    RODAK_CHECK(ran_where_expected);
}

}  // namespace

RODAK_TEST("InternalWorkSlot RunWithInternalStack rejects a scoped-enum empty wrapper") {
    CheckScopedEnumEmptyRejected(SlotEntry::kRunWithInternalStack);
}

RODAK_TEST("InternalWorkSlot RunOnTargetTask rejects a scoped-enum empty wrapper") {
    CheckScopedEnumEmptyRejected(SlotEntry::kRunOnTargetTask);
}

RODAK_TEST("InternalWorkSlot RunWithInternalStack runs a non-empty scoped-enum wrapper") {
    CheckScopedEnumPresentRuns(SlotEntry::kRunWithInternalStack);
}

RODAK_TEST("InternalWorkSlot RunOnTargetTask runs a non-empty scoped-enum wrapper") {
    CheckScopedEnumPresentRuns(SlotEntry::kRunOnTargetTask);
}

RODAK_TEST("InternalWorkSlot waiter ignores unrelated notifications while its work is running") {
    InternalWorkSlot slot;
    TaskHandle_t target = ota_report_host::CreateTask("app_main", true);
    slot.Bind(target);
    TaskHandle_t waiter = ota_report_host::CreateTask("ota_report", true);
    std::atomic<bool> returned{false};
    bool returned_while_running = true;
    bool ok = false;
    std::thread caller([&]() {
        ota_report_host::SetCurrentTask(waiter);
        ok = slot.RunOnTargetTask([&]() {
            // The request is claimed and the waiter is still registered: this is the Running
            // state. Unrelated wake-ups here must not end the wait.
            for (int i = 0; i < 5; ++i) {
                ota_report_host::RawNotify(waiter);
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            returned_while_running = returned.load();
        });
        returned.store(true);
        ota_report_host::SetCurrentTask(nullptr);
    });
    RODAK_CHECK(WaitFor([&]() { return ota_report_host::PendingNotifications(target) > 0; }));
    ota_report_host::SetCurrentTask(target);
    RODAK_CHECK(slot.Pump());
    RODAK_CHECK_FALSE(slot.Pump());
    ota_report_host::SetCurrentTask(nullptr);
    caller.join();
    RODAK_CHECK(ok);
    RODAK_CHECK_FALSE(returned_while_running);
    RODAK_CHECK(returned.load());
    ota_report_host::DestroyTask(waiter);
    ota_report_host::DestroyTask(target);
}

RODAK_TEST("InternalWorkSlot keeps a second submitter out until the first sees completion") {
    InternalWorkSlot slot;
    TaskHandle_t target = ota_report_host::CreateTask("app_main", true);
    slot.Bind(target);
    TaskHandle_t first_task = ota_report_host::CreateTask("ota_download", false);
    TaskHandle_t second_task = ota_report_host::CreateTask("ota_report", true);
    std::atomic<int> first_runs{0};
    std::atomic<int> second_runs{0};
    std::atomic<bool> first_returned{false};
    std::atomic<bool> second_returned{false};
    bool first_ok = false;
    bool second_ok = false;
    std::thread first([&]() {
        ota_report_host::SetCurrentTask(first_task);
        first_ok = slot.RunWithInternalStack([&]() { first_runs.fetch_add(1); });
        first_returned.store(true);
        ota_report_host::SetCurrentTask(nullptr);
    });
    RODAK_CHECK(WaitFor([&]() { return ota_report_host::PendingNotifications(target) > 0; }));
    std::thread second([&]() {
        ota_report_host::SetCurrentTask(second_task);
        second_ok = slot.RunOnTargetTask([&]() { second_runs.fetch_add(1); });
        second_returned.store(true);
        ota_report_host::SetCurrentTask(nullptr);
    });
    // Give the second submitter time to overwrite the pending request if it could.
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    RODAK_CHECK_EQ(ota_report_host::PendingNotifications(target), 1U);

    ota_report_host::SetCurrentTask(target);
    RODAK_CHECK(slot.Pump());
    ota_report_host::SetCurrentTask(nullptr);
    first.join();
    RODAK_CHECK(first_ok);
    RODAK_CHECK_EQ(first_runs.load(), 1);
    RODAK_CHECK_EQ(second_runs.load(), 0);
    RODAK_CHECK_FALSE(second_returned.load());

    RODAK_CHECK(WaitFor([&]() { return ota_report_host::PendingNotifications(target) > 1; }));
    ota_report_host::SetCurrentTask(target);
    RODAK_CHECK(slot.Pump());
    RODAK_CHECK_FALSE(slot.Pump());
    ota_report_host::SetCurrentTask(nullptr);
    second.join();
    RODAK_CHECK(second_ok);
    RODAK_CHECK_EQ(first_runs.load(), 1);
    RODAK_CHECK_EQ(second_runs.load(), 1);
    ota_report_host::DestroyTask(second_task);
    ota_report_host::DestroyTask(first_task);
    ota_report_host::DestroyTask(target);
}

RODAK_TEST("RemainingWaitTicks never underflows when a preemption crosses the deadline") {
    using rodakos::RemainingWaitTicks;
    RODAK_CHECK_EQ(RemainingWaitTicks(100, 100, 1000), 1000U);
    RODAK_CHECK_EQ(RemainingWaitTicks(100, 600, 1000), 500U);
    RODAK_CHECK_EQ(RemainingWaitTicks(100, 1099, 1000), 1U);
    RODAK_CHECK_EQ(RemainingWaitTicks(100, 1100, 1000), 0U);
    // The old loop re-read the tick count after its bound check; one tick past the period
    // made `period - elapsed` wrap to about 2^32 ticks.
    RODAK_CHECK_EQ(RemainingWaitTicks(100, 1101, 1000), 0U);
    RODAK_CHECK_EQ(RemainingWaitTicks(100, 5000, 1000), 0U);
    const TickType_t near_wrap = static_cast<TickType_t>(0) - 10;
    RODAK_CHECK_EQ(RemainingWaitTicks(near_wrap, near_wrap + 4, 1000), 996U);
    RODAK_CHECK_EQ(RemainingWaitTicks(near_wrap, 990, 1000), 0U);
    RODAK_CHECK_EQ(RemainingWaitTicks(near_wrap, 991, 1000), 0U);
}
