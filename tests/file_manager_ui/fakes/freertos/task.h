#pragma once
// FreeRTOS task model for the shared SD card probe slot (main/apps/sd_probe_slot.h). The System
// suite includes this file too, so both apps are checked against the same model.
#include "freertos/FreeRTOS.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csetjmp>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

using TaskFunction_t = void (*)(void*);

// The production sdkconfig is dual-core; the probe slot picks the LVGL core from it.
#ifndef CONFIG_SOC_CPU_CORES_NUM
#define CONFIG_SOC_CPU_CORES_NUM 2
#endif
#ifndef tskNO_AFFINITY
#define tskNO_AFFINITY (static_cast<BaseType_t>(0x7fffffff))
#endif

namespace sd_probe_test {
// The test thread is the LVGL task, which production pins to CPU1.
constexpr BaseType_t kLvglCore = 1;
constexpr BaseType_t kUnpinnedTaskCore = 0;

[[noreturn]] inline void TaskFault(const char* message) {
    std::fprintf(stderr, "FreeRTOS host fake: %s\n", message);
    std::abort();
}

// IDF's portMUX_TYPE is a spinlock whose unlocked owner is SPINLOCK_FREE, not zero, so a zeroed one
// is not usable. Its holder runs with interrupts masked: it must not nest the same lock, block,
// create or delete a task, or touch the card. The model faults on each of those.
constexpr uint32_t kSpinlockFree = 0xB33FFFFF;
inline std::atomic<uint32_t> next_spin_owner{1};
inline thread_local uint32_t spin_owner = next_spin_owner.fetch_add(1);
inline thread_local unsigned critical_depth = 0;
// LVGL-side entries that found the lock held by a worker.
inline std::atomic<unsigned> critical_contended{0};
// While set, the next critical section a task enters stays held until ReleaseTaskCritical().
inline std::atomic<bool> hold_task_critical{false};
inline std::atomic<bool> task_critical_held{false};
inline std::atomic<bool> task_critical_release{false};

inline void NotInCritical(const char* what) {
    if (critical_depth != 0) TaskFault(what);
}
}  // namespace sd_probe_test

struct portMUX_TYPE {
    std::atomic<uint32_t> owner;
    uint32_t count;
};

inline void portMUX_INITIALIZE(portMUX_TYPE* mux) {
    mux->owner.store(sd_probe_test::kSpinlockFree);
    mux->count = 0;
}

namespace sd_probe_test {
inline thread_local uintptr_t current_task_for_critical = 0;
// Bounded, so a lock never released fails the case instead of hanging the suite.
template <typename Predicate>
bool SpinFor(Predicate predicate) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!predicate()) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::yield();
    }
    return true;
}
}  // namespace sd_probe_test

inline void portENTER_CRITICAL(portMUX_TYPE* mux) {
    using namespace sd_probe_test;
    const uint32_t seen = mux->owner.load();
    if (seen == 0) TaskFault("critical section on a spinlock that was never initialised");
    if (seen == spin_owner) TaskFault("nested critical section on the same spinlock");
    bool contended = false;
    const bool acquired = SpinFor([&] {
        uint32_t expected = kSpinlockFree;
        if (mux->owner.compare_exchange_weak(expected, spin_owner, std::memory_order_acquire)) return true;
        contended = true;
        return false;
    });
    if (!acquired) TaskFault("critical section held for too long");
    if (contended && current_task_for_critical == 0) critical_contended.fetch_add(1);
    ++critical_depth;
    if (current_task_for_critical != 0 && hold_task_critical.exchange(false)) {
        task_critical_held = true;
        if (!SpinFor([] { return task_critical_release.load(); })) TaskFault("held critical section never released");
        task_critical_release = false;
        task_critical_held = false;
    }
}

