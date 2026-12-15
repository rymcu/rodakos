#pragma once

#include "env_display_app.h"
#include "phone_os/standard_product_runner.h"
#include "standard_product_runtime.h"

namespace rodak::env_display {

class EnvDisplayUiController {
public:
    explicit EnvDisplayUiController(EnvDisplayAppState& app_state) : app_state_(app_state) {}

    bool InitStage(ProductContext& boot_ctx);
    void OnTick(int64_t now_us);

    static bool InitStageThunk(void* ctx, ProductContext& boot_ctx) {
        return static_cast<EnvDisplayUiController*>(ctx)->InitStage(boot_ctx);
    }
    static void OnTickThunk(void* ctx, int64_t now_us) {
        static_cast<EnvDisplayUiController*>(ctx)->OnTick(now_us);
    }

    CompactDisplayState display_state() const { return session_.state(); }

private:
    // Ordered so the static controller packs into 12 B on 32-bit targets.
    EnvDisplayAppState& app_state_;
    uint32_t last_rendered_revision_ = 0;
    CompactDisplaySession session_;
    uint8_t applied_backlight_percent_ = 0;
};

}  // namespace rodak::env_display
