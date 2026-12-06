#pragma once
#include <cstdint>
#include <functional>
namespace rodakos {
class FileService {
public:
    struct Capacity {
        uint64_t total_bytes = 0;
        uint64_t used_bytes = 0;
        uint64_t free_bytes = 0;
    };
    // Every probe starts here, so |on_probe| can hold a slow card open on the worker's thread.
    bool IsMounted() const {
        if (on_probe) on_probe();
        return mounted;
    }
    bool Init() {
        ++mounts;
        return mounted;
    }
    bool GetCapacity(Capacity& out) const { out = capacity; return mounted; }
    bool mounted = false;
    int mounts = 0;
    Capacity capacity;
    std::function<void()> on_probe;
};
}  // namespace rodakos
