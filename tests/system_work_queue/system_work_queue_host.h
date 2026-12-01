#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "freertos/task.h"
#include "task_retirement_host.h"

namespace swq_host {
struct Creation {
    std::string name;
    uint32_t stack_bytes;
    unsigned caps;
    UBaseType_t priority;
    BaseType_t core;
    bool injected_failure;
};
struct SemaphoreLedger {
    // Calls to sys_thread_sem_init(), the only allocating path.
    size_t attempts = 0;
    size_t allocated = 0;
    size_t freed = 0;
    // Registered in a thread's TLS and not yet freed.
    size_t live = 0;
    // Allocated, then left unregistered by the ignored pthread_setspecific() failure.
    size_t unregistered = 0;
    std::string last_owner;
    std::vector<std::string> freers;
};
struct TickRead {
    bool seen = false;
    bool in_critical = false;
    TickType_t value = 0;
};

// Also resets the shared task_retirement host model.
void Reset();
// Fails the |attempt|-th WithCaps creation after this call (0 = next); -1 disables.
// out_of_memory fails the real IDF TCB allocation instead of rejecting before it.
void FailCreationAttempt(int attempt, bool out_of_memory = false);
// The next sys_thread_sem_init() returns null, as on internal RAM OOM.
void FailNextSemaphore();
// The next sys_thread_sem_init() allocates but its pthread_setspecific() fails.
void FailNextRegistration();
// The next xTaskNotifyGive from a non-worker thread enters |gate| before notifying.
void HoldNextExternalNotify(retirement_host::Gate* gate);
// Host ticks are milliseconds; this shifts them so that "now" equals |value|.
void SetCurrentTick(TickType_t value);
// Arms the calling thread only. Its next tick read is recorded in |record|. A read
// outside any critical section then enters |gate|, which models preemption right
// after the read; a read inside one cannot be preempted there and does not wait.
void PreemptNextTickRead(retirement_host::Gate* gate, TickRead* record);
std::vector<Creation> Creations();
SemaphoreLedger Semaphores();
}  // namespace swq_host
