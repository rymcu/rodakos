#pragma once

#include <freertos/FreeRTOS.h>
#include <mutex>
#include "host_runtime.h"

using SemaphoreHandle_t = std::mutex*;
inline SemaphoreHandle_t xSemaphoreCreateMutex() { return new std::mutex; }
inline BaseType_t xSemaphoreTake(SemaphoreHandle_t semaphore, TickType_t ticks) {
    // A zero timeout is a non-waiting try, as on FreeRTOS; every other timeout blocks.
    if (ticks == 0) return semaphore->try_lock() ? pdTRUE : pdFALSE;
    semaphore->lock();
    return pdTRUE;
}
inline BaseType_t xSemaphoreGive(SemaphoreHandle_t semaphore) {
    semaphore->unlock();
    rodakos_test::AfterSemaphoreGive();
    return pdTRUE;
}
inline void vSemaphoreDelete(SemaphoreHandle_t semaphore) { delete semaphore; }
