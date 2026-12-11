#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>

#if __has_include("sdkconfig.h")
#include "sdkconfig.h"
#endif

#if defined(ESP_PLATFORM)
#if __has_include(<esp_attr.h>)
#include <esp_attr.h>
#endif
#include <esp_heap_caps.h>
#elif defined(heap_caps_calloc)
#include <esp_heap_caps.h>
#endif

#if defined(CONFIG_SPIRAM) && CONFIG_SPIRAM
#define RODAK_HAS_SPIRAM 1
#if defined(EXT_RAM_BSS_ATTR)
#define RODAK_EXT_BSS EXT_RAM_BSS_ATTR
#else
#define RODAK_EXT_BSS
#endif
#else
#define RODAK_HAS_SPIRAM 0
#define RODAK_EXT_BSS
#endif

#if defined(CONFIG_SOC_CPU_CORES_NUM) && (CONFIG_SOC_CPU_CORES_NUM > 1)
#define RODAK_APP_CORE_ID 1
#else
#define RODAK_APP_CORE_ID 0
#endif

namespace rodakos {

constexpr uint32_t SelectRodakPreferPsramCaps(bool spiram_available,
                                              uint32_t spiram_caps,
                                              uint32_t fallback_caps) {
    return spiram_available ? spiram_caps : fallback_caps;
}

#if defined(ESP_PLATFORM) && defined(IDF_VER)

inline bool RodakHasPsram() {
#if RODAK_HAS_SPIRAM
    return heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0;
#else
    return false;
#endif
}

inline uint32_t RodakTaskStackCaps() {
    return SelectRodakPreferPsramCaps(RodakHasPsram(),
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
                                      MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

inline void* RodakMallocPreferPsram(size_t size) {
    if (size == 0) {
        return nullptr;
    }
#if RODAK_HAS_SPIRAM
    if (RodakHasPsram()) {
        void* ptr = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (ptr != nullptr) {
            return ptr;
        }
    }
#endif
    return heap_caps_malloc(size, MALLOC_CAP_DEFAULT | MALLOC_CAP_8BIT);
}

inline void* RodakCallocPreferPsram(size_t n, size_t size) {
    if (n == 0 || size == 0 || size > (SIZE_MAX / n)) {
        return nullptr;
    }
#if RODAK_HAS_SPIRAM
    if (RodakHasPsram()) {
        void* ptr = heap_caps_calloc(n, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (ptr != nullptr) {
            return ptr;
        }
    }
#endif
    return heap_caps_calloc(n, size, MALLOC_CAP_DEFAULT | MALLOC_CAP_8BIT);
}

inline void RodakFree(void* ptr) {
    heap_caps_free(ptr);
}

#elif defined(heap_caps_calloc)

inline bool RodakHasPsram() {
    return true;
}

inline uint32_t RodakTaskStackCaps() {
    return MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
}

inline void* RodakMallocPreferPsram(size_t size) {
    if (size == 0) {
        return nullptr;
    }
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

inline void* RodakCallocPreferPsram(size_t n, size_t size) {
    if (n == 0 || size == 0 || size > (SIZE_MAX / n)) {
        return nullptr;
    }
    return heap_caps_calloc(n, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

inline void RodakFree(void* ptr) {
    heap_caps_free(ptr);
}

#else

inline bool RodakHasPsram() {
#if defined(ESP_PLATFORM)
    return true;
#else
    return RODAK_HAS_SPIRAM != 0;
#endif
}

#if defined(MALLOC_CAP_SPIRAM) && defined(MALLOC_CAP_INTERNAL) && defined(MALLOC_CAP_8BIT)
inline uint32_t RodakTaskStackCaps() {
    return SelectRodakPreferPsramCaps(RodakHasPsram(),
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
                                      MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}
#endif

inline void* RodakMallocPreferPsram(size_t size) {
    if (size == 0) {
        return nullptr;
    }
    return std::malloc(size);
}

inline void* RodakCallocPreferPsram(size_t n, size_t size) {
    if (n == 0 || size == 0 || size > (SIZE_MAX / n)) {
        return nullptr;
    }
    return std::calloc(n, size);
}

inline void RodakFree(void* ptr) {
    std::free(ptr);
}

#endif

}  // namespace rodakos