inline void portEXIT_CRITICAL(portMUX_TYPE* mux) {
    using namespace sd_probe_test;
    if (critical_depth == 0 || mux->owner.load() != spin_owner) TaskFault("exit of a critical section not held");
    --critical_depth;
    mux->owner.store(kSpinlockFree, std::memory_order_release);
}

namespace sd_probe_test {
inline void ReleaseTaskCritical() { task_critical_release = true; }

struct PendingTask {
    std::string name;
    TaskFunction_t callback = nullptr;
    void* arg = nullptr;
    uintptr_t id = 0;
    BaseType_t core = kUnpinnedTaskCore;
};
// A created task's stack stays allocated until it is reclaimed: by an external vTaskDelete of a
// task suspended off-core, which IDF frees before returning, or for a self-deleted task only when
// Idle runs later (RunIdle). A host thread that has ended, or a task body that has returned into
// vTaskSuspend, does not count as reclaimed.
enum class TaskStage { kCreated, kRunning, kParked, kSelfDeleted };
struct TaskRecord {
    std::string name;
    TaskStage stage = TaskStage::kCreated;
    BaseType_t core = kUnpinnedTaskCore;
    uint32_t stack_bytes = 0;
    // IDF switches a suspending task out in two steps (portasm.S _frxt_dispatch). First
    // vTaskSwitchContext, still on the old SP, updates pxCurrentTCBs and drops the kernel lock:
    // |tcb_current| clears and other cores read eSuspended. Only then does the hardware SP move
    // to the next task: |sp_live| clears. Freeing the stack between the two corrupts it.
    bool tcb_current = false;
    bool sp_live = false;
};
inline std::mutex task_mutex;
inline std::deque<PendingTask> tasks;
inline std::map<std::string, unsigned, std::less<>> task_creates;
inline std::map<uintptr_t, TaskRecord> task_records;
inline std::map<std::string, unsigned, std::less<>> max_live_stacks;
inline uintptr_t next_task_id = 1;
inline std::atomic<bool> task_create_ok{true};
// A probe worker outranks the LVGL task on its core, so on the device it runs, and may finish and
// park, before xTaskCreatePinnedToCore returns. Cleared, created tasks wait for RunTask/StartTask.
inline std::atomic<bool> run_at_create{true};
// While set, a task that suspends itself stays current on its core until SwitchParkedTcbs().
inline std::atomic<bool> hold_parked_on_core{false};
// While set, a task entering vTaskSuspend stops just before it suspends, still running.
inline std::atomic<bool> hold_before_suspend{false};
inline std::atomic<unsigned> held_before_suspend{0};
inline std::condition_variable suspend_cv;
inline thread_local std::jmp_buf* task_exit = nullptr;
inline thread_local uintptr_t current_task = 0;
// The core the calling thread executes on. A task body runs on its own core.
inline thread_local BaseType_t current_core = kLvglCore;

inline unsigned LiveStacksLocked(std::string_view name) {
    unsigned live = 0;
    for (const auto& [id, record] : task_records) live += record.name == name ? 1U : 0U;
    return live;
}

// Code executing on |core| means that core finished switching away from any task whose TCB the
// scheduler already replaced there, so that task's old SP is gone.
inline void NoteExecutingLocked(BaseType_t core) {
    for (auto& [id, record] : task_records) {
        if (record.stage == TaskStage::kParked && record.core == core && !record.tcb_current) {
            record.sp_live = false;
        }
    }
}

// Runs the calling thread as code on |core| for its lifetime, e.g. an LVGL reaper on the other core.
class ScopedCore {
public:
    explicit ScopedCore(BaseType_t core) : previous_(current_core) { current_core = core; }
    ~ScopedCore() { current_core = previous_; }
    ScopedCore(const ScopedCore&) = delete;
    ScopedCore& operator=(const ScopedCore&) = delete;

private:
    BaseType_t previous_;
};

// FreeRTOS never unwinds the stack of a task that deletes or parks itself. Leaving through longjmp
// keeps that property, so an object left alive in the task function leaks here as on the device.
inline void RunTaskBody(const PendingTask& task) {
    const BaseType_t caller_core = current_core;
    std::jmp_buf* const caller_exit = task_exit;
    const uintptr_t caller_task = current_task;
    current_core = task.core;
    {
        std::lock_guard<std::mutex> lock(task_mutex);
        NoteExecutingLocked(task.core);
        task_records.at(task.id).stage = TaskStage::kRunning;
    }
    std::jmp_buf exit_point;
    if (setjmp(exit_point) == 0) {
        task_exit = &exit_point;
        current_task = task.id;
        current_task_for_critical = task.id;
        task.callback(task.arg);
        TaskFault("a task function returned");
    }
    task_exit = caller_exit;
    current_task = caller_task;
    current_task_for_critical = caller_task;
    current_core = caller_core;
}

inline bool TakeTask(std::string_view name, PendingTask& task) {
    std::lock_guard<std::mutex> lock(task_mutex);
    for (auto it = tasks.begin(); it != tasks.end(); ++it) {
        if (name.empty() || it->name == name) {
            task = std::move(*it);
            tasks.erase(it);
            return true;
        }
    }
    return false;
}

// Runs pending tasks on the calling thread, oldest first; an empty name runs every task.
inline void RunTask(std::string_view name = {}) {
    PendingTask task;
    while (TakeTask(name, task)) RunTaskBody(task);
}

// Runs the oldest pending task with this name on its own thread, as FreeRTOS would.
inline std::thread StartTask(std::string_view name) {
    PendingTask task;
    if (!TakeTask(name, task)) return {};
    return std::thread([task] { RunTaskBody(task); });
}

// Idle's deferred cleanup of self-deleted tasks.
inline void RunIdle() {
    std::lock_guard<std::mutex> lock(task_mutex);
    std::erase_if(task_records, [](const auto& entry) {
        return entry.second.stage == TaskStage::kSelfDeleted;
    });
}

// The scheduler replaces the parked tasks' TCBs, so every core now reads eSuspended. Their old SPs
// stay live until their own core executes other code (NoteExecutingLocked).
inline void SwitchParkedTcbs() {
    std::lock_guard<std::mutex> lock(task_mutex);
    hold_parked_on_core = false;
    for (auto& [id, record] : task_records) record.tcb_current = false;
}

// Lets tasks held by |hold_before_suspend| suspend.
inline void ReleaseSuspend() {
    {
        std::lock_guard<std::mutex> lock(task_mutex);
        hold_before_suspend = false;
    }
    suspend_cv.notify_all();
}

inline bool ParkedSpLive(std::string_view name) {
    std::lock_guard<std::mutex> lock(task_mutex);
    for (const auto& [id, record] : task_records) {
        if (record.name == name && record.stage == TaskStage::kParked && record.sp_live) return true;
    }
    return false;
}

inline TaskHandle_t ParkedTask(std::string_view name) {
    std::lock_guard<std::mutex> lock(task_mutex);
    for (const auto& [id, record] : task_records) {
        if (record.name == name && record.stage == TaskStage::kParked) {
            return reinterpret_cast<TaskHandle_t>(id);
        }
    }
    return nullptr;
}

// The core of the newest live task with this name; -1 when none is live.
inline BaseType_t TaskCore(std::string_view name) {
    std::lock_guard<std::mutex> lock(task_mutex);
    BaseType_t core = -1;
    for (const auto& [id, record] : task_records) {
        if (record.name == name) core = record.core;
    }
    return core;
}

inline uint32_t TaskStackBytes(std::string_view name) {
    std::lock_guard<std::mutex> lock(task_mutex);
    uint32_t bytes = 0;
    for (const auto& [id, record] : task_records) {
        if (record.name == name) bytes = record.stack_bytes;
    }
    return bytes;
}

inline unsigned LiveStacks(std::string_view name) {
    std::lock_guard<std::mutex> lock(task_mutex);
    return LiveStacksLocked(name);
}

inline unsigned MaxLiveStacks(std::string_view name) {
    std::lock_guard<std::mutex> lock(task_mutex);
    const auto it = max_live_stacks.find(name);
    return it == max_live_stacks.end() ? 0U : it->second;
}

inline unsigned TaskCreates(std::string_view name) {
    std::lock_guard<std::mutex> lock(task_mutex);
    const auto it = task_creates.find(name);
    return it == task_creates.end() ? 0U : it->second;
}

inline size_t PendingTasks() {
    std::lock_guard<std::mutex> lock(task_mutex);
    return tasks.size();
}

// Per-case knobs back to their defaults; live tasks stay, so a case that leaks one is caught.
inline void ResetTaskCounts() {
    RunIdle();
    SwitchParkedTcbs();
    std::lock_guard<std::mutex> lock(task_mutex);
    task_creates.clear();
    max_live_stacks.clear();
    task_create_ok = true;
    run_at_create = true;
    hold_before_suspend = false;
    held_before_suspend = 0;
    critical_contended = 0;
    hold_task_critical = false;
    task_critical_release = false;
}

// Bounded, so an interleaving that never arrives fails its check instead of hanging the suite.
template <typename Predicate>
bool WaitFor(Predicate predicate) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!predicate()) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

