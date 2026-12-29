#pragma once
using esp_err_t = int;
constexpr int ESP_OK = 0;
constexpr int ESP_FAIL = -1;
constexpr int ESP_ERR_NO_MEM = 0x101;
constexpr int ESP_ERR_INVALID_ARG = 0x102;
constexpr int ESP_ERR_NVS_NOT_FOUND = 0x1102;
inline const char* esp_err_to_name(int code) { return code == ESP_OK ? "OK" : "Simulator"; }
