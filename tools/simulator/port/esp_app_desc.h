#pragma once
struct esp_app_desc_t {
    char version[32] = "Simulator";
    char project_name[32] = "RodakOS";
    char time[16] = "10:08:00";
    char date[16] = "Dec 29 2026";
};
inline const esp_app_desc_t* esp_app_get_description() {
    static const esp_app_desc_t descriptor{};
    return &descriptor;
}
