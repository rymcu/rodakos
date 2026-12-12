#include "rodakos_compose_generated.h"
#include "standard_product_runtime.h"

namespace {
constexpr rodak::UserAppDescriptor kPsramSensorNodeApp{
    .app_name = "esp32s3_devkitc_psram_node",
};
}  // namespace

extern "C" void app_main(void) {
    (void)rodak::RunStandardProduct(kPsramSensorNodeApp, nullptr,
                                    rodak::generated::ComposeStandard,
                                    rodak::generated::GetProductSpec());
}
