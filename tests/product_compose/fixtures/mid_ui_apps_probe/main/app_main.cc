// CI-only link probe for the ui+apps recipe without appearance, motion, voice, camera, storage,
// usb_msc or audio. It is not a product and is never flashed: it fills an in-memory registry from
// the built-in app list and logs the result, without creating an app or touching any device.
#include <esp_log.h>

#include "apps/built_in_apps.h"
#include "phone_os/phone_app_registry.h"

namespace {
constexpr const char* TAG = "MidUiAppsProbe";
}  // namespace

extern "C" void app_main(void) {
    PhoneAppRegistry registry;
    RegisterRodakBuiltInApps(registry);
    const bool valid = registry.Finalize();
    ESP_LOGI(TAG, "registry apps=%u valid=%d", static_cast<unsigned>(registry.apps().size()),
             valid ? 1 : 0);
}
