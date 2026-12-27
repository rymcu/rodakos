#include "apps/built_in_apps.h"
#include "miniapp/miniapp_package.h"
#include "miniapp/miniapp_phone_app.h"
#include "miniapp/miniapp_sandbox.h"
#include "miniapp/miniapp_wasm_validator.h"
#include "phone_os/phone_app_registry.h"

#include <esp_log.h>

#include <string>

namespace {
constexpr const char* TAG = "MiniAppProbe";
}  // namespace

extern "C" void app_main(void) {
    PhoneAppRegistry registry;
    RegisterRodakBuiltInApps(registry);
    const bool registry_ok = registry.Finalize();

    std::string contract_err;
    const bool broker_ok = rodakos::MiniAppCapabilityBroker::SelfCheckContract(contract_err);

    rodakos::VerifiedMiniAppPackage pkg;
    std::string verify_err;
    const bool empty_rejected = !rodakos::VerifyMiniAppPackage({}, "", "", pkg, verify_err);

    rodakos::MiniAppSandbox sandbox;
    std::string launch_err;
    const bool null_host_rejected =
        !sandbox.LaunchFromSignedBundle({}, {}, nullptr, launch_err);
    sandbox.RequestEscapeTerminate();

    rodakos::MiniAppPhoneApp phone_app({}, {});
    phone_app.OnAsyncEscapeRequested();

    ESP_LOGI(TAG,
             "MiniApp probe linked: apps=%u broker=%d gate=%d launch_gate=%d state=%d",
             static_cast<unsigned>(registry.apps().size()),
             static_cast<int>(registry_ok && broker_ok),
             static_cast<int>(empty_rejected),
             static_cast<int>(null_host_rejected),
             static_cast<int>(phone_app.sandbox().state()));
}
