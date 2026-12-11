#include "factory_reset.h"

#include <esp_err.h>
#include <esp_log.h>
#include <nvs.h>
#include <nvs_flash.h>

namespace {
constexpr const char* TAG = "FactoryReset";
// Shares the namespace of the USB MSC one-shot request; both are early-boot gates.
constexpr const char* kNamespace = "startup";
constexpr const char* kKey = "factory_reset";
}  // namespace

bool RequestFactoryResetOnNextBoot() {
    nvs_handle_t handle = 0;
    esp_err_t ret = nvs_open(kNamespace, NVS_READWRITE, &handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Open NVS for factory reset request failed: %s", esp_err_to_name(ret));
        return false;
    }
    ret = nvs_set_u8(handle, kKey, 1);
    if (ret == ESP_OK) {
        ret = nvs_commit(handle);
    }
    nvs_close(handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Store factory reset request failed: %s", esp_err_to_name(ret));
        return false;
    }
    ESP_LOGW(TAG, "Factory reset requested for next boot");
    return true;
}

void RunPendingFactoryReset() {
    nvs_handle_t handle = 0;
    if (nvs_open(kNamespace, NVS_READONLY, &handle) != ESP_OK) {
        return;
    }
    uint8_t requested = 0;
    const esp_err_t ret = nvs_get_u8(handle, kKey, &requested);
    nvs_close(handle);
    if (ret != ESP_OK || requested == 0) {
        return;
    }

    // The request lives inside the partition being erased. A power cut before the erase
    // completes leaves it in place, so the next boot erases again.
    ESP_LOGW(TAG, "Erasing default NVS partition for factory reset");
    const esp_err_t erase_ret = nvs_flash_erase();
    if (erase_ret == ESP_OK) {
        ESP_LOGW(TAG, "Factory reset complete");
    } else {
        // No restart here: a flash fault would otherwise become a reboot loop. A request that
        // survived the failed erase is retried on the next boot.
        ESP_LOGE(TAG, "Factory reset erase failed: %s", esp_err_to_name(erase_ret));
    }
    // nvs_flash_erase() deinitialises the partition even when the erase itself fails.
    esp_err_t init_ret = nvs_flash_init();
    if (init_ret == ESP_ERR_NVS_NO_FREE_PAGES || init_ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        init_ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(init_ret);
}
