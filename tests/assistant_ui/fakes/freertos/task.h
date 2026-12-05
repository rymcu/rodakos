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

// ESP-IDF declares the *WithCaps creators through FreeRTOS.h; the shared host fake has no caps.
inline SemaphoreHandle_t xSemaphoreCreateMutexWithCaps(unsigned) { return xSemaphoreCreateMutex(); }

namespace cloud_ui_test {
struct PendingTask {
    std::string name;
    TaskFunction_t callback = nullptr;
    void* arg = nullptr;
    uintptr_t id = 0;
};
// A created task's stack stays allocated until it is reclaimed: by an external vTaskDelete of a
// task suspended off-core, which IDF frees before returning, or for a self-deleted task only
// when Idle runs later (RunIdle). A host thread that has ended does not count as reclaimed.
enum class TaskStage { kCreated, kParked, kSelfDeleted };
struct TaskRecord {
    std::string name;
    TaskStage stage = TaskStage::kCreated;
    // A parked task still current on a core, as between its suspend call and the context switch.
    bool on_core = false;
};
inline std::mutex task_mutex;
inline std::deque<PendingTask> tasks;
inline std::map<std::string, unsigned, std::less<>> task_creates;
inline std::map<uintptr_t, TaskRecord> task_records;
inline std::map<std::string, unsigned, std::less<>> max_live_stacks;
inline uintptr_t next_task_id = 1;
inline std::atomic<bool> task_create_ok{true};
inline std::atomic<unsigned> tasks_returned{0};
// While set, a task that suspends itself stays current on its core until ReleaseParked().
inline std::atomic<bool> hold_parked_on_core{false};
inline thread_local std::jmp_buf* task_exit = nullptr;
inline thread_local uintptr_t current_task = 0;

inline unsigned LiveStacksLocked(std::string_view name) {
    unsigned live = 0;
    for (const auto& [id, record] : task_records) live += record.name == name ? 1U : 0U;
    return live;
}

[[noreturn]] inline void TaskFault(const char* message) {
    std::fprintf(stderr, "FreeRTOS host fake: %s\n", message);
    std::abort();
}

// FreeRTOS never unwinds the stack of a task that deletes or parks itself. Leaving through longjmp
// keeps that property, so an object left alive in the task function leaks here as on the device.
inline void RunTaskBody(const PendingTask& task) {
    std::jmp_buf exit_point;
    if (setjmp(exit_point) == 0) {
        task_exit = &exit_point;
        current_task = task.id;
        task.callback(task.arg);
        tasks_returned.fetch_add(1);
    }
    task_exit = nullptr;
    current_task = 0;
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

// The parked tasks leave their cores, so an external delete may now reclaim them.
inline void ReleaseParked() {
    std::lock_guard<std::mutex> lock(task_mutex);
    hold_parked_on_core = false;
    for (auto& [id, record] : task_records) record.on_core = false;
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
    ReleaseParked();
    std::lock_guard<std::mutex> lock(task_mutex);
    task_creates.clear();
    max_live_stacks.clear();
}
}  // namespace cloud_ui_test

enum eTaskState { eRunning = 0, eReady, eBlocked, eSuspended, eDeleted, eInvalid };

inline BaseType_t xTaskCreate(TaskFunction_t callback, const char* name, uint32_t, void* arg,
                              uint32_t, TaskHandle_t* created) {
    if (!cloud_ui_test::task_create_ok.load()) return pdFAIL;
    std::lock_guard<std::mutex> lock(cloud_ui_test::task_mutex);
    const uintptr_t id = cloud_ui_test::next_task_id++;
    ++cloud_ui_test::task_creates[name];
    cloud_ui_test::task_records[id] = {name, cloud_ui_test::TaskStage::kCreated, false};
    auto& peak = cloud_ui_test::max_live_stacks[name];
    peak = std::max(peak, cloud_ui_test::LiveStacksLocked(name));
    cloud_ui_test::tasks.push_back({name, callback, arg, id});
    if (created != nullptr) *created = reinterpret_cast<TaskHandle_t>(id);
    return pdPASS;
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
    const auto it = cloud_ui_test::task_records.find(reinterpret_cast<uintptr_t>(task));
    if (it == cloud_ui_test::task_records.end()) cloud_ui_test::TaskFault("delete of a freed task");
    // Anything else takes IDF's deferred path and would leave the stack for Idle.
    if (it->second.stage != cloud_ui_test::TaskStage::kParked || it->second.on_core) {
        cloud_ui_test::TaskFault("external delete of a task not suspended off-core");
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
        record.on_core = cloud_ui_test::hold_parked_on_core.load();
    }
    // Nothing resumes it; its frames stay on the still-allocated stack, never unwound.
    std::longjmp(*cloud_ui_test::task_exit, 1);
}
inline eTaskState eTaskGetState(TaskHandle_t task) {
    std::lock_guard<std::mutex> lock(cloud_ui_test::task_mutex);
    const auto it = cloud_ui_test::task_records.find(reinterpret_cast<uintptr_t>(task));
    if (it == cloud_ui_test::task_records.end()) cloud_ui_test::TaskFault("state of a freed task");
    switch (it->second.stage) {
    case cloud_ui_test::TaskStage::kParked: return it->second.on_core ? eRunning : eSuspended;
    case cloud_ui_test::TaskStage::kSelfDeleted: return eDeleted;
    case cloud_ui_test::TaskStage::kCreated: break;
    }
    return eReady;
}
inline void vTaskDelay(TickType_t) {}
