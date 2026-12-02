#pragma once
#include "../../../task_retirement/fakes/freertos/portmacro.h"
// Same shared critical section, plus a per-thread depth so the host tick model can
// tell whether a tick read happens inside the queue's critical section.
#ifdef __cplusplus
extern "C" {
#endif
void swq_host_enter_critical(portMUX_TYPE* mux);
void swq_host_exit_critical(portMUX_TYPE* mux);
#ifdef __cplusplus
}
#endif
#undef portENTER_CRITICAL
#undef portEXIT_CRITICAL
#define portENTER_CRITICAL(mux) swq_host_enter_critical(mux)
#define portEXIT_CRITICAL(mux) swq_host_exit_critical(mux)
