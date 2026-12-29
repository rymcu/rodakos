#pragma once
#include "FreeRTOS.h"
inline TimerHandle_t xTimerCreate(const char*, TickType_t, int, void*, void (*)(TimerHandle_t)) { return nullptr; }
inline void* pvTimerGetTimerID(TimerHandle_t) { return nullptr; }
inline int xTimerChangePeriod(TimerHandle_t, TickType_t, TickType_t) { return pdFAIL; }
inline int xTimerStop(TimerHandle_t, TickType_t) { return pdPASS; }
