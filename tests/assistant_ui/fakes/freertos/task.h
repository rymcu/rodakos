#pragma once
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <algorithm>
#include <atomic>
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

// The production sdkconfig is dual-core; the Settings TU picks the LVGL core from it.
#ifndef CONFIG_SOC_CPU_CORES_NUM
#define CONFIG_SOC_CPU_CORES_NUM 2
#endif
#ifndef tskNO_AFFINITY
#define tskNO_AFFINITY (static_cast<BaseType_t>(0x7fffffff))
#endif

// ESP-IDF declares the *WithCaps creators through FreeRTOS.h; the shared host fake has no caps.
// Only the USB probe slot creates one here, so tests can see whether its lock is held.
namespace cloud_ui_test {
inline std::atomic<SemaphoreHandle_t> caps_mutex{nullptr};
}
inline SemaphoreHandle_t xSemaphoreCreateMutexWithCaps(unsigned) {
    const SemaphoreHandle_t mutex = xSemaphoreCreateMutex();
    cloud_ui_test::caps_mutex = mutex;
    return mutex;
}

namespace cloud_ui_test {
// The test thread is the LVGL task, which production pins to CPU1.
constexpr BaseType_t kLvglCore = 1;
// Where an unpinned task is taken to run: the core other than LVGL's, as the review found.
constexpr BaseType_t kUnpinnedTaskCore = 0;

struct PendingTask {
    std::string name;
    TaskFunction_t callback = nullptr;
    void* arg = nullptr;
    uintptr_t id = 0;
    BaseType_t core = kUnpinnedTaskCore;
};
// A created task's stack stays allocated until it is reclaimed: by an external vTaskDelete of a
// task suspended off-core, which IDF frees before returning, or for a self-deleted task only
// when Idle runs later (RunIdle). A host thread that has ended does not count as reclaimed.
enum class TaskStage { kCreated, kParked, kSelfDeleted };
struct TaskRecord {
    std::string name;
    TaskStage stage = TaskStage::kCreated;
    BaseType_t core = kUnpinnedTaskCore;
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
inline std::atomic<unsigned> tasks_returned{0};
// While set, a task that suspends itself stays current on its core until SwitchParkedTcbs().
inline std::atomic<bool> hold_parked_on_core{false};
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
// scheduler already replaced there, so that task's old SP is gone. A task still current models a
// state the device shows only to another core; it stays for the reaper's wait path.
inline void NoteExecutingLocked(BaseType_t core) {
    for (auto& [id, record] : task_records) {
        if (record.stage == TaskStage::kParked && record.core == core && !record.tcb_current) {
            record.sp_live = false;
        }
    }
}

// Runs the calling thread as code on |core| for its lifetime, e.g. an LVGL reaper on a core other
// than the worker's.
class ScopedCore {
public:
    explicit ScopedCore(BaseType_t core) : previous_(current_core) { current_core = core; }
    ~ScopedCore() { current_core = previous_; }
    ScopedCore(const ScopedCore&) = delete;
    ScopedCore& operator=(const ScopedCore&) = delete;

private:
    BaseType_t previous_;
};

[[noreturn]] inline void TaskFault(const char* message) {
    std::fprintf(stderr, "FreeRTOS host fake: %s\n", message);
    std::abort();
}

// FreeRTOS never unwinds the stack of a task that deletes or parks itself. Leaving through longjmp
// keeps that property, so an object left alive in the task function leaks here as on the device.
inline void RunTaskBody(const PendingTask& task) {
    const BaseType_t caller_core = current_core;
    current_core = task.core;
    {
        std::lock_guard<std::mutex> lock(task_mutex);
        NoteExecutingLocked(task.core);
    }
    std::jmp_buf exit_point;
    if (setjmp(exit_point) == 0) {
        task_exit = &exit_point;
        current_task = task.id;
        task.callback(task.arg);
        tasks_returned.fetch_add(1);
    }
    task_exit = nullptr;
    current_task = 0;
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

// True while a parked task of this name still has its hardware SP on its stack.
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

inline void ResetTaskCounts() {
    RunIdle();
    SwitchParkedTcbs();
    std::lock_guard<std::mutex> lock(task_mutex);
    for (auto& [id, record] : task_records) record.sp_live = false;
    task_creates.clear();
    max_live_stacks.clear();
}
}  // namespace cloud_ui_test

enum eTaskState { eRunning = 0, eReady, eBlocked, eSuspended, eDeleted, eInvalid };

inline BaseType_t xTaskCreatePinnedToCore(TaskFunction_t callback, const char* name, uint32_t,
                                          void* arg, uint32_t, TaskHandle_t* created,
                                          BaseType_t core) {
    if (!cloud_ui_test::task_create_ok.load()) return pdFAIL;
    const BaseType_t runs_on = core == tskNO_AFFINITY ? cloud_ui_test::kUnpinnedTaskCore : core;
    std::lock_guard<std::mutex> lock(cloud_ui_test::task_mutex);
    const uintptr_t id = cloud_ui_test::next_task_id++;
    ++cloud_ui_test::task_creates[name];
    cloud_ui_test::task_records[id] = {name, cloud_ui_test::TaskStage::kCreated, runs_on, false, false};
    auto& peak = cloud_ui_test::max_live_stacks[name];
    peak = std::max(peak, cloud_ui_test::LiveStacksLocked(name));
    cloud_ui_test::tasks.push_back({name, callback, arg, id, runs_on});
    if (created != nullptr) *created = reinterpret_cast<TaskHandle_t>(id);
    return pdPASS;
}
inline BaseType_t xTaskCreate(TaskFunction_t callback, const char* name, uint32_t stack, void* arg,
                              uint32_t priority, TaskHandle_t* created) {
    return xTaskCreatePinnedToCore(callback, name, stack, arg, priority, created, tskNO_AFFINITY);
}
inline BaseType_t xPortGetCoreID() {
    std::lock_guard<std::mutex> lock(cloud_ui_test::task_mutex);
    cloud_ui_test::NoteExecutingLocked(cloud_ui_test::current_core);
    return cloud_ui_test::current_core;
}
inline void vTaskDelete(TaskHandle_t task) {
    if (task == nullptr) {
        if (cloud_ui_test::task_exit == nullptr) cloud_ui_test::TaskFault("self-delete outside a task");
        {
            std::lock_guard<std::mutex> lock(cloud_ui_test::task_mutex);
            const auto it = cloud_ui_test::task_records.find(cloud_ui_test::current_task);
            if (it != cloud_ui_test::task_records.end()) {
                it->second.stage = cloud_ui_test::TaskStage::kSelfDeleted;
            }
        }
        std::longjmp(*cloud_ui_test::task_exit, 1);
    }
    std::lock_guard<std::mutex> lock(cloud_ui_test::task_mutex);
    cloud_ui_test::NoteExecutingLocked(cloud_ui_test::current_core);
    const auto it = cloud_ui_test::task_records.find(reinterpret_cast<uintptr_t>(task));
    if (it == cloud_ui_test::task_records.end()) cloud_ui_test::TaskFault("delete of a freed task");
    // Anything else takes IDF's deferred path and would leave the stack for Idle.
    if (it->second.stage != cloud_ui_test::TaskStage::kParked || it->second.tcb_current) {
        cloud_ui_test::TaskFault("external delete of a task not suspended off-core");
    }
    // eSuspended is already visible, but IDF's immediate free would pull the stack from under
    // the SP its core is still using.
    if (it->second.sp_live) {
        cloud_ui_test::TaskFault("premature delete: the task's old SP is still live on its core");
    }
    cloud_ui_test::task_records.erase(it);
}
inline void vTaskSuspend(TaskHandle_t task) {
    if (task != nullptr || cloud_ui_test::task_exit == nullptr) {
        cloud_ui_test::TaskFault("only a task's own suspension is modelled");
    }
    {
        std::lock_guard<std::mutex> lock(cloud_ui_test::task_mutex);
        auto& record = cloud_ui_test::task_records.at(cloud_ui_test::current_task);
        record.stage = cloud_ui_test::TaskStage::kParked;
        record.tcb_current = cloud_ui_test::hold_parked_on_core.load();
        record.sp_live = true;
    }
    // Nothing resumes it; its frames stay on the still-allocated stack, never unwound.
    std::longjmp(*cloud_ui_test::task_exit, 1);
}
inline eTaskState eTaskGetState(TaskHandle_t task) {
    std::lock_guard<std::mutex> lock(cloud_ui_test::task_mutex);
    cloud_ui_test::NoteExecutingLocked(cloud_ui_test::current_core);
    const auto it = cloud_ui_test::task_records.find(reinterpret_cast<uintptr_t>(task));
    if (it == cloud_ui_test::task_records.end()) cloud_ui_test::TaskFault("state of a freed task");
    switch (it->second.stage) {
    // Like IDF, only the TCB decides: the old SP is invisible to eTaskGetState.
    case cloud_ui_test::TaskStage::kParked: return it->second.tcb_current ? eRunning : eSuspended;
    case cloud_ui_test::TaskStage::kSelfDeleted: return eDeleted;
    case cloud_ui_test::TaskStage::kCreated: break;
    }
    return eReady;
}
inline void vTaskDelay(TickType_t) {}
