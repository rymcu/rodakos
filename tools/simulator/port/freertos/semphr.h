#pragma once
#include "FreeRTOS.h"

inline SemaphoreHandle_t xSemaphoreCreateMutexWithCaps(unsigned) {
    static int token;
    return &token;
}
inline int xSemaphoreTake(SemaphoreHandle_t, TickType_t) { return pdTRUE; }
inline int xSemaphoreGive(SemaphoreHandle_t) { return pdTRUE; }
inline SemaphoreHandle_t xSemaphoreCreateMutex() { return xSemaphoreCreateMutexWithCaps(0); }
inline void vSemaphoreDelete(SemaphoreHandle_t) {}
