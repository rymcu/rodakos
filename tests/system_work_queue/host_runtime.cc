#include "system_work_queue_host.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "lwip/api.h"
#include "task_retirement_host.h"

namespace {
std::mutex mutex;
std::vector<swq_host::Creation> creations;
int fail_creation_at = -1;
bool fail_with_oom = false;
int creation_attempts = 0;
bool fail_semaphore = false;
retirement_host::Gate* hold_notify = nullptr;
swq_host::SemaphoreLedger semaphores;
std::atomic<uint32_t> tick_offset{0};
thread_local sys_sem_t* thread_semaphore = nullptr;

[[noreturn]] void Fail(const char* reason) {
    std::fprintf(stderr, "SWQ_HOST_ASSERT: %s\n", reason);
    std::fflush(stderr);
    std::abort();
}
}  // namespace

namespace swq_host {
void Reset() {
    retirement_host::Reset();
    std::lock_guard<std::mutex> lock(mutex);
    if (semaphores.live != 0) Fail("Reset with a live LwIP thread semaphore");
    creations.clear();
    fail_creation_at = -1;
    fail_with_oom = false;
    creation_attempts = 0;
    fail_semaphore = false;
    hold_notify = nullptr;
    semaphores = {};
    tick_offset = 0;
}
void FailCreationAttempt(int attempt, bool out_of_memory) {
    std::lock_guard<std::mutex> lock(mutex);
    fail_creation_at = attempt < 0 ? -1 : creation_attempts + attempt;
    fail_with_oom = out_of_memory;
}
void FailNextSemaphore() { std::lock_guard<std::mutex> lock(mutex); fail_semaphore = true; }
void HoldNextExternalNotify(retirement_host::Gate* gate) {
    std::lock_guard<std::mutex> lock(mutex);
    hold_notify = gate;
}
void SetCurrentTick(TickType_t value) {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    const auto raw = static_cast<TickType_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
    tick_offset = value - raw;
}
std::vector<Creation> Creations() { std::lock_guard<std::mutex> lock(mutex); return creations; }
SemaphoreLedger Semaphores() { std::lock_guard<std::mutex> lock(mutex); return semaphores; }
}  // namespace swq_host

extern "C" {
BaseType_t __real_xTaskCreatePinnedToCoreWithCaps(TaskFunction_t, const char*,
    configSTACK_DEPTH_TYPE, void*, UBaseType_t, TaskHandle_t*, BaseType_t, UBaseType_t);
BaseType_t __real_xTaskNotifyGive(TaskHandle_t);

// Records what the production queue requested, then runs the real pinned IDF WithCaps
// function, whose stack/TCB allocations land in the task_retirement ledger. The OOM
// mode fails the TCB allocation so the real IDF error path frees the stack.
BaseType_t __wrap_xTaskCreatePinnedToCoreWithCaps(TaskFunction_t entry, const char* name,
    configSTACK_DEPTH_TYPE depth, void* context, UBaseType_t priority, TaskHandle_t* output,
    BaseType_t core, UBaseType_t caps) {
    bool reject = false;
    {
        std::lock_guard<std::mutex> lock(mutex);
        const int attempt = creation_attempts++;
        const bool injected = attempt == fail_creation_at;
        creations.push_back({name, static_cast<uint32_t>(depth), static_cast<unsigned>(caps),
                             priority, core, injected});
        if (injected && fail_with_oom) retirement_host::FailNextAllocation();
        reject = injected && !fail_with_oom;
    }
    if (reject) return pdFAIL;
    return __real_xTaskCreatePinnedToCoreWithCaps(entry, name, depth, context, priority, output,
                                                  core, caps);
}

// Lets a test stop one external poster between its Post bookkeeping and its notify.
BaseType_t __wrap_xTaskNotifyGive(TaskHandle_t handle) {
    retirement_host::Gate* gate = nullptr;
    if (!retirement_host::IsWorkerTask()) {
        std::lock_guard<std::mutex> lock(mutex);
        gate = std::exchange(hold_notify, nullptr);
    }
    if (gate != nullptr) gate->Enter();
    return __real_xTaskNotifyGive(handle);
}

TickType_t xTaskGetTickCount(void) {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<TickType_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count()) + tick_offset.load();
}

sys_sem_t* sys_thread_sem_get(void) {
    if (thread_semaphore != nullptr) return thread_semaphore;
    std::lock_guard<std::mutex> lock(mutex);
    ++semaphores.attempts;
    if (fail_semaphore) {
        fail_semaphore = false;
        return nullptr;
    }
    if (!retirement_host::IsWorkerTask()) Fail("LwIP semaphore requested outside a task");
    thread_semaphore = new sys_sem_t{};
    ++semaphores.allocated;
    ++semaphores.live;
    semaphores.last_owner = retirement_host::CurrentTaskName();
    return thread_semaphore;
}

void netconn_thread_cleanup(void) {
    if (sys_thread_sem_get() == nullptr) return;
    std::lock_guard<std::mutex> lock(mutex);
    if (semaphores.live == 0) Fail("LwIP semaphore freed twice");
    delete thread_semaphore;
    thread_semaphore = nullptr;
    --semaphores.live;
    ++semaphores.freed;
}
}
