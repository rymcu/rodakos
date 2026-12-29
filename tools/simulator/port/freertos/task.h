#pragma once
#include "FreeRTOS.h"

int xTaskCreate(TaskFunction_t fn, const char* name, uint32_t, void* ctx, unsigned, TaskHandle_t* out);
inline int xTaskCreateWithCaps(TaskFunction_t fn, const char* name, uint32_t size, void* ctx,
                               unsigned priority, TaskHandle_t* out, unsigned) {
    return xTaskCreate(fn, name, size, ctx, priority, out);
}
inline int xTaskCreatePinnedToCore(TaskFunction_t fn, const char* name, uint32_t size, void* ctx,
                                   unsigned priority, TaskHandle_t* out, int) {
    return xTaskCreate(fn, name, size, ctx, priority, out);
}
inline void vTaskDelete(TaskHandle_t) {}
inline void vTaskDeleteWithCaps(TaskHandle_t) {}
void vTaskDelay(TickType_t);
inline TickType_t xTaskGetTickCount() { return 0; }
inline void vTaskDelayUntil(TickType_t*, TickType_t) {}
// SD probes park themselves forever after publishing. Return to our single-threaded
// dispatcher instead, and let the production LVGL reaper observe the parked state.
#define vTaskSuspend(self) return
inline int xPortGetCoreID() { return 0; }
inline TaskHandle_t xTaskGetCurrentTaskHandle() { return nullptr; }
enum eTaskState { eSuspended, eDeleted };
inline eTaskState eTaskGetState(TaskHandle_t) { return eSuspended; }
