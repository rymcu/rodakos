#pragma once
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <atomic>
#include <csetjmp>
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
};
inline std::mutex task_mutex;
inline std::deque<PendingTask> tasks;
inline std::map<std::string, unsigned, std::less<>> task_creates;
inline std::atomic<bool> task_create_ok{true};
inline std::atomic<unsigned> tasks_returned{0};
inline thread_local std::jmp_buf* task_exit = nullptr;

// FreeRTOS never unwinds the stack of a task that deletes itself. Leaving through longjmp keeps
// that property, so an object left alive in the task function leaks here exactly as on the device.
inline void RunTaskBody(TaskFunction_t callback, void* arg) {
    std::jmp_buf exit_point;
    if (setjmp(exit_point) == 0) {
        task_exit = &exit_point;
        callback(arg);
        tasks_returned.fetch_add(1);
    }
    task_exit = nullptr;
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
    while (TakeTask(name, task)) RunTaskBody(task.callback, task.arg);
}

// Runs the oldest pending task with this name on its own thread, as FreeRTOS would.
inline std::thread StartTask(std::string_view name) {
    PendingTask task;
    if (!TakeTask(name, task)) return {};
    return std::thread([task] { RunTaskBody(task.callback, task.arg); });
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
    std::lock_guard<std::mutex> lock(task_mutex);
    task_creates.clear();
}
}  // namespace cloud_ui_test

inline BaseType_t xTaskCreate(TaskFunction_t callback, const char* name, uint32_t, void* arg,
                              uint32_t, TaskHandle_t*) {
    if (!cloud_ui_test::task_create_ok.load()) return pdFAIL;
    std::lock_guard<std::mutex> lock(cloud_ui_test::task_mutex);
    ++cloud_ui_test::task_creates[name];
    cloud_ui_test::tasks.push_back({name, callback, arg});
    return pdPASS;
}
inline void vTaskDelete(TaskHandle_t task) {
    if (task == nullptr && cloud_ui_test::task_exit != nullptr) {
        std::longjmp(*cloud_ui_test::task_exit, 1);
    }
}
inline void vTaskDelay(TickType_t) {}
