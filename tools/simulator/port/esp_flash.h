#pragma once
#include <cstdint>
inline int esp_flash_get_size(void*, uint32_t* size) {
    *size = 16 * 1024 * 1024;
    return 0;
}
