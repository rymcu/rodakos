#pragma once
#include "../../../task_retirement/fakes/freertos/task.h"
#ifdef __cplusplus
extern "C" {
#endif
// Host ticks are milliseconds plus a test-controlled offset, so wrap can be exercised.
TickType_t xTaskGetTickCount(void);
#ifdef __cplusplus
}
#endif
