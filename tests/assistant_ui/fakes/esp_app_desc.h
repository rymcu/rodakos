#pragma once
typedef struct {
    char version[32];
} esp_app_desc_t;
inline const esp_app_desc_t* esp_app_get_description() {
    static const esp_app_desc_t desc = {"0.0.0-host"};
    return &desc;
}
