#pragma once

#include <cstddef>
#include <atomic>
#include <cstdint>
#include <cstdlib>

constexpr uint32_t MALLOC_CAP_SPIRAM = 1 << 10;
constexpr uint32_t MALLOC_CAP_8BIT = 1 << 2;
constexpr uint32_t MALLOC_CAP_DMA = 1 << 3;
constexpr uint32_t MALLOC_CAP_INTERNAL = 1 << 11;
inline size_t heap_caps_get_free_size(uint32_t) { return 1024 * 1024; }
inline size_t heap_caps_get_minimum_free_size(uint32_t) { return 1024 * 1024; }
inline size_t heap_caps_get_largest_free_block(uint32_t) { return 1024 * 1024; }
namespace fake_heap {
inline std::atomic<int> live{0};
inline std::atomic<bool> fail_next{false};
inline std::atomic<size_t> psram_requests{0};
}
inline void* heap_caps_malloc(size_t bytes, uint32_t caps) {
    if ((caps & MALLOC_CAP_SPIRAM) != 0) ++fake_heap::psram_requests;
    if (fake_heap::fail_next.exchange(false)) return nullptr;
    auto* p = std::malloc(bytes);
    if (p) ++fake_heap::live;
    return p;
}
inline void heap_caps_free(void* pointer) {
    if (pointer) --fake_heap::live;
    std::free(pointer);
}
