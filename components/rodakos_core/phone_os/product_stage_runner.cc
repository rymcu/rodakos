#include "phone_os/product_stage_runner.h"

#if defined(ESP_PLATFORM) && defined(IDF_VER)
#include "factory_reset.h"
#include "phone_os/crash_record.h"
#include "phone_os/time_service.h"
#include "rodakos_adapters/wifi_adapter.h"
#include "rodakos_adapters/wifi_config.h"

#include <esp_board_manager.h>
#include <esp_err.h>
#include <esp_log.h>
#include <nvs_flash.h>

#include <string>
#endif

namespace rodak {
namespace {

#if defined(ESP_PLATFORM) && defined(IDF_VER)
constexpr const char* TAG = "RodakOS";

bool DeviceInitNvsAndFactoryReset(void*) {
    InitBootCrashRecord();
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    RunPendingFactoryReset();
    return true;
}

bool DeviceInitBoardManager(void*) {
    ESP_ERROR_CHECK(esp_board_manager_init());
    ESP_LOGI(TAG, "Board manager initialized");
    return true;
}

void DeviceDefaultAutoConnectWifi(void*, void* raw_wifi) {
    auto* wifi = static_cast<WiFiAdapter*>(raw_wifi);
    if (wifi == nullptr) {
        return;
    }
    WiFiConfig wifi_config;
    std::string saved_ssid;
    std::string saved_password;
    if (wifi_config.LoadCredentials(saved_ssid, saved_password)) {
        ESP_LOGI(TAG, "Auto-connecting to saved WiFi: %s", saved_ssid.c_str());
        wifi->Connect(saved_ssid, saved_password, [](WiFiStatus status) {
            if (status == WiFiStatus::kConnected) {
                ESP_LOGI(TAG, "Auto-connect successful");
                ::TimeServiceStartSavedSync();
            } else {
                ESP_LOGW(TAG, "Auto-connect failed");
            }
        });
    }
}

void DeviceOnBootReady(void*) {
    ESP_LOGI(TAG, "RodakOS started successfully");
}

void DeviceOnSystemWarning(void*, const char* message) {
    if (message != nullptr) {
        ESP_LOGW(TAG, "%s", message);
    }
}

ProductSystemOps MakeDeviceDefaultSystemOps() {
    ProductSystemOps ops{};
    ops.init_nvs_and_factory_reset = DeviceInitNvsAndFactoryReset;
    ops.init_board_manager = DeviceInitBoardManager;
    ops.default_auto_connect_wifi = DeviceDefaultAutoConnectWifi;
    ops.on_boot_ready = DeviceOnBootReady;
    ops.on_system_warning = DeviceOnSystemWarning;
    return ops;
}

const ProductSystemOps kDefaultSystemOps = MakeDeviceDefaultSystemOps();
#else
const ProductSystemOps kDefaultSystemOps{};
#endif

void EnterStage(const ProductSystemOps& ops, BootStage stage) {
    if (ops.on_stage_enter != nullptr) {
        ops.on_stage_enter(ops.context, stage);
    }
}

void WarnSystem(const ProductSystemOps& ops, const char* message) {
    if (ops.on_system_warning != nullptr) {
        ops.on_system_warning(ops.context, message);
    }
}

}  // namespace

const char* BootStageName(BootStage stage) {
    switch (stage) {
        case BootStage::kNvsAndFactoryReset:
            return "nvs_and_factory_reset";
        case BootStage::kEarlyGate:
            return "early_gate";
        case BootStage::kShapeHeap:
            return "shape_heap";
        case BootStage::kBoardManagerInit:
            return "board_manager_init";
        case BootStage::kDisplay:
            return "display";
        case BootStage::kCompose:
            return "compose";
        case BootStage::kStart:
            return "start";
        case BootStage::kSystemTransport:
            return "system_transport";
        case BootStage::kPostTransport:
            return "post_transport";
        case BootStage::kOtaConfirm:
            return "ota_confirm";
        case BootStage::kWifiAutoConnect:
            return "wifi_auto_connect";
        case BootStage::kMainLoop:
            return "main_loop";
    }
    return "unknown";
}

BootOutcome Run(const ProductHooks& hooks, const ProductSystemOps* custom_ops) {
    const ProductSystemOps& ops = custom_ops != nullptr ? *custom_ops : kDefaultSystemOps;

    // 1. NVS init -> RunPendingFactoryReset()
    EnterStage(ops, BootStage::kNvsAndFactoryReset);
    if (ops.init_nvs_and_factory_reset != nullptr &&
        !ops.init_nvs_and_factory_reset(ops.context)) {
        return BootOutcome::kAbortedAtSystemInit;
    }

    // 2. hooks.early_gate() (e.g. BigSmart USB MSC boot gate; may halt startup)
    EnterStage(ops, BootStage::kEarlyGate);
    if (hooks.early_gate != nullptr &&
        hooks.early_gate(hooks.user_state) == EarlyGateOutcome::kHalted) {
        return BootOutcome::kHaltedAtEarlyGate;
    }

    // 3. hooks.shape_heap() (interrupt line warming + shared GPIO ISR table reservation)
    EnterStage(ops, BootStage::kShapeHeap);
    if (hooks.shape_heap != nullptr) {
        hooks.shape_heap(hooks.user_state);
    }

    // 4. esp_board_manager_init()
    EnterStage(ops, BootStage::kBoardManagerInit);
    if (ops.init_board_manager != nullptr && !ops.init_board_manager(ops.context)) {
        return BootOutcome::kAbortedAtSystemInit;
    }

    ProductContext ctx{};
    ctx.user_state = hooks.user_state;

    // 5. hooks.display(ctx) (optional UI/LVGL/touch/fonts/backlight bring-up)
    EnterStage(ops, BootStage::kDisplay);
    if (hooks.display != nullptr && !hooks.display(ctx)) {
        return BootOutcome::kAbortedAtDisplay;
    }

    // 6. hooks.compose(ctx) (plain C++ construction + compile-time reference DI)
    EnterStage(ops, BootStage::kCompose);
    if (hooks.compose != nullptr && !hooks.compose(ctx)) {
        return BootOutcome::kAbortedAtCompose;
    }

    // 7. hooks.start(ctx) (lightweight resident services or UI shell start)
    EnterStage(ops, BootStage::kStart);
    if (hooks.start != nullptr && !hooks.start(ctx)) {
        return BootOutcome::kAbortedAtStart;
    }

    // 8. [System] Serial provisioning + UnifiedMqttService::Start()
    // Reserves the internal MQTT worker stack before heavy post-transport services fragment SRAM.
    EnterStage(ops, BootStage::kSystemTransport);
    if (ctx.start_serial_provisioning != nullptr &&
        !ctx.start_serial_provisioning(ctx.serial_provisioning_ctx)) {
        WarnSystem(ops, "Serial provisioning service failed to start");
    }
    if (ctx.start_mqtt != nullptr && !ctx.start_mqtt(ctx.mqtt_ctx)) {
        WarnSystem(ops, "Unified MQTT service failed to start");
    }

    // 9. hooks.post_transport(ctx) (e.g. BigSmart Inbox + VoiceWakeService after MQTT reservation)
    EnterStage(ops, BootStage::kPostTransport);
    if (hooks.post_transport != nullptr && !hooks.post_transport(ctx)) {
        return BootOutcome::kAbortedAtPostTransport;
    }

    // 10. [System] OtaUpdateService::ConfirmRunningImage()
    EnterStage(ops, BootStage::kOtaConfirm);
    const bool healthy_for_confirm =
        ctx.confirm_health_predicate == nullptr ||
        ctx.confirm_health_predicate(ctx.health_predicate_ctx);
    if (healthy_for_confirm && ctx.confirm_running_image != nullptr) {
        if (!ctx.confirm_running_image(ctx.ota_ctx)) {
            WarnSystem(ops, "Local boot confirmation did not complete");
        }
    } else if (!healthy_for_confirm) {
        WarnSystem(ops, "Local boot confirmation skipped by product health predicate");
    }

    // 11. [System] Wi-Fi auto-connect
    EnterStage(ops, BootStage::kWifiAutoConnect);
#if defined(ESP_PLATFORM) && defined(IDF_VER)
    if (auto* wifi = static_cast<WiFiAdapter*>(ctx.wifi_adapter)) {
        wifi->SetRollbackIPCallback([]() { ::TimeServiceStartSavedSync(); });
    }
#endif
    if (ctx.auto_connect_wifi != nullptr) {
        ctx.auto_connect_wifi(ctx.wifi_connect_ctx);
    } else if (ops.default_auto_connect_wifi != nullptr) {
        ops.default_auto_connect_wifi(ops.context, ctx.wifi_adapter);
    }
    if (ops.on_boot_ready != nullptr) {
        ops.on_boot_ready(ops.context);
    }

    // 12. [System] Main task event pump loop
    EnterStage(ops, BootStage::kMainLoop);
    if (ctx.run_main_loop != nullptr) {
        ctx.run_main_loop(ctx.main_loop_ctx);
    }

    return BootOutcome::kCompleted;
}

}  // namespace rodak
