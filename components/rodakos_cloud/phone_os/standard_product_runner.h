#pragma once

#include "phone_os/product_stage_runner.h"
#include "phone_os/user_app.h"
#include "phone_os/user_app_runtime.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace rodak {

struct StandardCapabilitiesSpec {
    bool status_led = false;
    bool temp_humidity_sensor = false;
    bool board_buttons = false;
    bool compact_display = false;
    bool battery = false;
    bool relay_actuator = false;
    bool sd_storage = false;
    bool audio_output = false;
    bool motion_sensor = false;
};

struct StandardProductSpec {
    const char* product_name = "";
    const char* board_name = "";
    const char* profile = "headless-aiot";
    const char* ota_mode = "direct-ab";
    const char* product_key = "";
    const char* device_name = "";
    std::span<const char* const> stage_a_features{};
    StandardCapabilitiesSpec capabilities{};
};

struct StandardCtx;

// Injectable topological composition steps so generated rodakos_compose_generated.cc compiles
// identically in ESP-IDF firmware and pure C++ host unit tests without SDK #ifdefs.
struct StandardComposeOps {
    bool (*init_cloud_config)(StandardCtx& ctx) = nullptr;
    bool (*init_wifi)(StandardCtx& ctx) = nullptr;
    bool (*init_light)(StandardCtx& ctx) = nullptr;
    bool (*init_status_led)(StandardCtx& ctx) = nullptr;
    bool (*init_temp_humidity_sensor)(StandardCtx& ctx) = nullptr;
    bool (*init_actuator_hub)(StandardCtx& ctx) = nullptr;
    bool (*init_sd_storage)(StandardCtx& ctx) = nullptr;
    bool (*init_audio_output)(StandardCtx& ctx) = nullptr;
    bool (*init_motion_sensor)(StandardCtx& ctx) = nullptr;
    bool (*init_ota_direct_ab)(StandardCtx& ctx) = nullptr;
    bool (*init_unified_mqtt)(StandardCtx& ctx) = nullptr;
    bool (*init_board_buttons)(StandardCtx& ctx) = nullptr;
    bool (*init_lan_onboarding)(StandardCtx& ctx) = nullptr;
    bool (*init_serial_provisioning)(StandardCtx& ctx) = nullptr;
    bool (*bind_user_app_runtime)(StandardCtx& ctx) = nullptr;
};

struct StandardCtx {
    static constexpr size_t kMaxExposedServices = 16;

    const StandardProductSpec* spec = nullptr;
    const StandardComposeOps* ops = nullptr;
    void* runtime_state = nullptr;
    ProductContext* boot_ctx = nullptr;

    std::array<UserServiceEntry, kMaxExposedServices> services{};
    size_t service_count = 0;

    bool RegisterService(std::string_view name, void* instance) {
        if (name.empty() || instance == nullptr || service_count >= services.size()) {
            return false;
        }
        services[service_count++] = UserServiceEntry{name, instance};
        return true;
    }

    std::span<const UserServiceEntry> registered_services() const {
        return {services.data(), service_count};
    }
};

struct StandardDisplayHooks {
    void* context = nullptr;
    // Stage 5 display bring-up hook for hybrid compact-display products (e.g. SPI ST7789 + LVGL).
    bool (*init_display)(void* context, ProductContext& boot_ctx) = nullptr;
    // Optional UI refresh hook called on app_main during periodic ticks or after events.
    void (*on_tick)(void* context, int64_t now_us) = nullptr;
};

using ComposeStandardFn = bool (*)(StandardCtx& ctx);

}  // namespace rodak

namespace rodakos {
using rodak::ComposeStandardFn;
using rodak::StandardCapabilitiesSpec;
using rodak::StandardComposeOps;
using rodak::StandardCtx;
using rodak::StandardDisplayHooks;
using rodak::StandardProductSpec;
}  // namespace rodakos
