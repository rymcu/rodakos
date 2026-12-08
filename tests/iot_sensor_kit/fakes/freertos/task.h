#pragma once

#include "host_sdk.h"

inline int xTaskCreatePinnedToCore(TaskFunction_t fn,
                                   const char* name,
                                   uint32_t stack,
                                   void* arg,
                                   uint32_t priority,
                                   TaskHandle_t* handle,
                                   int) {
    return xTaskCreate(fn, name, stack, arg, priority, handle);
}