// A card whose operations can be held open, counting how many run at once.
class ProbeGate {
public:
    void Enter() {
        NotInCritical("card I/O inside a critical section");
        std::unique_lock<std::mutex> lock(mutex_);
        ++entered_;
        ++active_;
        max_active_ = std::max(max_active_, active_);
        cv_.notify_all();
        cv_.wait(lock, [&] { return !blocked_ || releases_ > 0; });
        if (blocked_) --releases_;
        --active_;
    }
    void Block() {
        std::lock_guard<std::mutex> lock(mutex_);
        blocked_ = true;
        releases_ = 0;
    }
    void Release(unsigned count) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            releases_ += count;
        }
        cv_.notify_all();
    }
    void Unblock() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            blocked_ = false;
        }
        cv_.notify_all();
    }
    bool WaitEntered(unsigned count) {
        std::unique_lock<std::mutex> lock(mutex_);
        return cv_.wait_for(lock, std::chrono::seconds(5), [&] { return entered_ >= count; });
    }
    unsigned entered() {
        std::lock_guard<std::mutex> lock(mutex_);
        return entered_;
    }
    unsigned max_active() {
        std::lock_guard<std::mutex> lock(mutex_);
        return max_active_;
    }

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    bool blocked_ = false;
    unsigned releases_ = 0;
    unsigned entered_ = 0;
    unsigned active_ = 0;
    unsigned max_active_ = 0;
};

