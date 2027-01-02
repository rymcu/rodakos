#include "phone_os/phone_widget.h"

#include <algorithm>

#if defined(ESP_PLATFORM)
#include <esp_heap_caps.h>
#else
#include <atomic>
#include <cstdlib>
#if defined(_MSC_VER) || defined(__MINGW32__)
#include <malloc.h>
#endif
#endif

namespace rodakos {
namespace {

constexpr bool IsPowerOfTwo(size_t value) noexcept {
    return value != 0u && (value & (value - 1u)) == 0u;
}

#if !defined(ESP_PLATFORM)
std::atomic<PhoneWidgetAllocFailHook> g_alloc_fail_hook{nullptr};
#endif

}  // namespace

#if !defined(ESP_PLATFORM)
void SetPhoneWidgetAllocFailHookForHostTest(PhoneWidgetAllocFailHook hook) noexcept {
    g_alloc_fail_hook.store(hook, std::memory_order_release);
}
#endif

void* AllocatePhoneWidgetStorage(size_t size,
                                 size_t alignment,
                                 bool allow_internal_fallback) noexcept {
    if (size == 0u || !IsPowerOfTwo(alignment)) {
        return nullptr;
    }

    const size_t effective_alignment = std::max(alignment, sizeof(void*));

#if defined(ESP_PLATFORM)
    void* block = heap_caps_aligned_alloc(
        effective_alignment, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (block == nullptr && allow_internal_fallback) {
        block = heap_caps_aligned_alloc(
            effective_alignment, size,
            MALLOC_CAP_DEFAULT | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    return block;
#else
    const auto hook = g_alloc_fail_hook.load(std::memory_order_acquire);
    if (hook != nullptr && hook(size, alignment, allow_internal_fallback)) {
        return nullptr;
    }
#if defined(_MSC_VER) || defined(__MINGW32__)
    return _aligned_malloc(size, effective_alignment);
#else
    void* block = nullptr;
    if (::posix_memalign(&block, effective_alignment, size) != 0) {
        return nullptr;
    }
    return block;
#endif
#endif
}

void FreePhoneWidgetStorage(void* block) noexcept {
    if (block == nullptr) {
        return;
    }
#if defined(ESP_PLATFORM)
    heap_caps_free(block);
#elif defined(_MSC_VER) || defined(__MINGW32__)
    _aligned_free(block);
#else
    std::free(block);
#endif
}

}  // namespace rodakos
