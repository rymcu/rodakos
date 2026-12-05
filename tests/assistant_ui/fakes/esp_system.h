#pragma once
#include <cstdlib>
// No case may reach a restart; aborting makes an unexpected one fail loudly.
[[noreturn]] inline void esp_restart() { std::abort(); }
