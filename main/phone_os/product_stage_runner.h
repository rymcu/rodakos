#pragma once

#include <cstddef>
#include <cstdint>

namespace rodak {

// Fixed 12-stage boot sequence defined in Architecture V2 Blueprint section 4.1.
enum class BootStage : uint8_t {
    kNvsAndFactoryReset = 1,
    kEarlyGate = 2,
    kShapeHeap = 3,
    kBoardManagerInit = 4,
    kDisplay = 5,
    kCompose = 6,
    kStart = 7,
    kSystemTransport = 8,
    kPostTransport = 9,
    kOtaConfirm = 10,
    kWifiAutoConnect = 11,
    kMainLoop = 12,
};

const char* BootStageName(BootStage stage);

enum class EarlyGateOutcome : uint8_t {
    kContinue = 0,
    kHalted = 1,
};

enum class BootOutcome : uint8_t {
    kCompleted = 0,
    kHaltedAtEarlyGate = 1,
    kAbortedAtSystemInit = 2,
    kAbortedAtDisplay = 3,
    kAbortedAtCompose = 4,
    kAbortedAtStart = 5,
    kAbortedAtPostTransport = 6,
};

// Populated by product hooks (primarily hooks.compose) to bind system-owned stages 8, 10, 11, 12.
struct ProductContext {
    void* user_state = nullptr;
    void* wifi_adapter = nullptr;

    void* serial_provisioning_ctx = nullptr;
    bool (*start_serial_provisioning)(void* ctx) = nullptr;

    void* mqtt_ctx = nullptr;
    bool (*start_mqtt)(void* ctx) = nullptr;

    void* ota_ctx = nullptr;
    bool (*confirm_running_image)(void* ctx) = nullptr;

    // Optional product-supplied health gate checked right before Stage 10 OTA confirmation.
    // Sensor probe failures do not block confirmation unless a product installs a predicate here.
    void* health_predicate_ctx = nullptr;
    bool (*confirm_health_predicate)(void* ctx) = nullptr;

    // Optional override for Stage 11 Wi-Fi auto-connect; falls back to system default when null.
    void* wifi_connect_ctx = nullptr;
    void (*auto_connect_wifi)(void* ctx) = nullptr;

    void* main_loop_ctx = nullptr;
    void (*run_main_loop)(void* ctx) = nullptr;
};

struct ProductHooks {
    void* user_state = nullptr;
    EarlyGateOutcome (*early_gate)(void* user_state) = nullptr;
    void (*shape_heap)(void* user_state) = nullptr;
    bool (*display)(ProductContext& ctx) = nullptr;
    bool (*compose)(ProductContext& ctx) = nullptr;
    bool (*start)(ProductContext& ctx) = nullptr;
    bool (*post_transport)(ProductContext& ctx) = nullptr;
};

// Injectable platform primitives so host unit tests exercise the exact 12-stage runner without SDKs.
struct ProductSystemOps {
    void* context = nullptr;
    void (*on_stage_enter)(void* context, BootStage stage) = nullptr;
    bool (*init_nvs_and_factory_reset)(void* context) = nullptr;
    bool (*init_board_manager)(void* context) = nullptr;
    void (*default_auto_connect_wifi)(void* context, void* wifi_adapter) = nullptr;
    void (*on_boot_ready)(void* context) = nullptr;
    void (*on_system_warning)(void* context, const char* message) = nullptr;
};

BootOutcome Run(const ProductHooks& hooks, const ProductSystemOps* system_ops = nullptr);

}  // namespace rodak

namespace rodakos {
using rodak::BootOutcome;
using rodak::BootStage;
using rodak::BootStageName;
using rodak::EarlyGateOutcome;
using rodak::ProductContext;
using rodak::ProductHooks;
using rodak::ProductSystemOps;
}  // namespace rodakos
