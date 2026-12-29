#pragma once
#include <cstdlib>
#include "esp_err.h"
inline void jpeg_free_align(void* ptr) { std::free(ptr); }
