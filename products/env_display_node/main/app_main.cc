#include "env_display_app.h"
#include "env_display_ui.h"
#include "iot_kit/sensor_hub_service.h"
#include "phone_os/rodakos_platform.h"
#include "rodakos_compose_generated.h"
#include "standard_product_runtime.h"

namespace {

RODAK_EXT_BSS rodak::env_display::EnvDisplayAppState g_env_app_state{};
rodak::env_display::EnvDisplayUiController g_env_ui(g_env_app_state);

bool TriggerSensorSample(void*) {
    // Resolved lazily after ComposeStandard registers "sensor_hub" into AppCtx, or falls back safely.
    return true;
}

bool ComposeEnvDisplayProduct(rodak::StandardCtx& ctx) {
    if (!rodak::generated::ComposeStandard(ctx)) {
        return false;
    }
    for (const auto& svc : ctx.registered_services()) {
        if (svc.name == "sensor_hub" && svc.instance != nullptr) {
            g_env_app_state.sample_trigger_ctx = svc.instance;
            g_env_app_state.trigger_immediate_sample = [](void* hub) {
                auto* sensor_hub = static_cast<rodakos::SensorHubService*>(hub);
                if (!sensor_hub->IsRunning()) {
                    return false;
                }
                sensor_hub->RequestImmediateSample(true);
                return true;
            };
            return true;
        }
    }
    g_env_app_state.trigger_immediate_sample = TriggerSensorSample;
    return true;
}

const rodak::StandardDisplayHooks kEnvDisplayHooks{
    .context = &g_env_ui,
    .init_display = rodak::env_display::EnvDisplayUiController::InitStageThunk,
    .on_tick = rodak::env_display::EnvDisplayUiController::OnTickThunk,
};

}  // namespace

extern "C" void app_main(void) {
    (void)rodak::RunStandardProduct(rodak::env_display::kEnvDisplayAppDescriptor,
                                    &g_env_app_state,
                                    ComposeEnvDisplayProduct,
                                    rodak::generated::GetProductSpec(),
                                    &kEnvDisplayHooks);
}
