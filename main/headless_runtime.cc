#include "headless_runtime.h"

#include "phone_os/board_identity.h"
#include "standard_product_runtime.h"
#if defined(RODAKOS_QEMU_SMOKE_ACTIVE) && RODAKOS_QEMU_SMOKE_ACTIVE
#include "qemu_smoke_workload.h"
#endif

#include <span>

namespace rodakos {
namespace {

constexpr const char* kHeadlessStageAFeatures[] = {"iot_kit"};
constexpr std::span<const char* const> kHeadlessStageAFeaturesSpan{kHeadlessStageAFeatures};

constexpr BoardIdentity kActiveBoard = CurrentBoardIdentity();

const rodak::StandardProductSpec kDefaultHeadlessSpec{
    .product_name = RODAKOS_BOARD_NAME,
    .board_name = RODAKOS_BOARD_NAME,
    .profile = "headless-aiot",
    .ota_mode = "direct-ab",
    .product_key = kActiveBoard.product_key,
    .device_name = kActiveBoard.device_name,
    .stage_a_features = kHeadlessStageAFeaturesSpan,
    .capabilities = {
        .status_led = true,
        .temp_humidity_sensor = true,
        .board_buttons = true,
        .compact_display = false,
        .battery = false,
        .relay_actuator = false,
    },
};

#if !(defined(RODAKOS_QEMU_SMOKE_ACTIVE) && RODAKOS_QEMU_SMOKE_ACTIVE)
constexpr rodak::UserAppDescriptor kHeadlessDefaultApp{
    .app_name = "headless_default",
};

bool ComposeDefaultHeadless(rodak::StandardCtx& ctx) {
    if (ctx.ops == nullptr) {
        return false;
    }
    ctx.spec = &kDefaultHeadlessSpec;
    return ctx.ops->init_cloud_config != nullptr && ctx.ops->init_cloud_config(ctx) &&
           ctx.ops->init_wifi != nullptr && ctx.ops->init_wifi(ctx) &&
           ctx.ops->init_light != nullptr && ctx.ops->init_light(ctx) &&
           ctx.ops->init_status_led != nullptr && ctx.ops->init_status_led(ctx) &&
           ctx.ops->init_temp_humidity_sensor != nullptr &&
           ctx.ops->init_temp_humidity_sensor(ctx) &&
           ctx.ops->init_ota_direct_ab != nullptr && ctx.ops->init_ota_direct_ab(ctx) &&
           ctx.ops->init_unified_mqtt != nullptr && ctx.ops->init_unified_mqtt(ctx) &&
           ctx.ops->init_board_buttons != nullptr && ctx.ops->init_board_buttons(ctx) &&
           ctx.ops->init_lan_onboarding != nullptr && ctx.ops->init_lan_onboarding(ctx) &&
           ctx.ops->init_serial_provisioning != nullptr &&
           ctx.ops->init_serial_provisioning(ctx) &&
           ctx.ops->bind_user_app_runtime != nullptr && ctx.ops->bind_user_app_runtime(ctx);
}
#endif

}  // namespace

int RunHeadlessRodakOs() {
#if defined(RODAKOS_QEMU_SMOKE_ACTIVE) && RODAKOS_QEMU_SMOKE_ACTIVE
    return RunQemuSmokeHeadlessRodakOs(kDefaultHeadlessSpec);
#else
    return rodak::RunStandardProduct(kHeadlessDefaultApp, nullptr, ComposeDefaultHeadless,
                                     kDefaultHeadlessSpec, nullptr);
#endif
}

}  // namespace rodakos
