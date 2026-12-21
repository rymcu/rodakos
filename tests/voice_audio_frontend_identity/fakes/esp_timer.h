#pragma once
#include "observation_control.h"
namespace rodakos_test {
inline thread_local int64_t timer_read_step_us = 0;
}
inline int64_t esp_timer_get_time() {
    if (rodakos_test::timer_read_step_us)
        rodakos_test::afe_observation::AdvanceUs(rodakos_test::timer_read_step_us);
    return rodakos_test::afe_observation::NowUs();
}
