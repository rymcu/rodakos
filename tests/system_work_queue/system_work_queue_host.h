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
    size_t attempts = 0;
    size_t allocated = 0;
    size_t freed = 0;
    size_t live = 0;
    std::string last_owner;
};

// Also resets the shared task_retirement host model.
void Reset();
// Fails the |attempt|-th WithCaps creation after this call (0 = next); -1 disables.
// out_of_memory fails the real IDF TCB allocation instead of rejecting before it.
void FailCreationAttempt(int attempt, bool out_of_memory = false);
void FailNextSemaphore();
// The next xTaskNotifyGive from a non-worker thread enters |gate| before notifying.
void HoldNextExternalNotify(retirement_host::Gate* gate);
// Host ticks are milliseconds; this shifts them so that "now" equals |value|.
void SetCurrentTick(TickType_t value);
std::vector<Creation> Creations();
SemaphoreLedger Semaphores();
}  // namespace swq_host
