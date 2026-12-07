#pragma once

#include <cstddef>

namespace rodakos_test {
struct AllocationRequests {
    size_t count = 0;
    size_t bytes = 0;
};
void BeginAllocationProbe();
AllocationRequests EndAllocationProbe();
// While armed, the next host operator new on this thread throws std::bad_alloc and disarms.
void ArmAllocationFailure();
// Disarms and returns whether an armed failure was thrown since the last ArmAllocationFailure.
bool DisarmAllocationFailure();
}
