#pragma once
#include "esp_heap_caps.h"
#include <cstdint>

using BaseType_t = int;
using UBaseType_t = unsigned;
using TickType_t = uint32_t;
using TaskHandle_t = void*;
using TaskFunction_t = void (*)(void*);
using SemaphoreHandle_t = void*;
using QueueHandle_t = void*;
using TimerHandle_t = void*;
using portMUX_TYPE = int;
using StaticSemaphore_t = int;
#define portMUX_INITIALIZE(x) (*(x) = 0)
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(x) ((void)(x))
#define portEXIT_CRITICAL(x) ((void)(x))
constexpr BaseType_t pdPASS = 1;
constexpr BaseType_t pdFAIL = 0;
constexpr BaseType_t pdTRUE = 1;
constexpr BaseType_t pdFALSE = 0;
constexpr TickType_t portMAX_DELAY = UINT32_MAX;
constexpr TickType_t pdMS_TO_TICKS(uint32_t ms) { return ms; }
