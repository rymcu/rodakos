#include "nvs_flash.h"
#include "sim_board.h"

#include <cstring>
#include <map>
#include <variant>

namespace {
using Value = std::variant<std::string, int32_t, uint8_t>;
std::map<std::string, std::map<std::string, Value>> storage;

template<typename T>
int Read(nvs_handle_t handle, const char* key, T* out) {
    auto& values = storage.at(*handle);
    const auto it = values.find(key);
    if (it == values.end()) return ESP_ERR_NVS_NOT_FOUND;
    const auto* value = std::get_if<T>(&it->second);
    if (value == nullptr) return ESP_ERR_NVS_TYPE_MISMATCH;
    *out = *value;
    return ESP_OK;
}
}  // namespace

void simulator::EraseSettings() { storage.clear(); }

int nvs_open(const char* name, nvs_open_mode_t, nvs_handle_t* out) {
    *out = &storage.try_emplace(name).first->first;
    return ESP_OK;
}

int nvs_get_i32(nvs_handle_t ns_, const char* key, int32_t* out) { return Read(ns_, key, out); }
int nvs_get_u8(nvs_handle_t ns_, const char* key, uint8_t* out) { return Read(ns_, key, out); }

int nvs_get_str(nvs_handle_t handle, const char* key, char* out, size_t* size) {
    std::string text;
    const int err = Read(handle, key, &text);
    if (err != ESP_OK) return err;
    if (out != nullptr && *size <= text.size()) return ESP_ERR_NO_MEM;
    *size = text.size() + 1;
    if (out != nullptr) std::memcpy(out, text.c_str(), *size);
    return ESP_OK;
}

int nvs_set_i32(nvs_handle_t handle, const char* key, int32_t value) {
    storage.at(*handle)[key] = value;
    return ESP_OK;
}
int nvs_set_u8(nvs_handle_t handle, const char* key, uint8_t value) {
    storage.at(*handle)[key] = value;
    return ESP_OK;
}
int nvs_set_str(nvs_handle_t handle, const char* key, const char* value) {
    storage.at(*handle)[key] = std::string(value);
    return ESP_OK;
}
