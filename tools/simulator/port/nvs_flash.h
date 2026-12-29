#pragma once
#include "esp_err.h"
#include <cstdint>
#include <string>

using nvs_handle_t = const std::string*;
constexpr int ESP_ERR_NVS_TYPE_MISMATCH = 0x1103;
constexpr int ESP_ERR_NVS_REMOVE_FAILED = 0x1108;
enum nvs_open_mode_t { NVS_READONLY, NVS_READWRITE };
struct nvs_stats_t { size_t used_entries, free_entries, available_entries; };
inline esp_err_t nvs_get_stats(const char*, nvs_stats_t*) { return ESP_OK; }
inline esp_err_t nvs_commit(nvs_handle_t) { return ESP_OK; }
inline void nvs_close(nvs_handle_t) {}
esp_err_t nvs_open(const char*, nvs_open_mode_t, nvs_handle_t*);
esp_err_t nvs_get_i32(nvs_handle_t, const char*, int32_t*);
esp_err_t nvs_set_i32(nvs_handle_t, const char*, int32_t);
esp_err_t nvs_get_u8(nvs_handle_t, const char*, uint8_t*);
esp_err_t nvs_set_u8(nvs_handle_t, const char*, uint8_t);
esp_err_t nvs_get_str(nvs_handle_t, const char*, char*, size_t*);
esp_err_t nvs_set_str(nvs_handle_t, const char*, const char*);
