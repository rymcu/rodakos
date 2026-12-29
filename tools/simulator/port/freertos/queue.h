#pragma once
#include "FreeRTOS.h"
inline QueueHandle_t xQueueCreate(unsigned, unsigned) {
    static int token;
    return &token;
}
inline void vQueueDelete(QueueHandle_t) {}
inline int xQueueSend(QueueHandle_t, const void*, TickType_t) { return pdFAIL; }
inline int xQueueReceive(QueueHandle_t, void*, TickType_t) { return pdFAIL; }