// Joins a worker thread even when a check throws, after freeing a card operation still held.
struct Worker {
    ProbeGate& gate;
    std::thread thread;
    ~Worker() { Join(); }
    void Join() {
        gate.Unblock();
        ReleaseSuspend();
        if (thread.joinable()) thread.join();
    }
};
}  // namespace sd_probe_test

enum eTaskState { eRunning = 0, eReady, eBlocked, eSuspended, eDeleted, eInvalid };

inline BaseType_t xTaskCreatePinnedToCore(TaskFunction_t callback, const char* name, uint32_t stack,
                                          void* arg, uint32_t, TaskHandle_t* created,
                                          BaseType_t core) {
    using namespace sd_probe_test;
    NotInCritical("task creation inside a critical section");
    if (!task_create_ok.load()) return pdFAIL;
    const BaseType_t runs_on = core == tskNO_AFFINITY ? kUnpinnedTaskCore : core;
    PendingTask task;
    {
        std::lock_guard<std::mutex> lock(task_mutex);
        const uintptr_t id = next_task_id++;
        ++task_creates[name];
        task_records[id] = {name, TaskStage::kCreated, runs_on, stack, false, false};
        auto& peak = max_live_stacks[name];
        peak = std::max(peak, LiveStacksLocked(name));
        task = {name, callback, arg, id, runs_on};
        // IDF writes the handle before the new task can be scheduled (tasks.c:1224).
        if (created != nullptr) *created = reinterpret_cast<TaskHandle_t>(id);
        if (!run_at_create.load()) tasks.push_back(task);
    }
    if (run_at_create.load()) RunTaskBody(task);
    return pdPASS;
}
inline BaseType_t xTaskCreate(TaskFunction_t callback, const char* name, uint32_t stack, void* arg,
                              uint32_t priority, TaskHandle_t* created) {
    return xTaskCreatePinnedToCore(callback, name, stack, arg, priority, created, tskNO_AFFINITY);
}
inline BaseType_t xPortGetCoreID() {
    std::lock_guard<std::mutex> lock(sd_probe_test::task_mutex);
    sd_probe_test::NoteExecutingLocked(sd_probe_test::current_core);
    return sd_probe_test::current_core;
}
inline void vTaskDelete(TaskHandle_t task) {
    using namespace sd_probe_test;
    NotInCritical("task delete inside a critical section");
    if (task == nullptr) {
        if (task_exit == nullptr) TaskFault("self-delete outside a task");
        {
            std::lock_guard<std::mutex> lock(task_mutex);
            task_records.at(current_task).stage = TaskStage::kSelfDeleted;
        }
        std::longjmp(*task_exit, 1);
    }
    std::lock_guard<std::mutex> lock(task_mutex);
    NoteExecutingLocked(current_core);
    const auto it = task_records.find(reinterpret_cast<uintptr_t>(task));
    if (it == task_records.end()) TaskFault("delete of a freed task");
    // Anything else takes IDF's deferred path and would leave the stack for Idle.
    if (it->second.stage != TaskStage::kParked || it->second.tcb_current) {
        TaskFault("external delete of a task not suspended off-core");
    }
    // eSuspended is already visible, but IDF's immediate free would pull the stack from under the
    // SP its core is still using.
    if (it->second.sp_live) TaskFault("premature delete: the task's old SP is still live on its core");
    task_records.erase(it);
}
inline void vTaskSuspend(TaskHandle_t task) {
    using namespace sd_probe_test;
    if (task != nullptr || task_exit == nullptr) TaskFault("only a task's own suspension is modelled");
    NotInCritical("suspension inside a critical section");
    {
        std::unique_lock<std::mutex> lock(task_mutex);
        if (hold_before_suspend.load()) {
            held_before_suspend.fetch_add(1);
            suspend_cv.wait(lock, [] { return !hold_before_suspend.load(); });
        }
        auto& record = task_records.at(current_task);
        record.stage = TaskStage::kParked;
        record.tcb_current = hold_parked_on_core.load();
        record.sp_live = true;
    }
    // Nothing resumes it; its frames stay on the still-allocated stack, never unwound.
    std::longjmp(*task_exit, 1);
}
inline eTaskState eTaskGetState(TaskHandle_t task) {
    using namespace sd_probe_test;
    NotInCritical("task state query inside a critical section");
    std::lock_guard<std::mutex> lock(task_mutex);
    NoteExecutingLocked(current_core);
    const auto it = task_records.find(reinterpret_cast<uintptr_t>(task));
    if (it == task_records.end()) TaskFault("state of a freed task");
    switch (it->second.stage) {
    // Like IDF, only the TCB decides: the old SP is invisible to eTaskGetState.
    case TaskStage::kParked: return it->second.tcb_current ? eRunning : eSuspended;
    case TaskStage::kSelfDeleted: return eDeleted;
    case TaskStage::kRunning: return eRunning;
    case TaskStage::kCreated: break;
    }
    return eReady;
}
inline void vTaskDelay(TickType_t) {}
