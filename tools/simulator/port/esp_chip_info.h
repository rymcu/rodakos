#pragma once
struct esp_chip_info_t { unsigned revision = 2; unsigned cores = 2; };
inline void esp_chip_info(esp_chip_info_t*) {}
