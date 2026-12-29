#pragma once
#include <cstdlib>

#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_SPIRAM 2
#define MALLOC_CAP_DMA 4
#define MALLOC_CAP_8BIT 8
inline void* heap_caps_malloc(size_t size, unsigned) { return std::malloc(size); }
inline void* heap_caps_calloc(size_t n, size_t size, unsigned) { return std::calloc(n, size); }
inline void heap_caps_free(void* data) { std::free(data); }
inline size_t heap_caps_get_total_size(unsigned flags) {
    return (flags & MALLOC_CAP_SPIRAM) ? 8388608 : 327680;
}
inline size_t heap_caps_get_free_size(unsigned flags) { return heap_caps_get_total_size(flags) / 2; }
inline size_t heap_caps_get_largest_free_block(unsigned flags) { return heap_caps_get_total_size(flags) / 4; }
