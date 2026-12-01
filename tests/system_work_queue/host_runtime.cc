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

#include "freertos/portmacro.h"
#include "lwip/api.h"
#include "task_retirement_host.h"

namespace {
std::mutex mutex;
std::vector<swq_host::Creation> creations;
int fail_creation_at = -1;
bool fail_with_oom = false;
int creation_attempts = 0;
bool fail_semaphore = false;
bool fail_registration = false;
retirement_host::Gate* hold_notify = nullptr;
swq_host::SemaphoreLedger semaphores;
std::atomic<uint32_t> tick_offset{0};
// Stands in for the thread's pthread TLS value under sys_thread_sem_key.
thread_local sys_sem_t* registered_semaphore = nullptr;
thread_local int queue_critical_depth = 0;
thread_local retirement_host::Gate* tick_gate = nullptr;
thread_local swq_host::TickRead* tick_record = nullptr;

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
    fail_registration = false;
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
void FailNextRegistration() {
    std::lock_guard<std::mutex> lock(mutex);
    fail_registration = true;
}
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
void PreemptNextTickRead(retirement_host::Gate* gate, TickRead* record) {
    tick_gate = gate;
    tick_record = record;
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

void swq_host_enter_critical(portMUX_TYPE* mux) {
    retirement_host_enter_critical(mux);
    ++queue_critical_depth;
}
void swq_host_exit_critical(portMUX_TYPE* mux) {
    --queue_critical_depth;
    retirement_host_exit_critical(mux);
}

TickType_t xTaskGetTickCount(void) {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    const TickType_t value = static_cast<TickType_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count()) + tick_offset.load();
    if (tick_record != nullptr) {
        *std::exchange(tick_record, nullptr) = {true, queue_critical_depth > 0, value};
        retirement_host::Gate* gate = std::exchange(tick_gate, nullptr);
        if (gate != nullptr && queue_critical_depth == 0) gate->Enter();
    }
    return value;
}

sys_sem_t* sys_thread_sem_init(void) {
    std::lock_guard<std::mutex> lock(mutex);
    ++semaphores.attempts;
    if (fail_semaphore) {
        fail_semaphore = false;
        return nullptr;
    }
    if (!retirement_host::IsWorkerTask()) Fail("LwIP semaphore requested outside a task");
    auto* semaphore = new sys_sem_t{};
    ++semaphores.allocated;
    semaphores.last_owner = retirement_host::CurrentTaskName();
    if (std::exchange(fail_registration, false)) {
        // sys_arch.c:541 drops this pthread_setspecific() failure; LwIP leaks the
        // block. The fake frees it at once so ASan reports only queue leaks.
        ++semaphores.unregistered;
        delete semaphore;
        static sys_sem_t returned{};
        return &returned;
    }
    registered_semaphore = semaphore;
    ++semaphores.live;
    return semaphore;
}

sys_sem_t* sys_thread_sem_get(void) {
    if (registered_semaphore != nullptr) return registered_semaphore;
    return sys_thread_sem_init();
}

void sys_thread_sem_deinit(void) {
    sys_sem_t* semaphore = std::exchange(registered_semaphore, nullptr);
    if (semaphore == nullptr) return;
    std::lock_guard<std::mutex> lock(mutex);
    if (semaphores.live == 0) Fail("LwIP semaphore freed twice");
    delete semaphore;
    --semaphores.live;
    ++semaphores.freed;
    semaphores.freers.push_back(retirement_host::CurrentTaskName());
}

void netconn_thread_cleanup(void) {
    if (sys_thread_sem_get() == nullptr) return;
    sys_thread_sem_deinit();
}
}
