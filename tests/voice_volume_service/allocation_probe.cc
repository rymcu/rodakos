#include "allocation_probe.h"

#include <new>

namespace {
thread_local bool enabled = false;
thread_local rodakos_test::AllocationRequests requests;
thread_local bool fail_armed = false;
thread_local bool fail_thrown = false;
void Record(size_t bytes) {
    if (fail_armed) {
        fail_armed = false;
        fail_thrown = true;
        throw std::bad_alloc();
    }
    if (!enabled) return;
    ++requests.count;
    requests.bytes += bytes;
}
}

// Wrap host allocation requests without replacing its allocator or delete ABI.
extern "C" void* __real__Znwm(size_t bytes);
extern "C" void* __real__Znam(size_t bytes);
extern "C" void* __wrap__Znwm(size_t bytes) {
    Record(bytes);
    return __real__Znwm(bytes);
}
extern "C" void* __wrap__Znam(size_t bytes) {
    Record(bytes);
    return __real__Znam(bytes);
}

namespace rodakos_test {
void BeginAllocationProbe() {
    requests = {};
    enabled = true;
}
AllocationRequests EndAllocationProbe() {
    enabled = false;
    return requests;
}
void ArmAllocationFailure() {
    fail_thrown = false;
    fail_armed = true;
}
bool DisarmAllocationFailure() {
    fail_armed = false;
    const bool thrown = fail_thrown;
    fail_thrown = false;
    return thrown;
}
}
