#include "headless_runtime.h"

#include "factory_reset.h"
#include "iot_kit/headless_status_led.h"
#include "iot_kit/sensor_hub_mqtt_provider.h"
#include "iot_kit/sensor_hub_service.h"
#include "iot_kit/temp_humidity_i2c_sensor.h"
#include "phone_os/device_cloud_config.h"
#include "phone_os/internal_work_slot.h"
#include "phone_os/lan_onboarding_service.h"
#include "phone_os/light_service.h"
#include "phone_os/ota_update_service.h"
#include "phone_os/serial_provisioning_service.h"
#include "phone_os/task-retirement.h"
#include "phone_os/time_service.h"
#include "phone_os/unified_mqtt_service.h"
#include "rodakos_adapters/board_device_adapter.h"
#include "rodakos_adapters/wifi_adapter.h"
#include "rodakos_adapters/wifi_config.h"

#if __has_include("phone_os/rodakos_platform.h")
#include "phone_os/rodakos_platform.h"
#endif
#if __has_include("phone_os/board_identity.h")
#include "phone_os/board_identity.h"
#endif

#include <driver/gpio.h>
#include <esp_attr.h>
#include <esp_board_manager.h>
#include <esp_err.h>
#include <esp_heap_caps.h>
#include <esp_intr_alloc.h>
#include <esp_log.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <inttypes.h>
#include <nvs_flash.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#ifndef RODAK_EXT_BSS
#if defined(CONFIG_SPIRAM) && CONFIG_SPIRAM
#define RODAK_EXT_BSS EXT_RAM_BSS_ATTR
#else
#define RODAK_EXT_BSS
#endif
#endif

namespace rodakos {
namespace {

constexpr const char* TAG = "RodakOS";
constexpr uint32_t kStatusLedTickMs = 100;
constexpr uint32_t kTicksPerSecond = 1000 / kStatusLedTickMs;
constexpr uint32_t kMainHealthSeconds = 30;
constexpr uint32_t kFactoryResetFlashTicks = 10;

struct HeadlessButtonContext {
    SensorHubService* sensor_hub = nullptr;
    UnifiedMqttService* mqtt = nullptr;
    TaskHandle_t main_task = nullptr;
    std::atomic<bool> factory_reset_requested{false};
};

bool IsBootButtonId(const char* button_id) {
    if (button_id == nullptr || button_id[0] == '\0') {
        return false;
    }
    return std::strcmp(button_id, "boot_button") == 0 || std::strcmp(button_id, "boot") == 0;
}

void OnHeadlessBoardButtonEvent(const char* button_id, BoardButtonEvent event, void* user_data) {
    auto* ctx = static_cast<HeadlessButtonContext*>(user_data);
    if (ctx == nullptr || !IsBootButtonId(button_id)) {
        return;
    }

    if (event == BoardButtonEvent::kSingleClick) {
        ESP_LOGI(TAG, "BOOT button single-click: sampling sensor and publishing telemetry/shadow");
        if (ctx->sensor_hub != nullptr && ctx->sensor_hub->IsRunning()) {
            ctx->sensor_hub->RequestImmediateSample(true);
        } else if (ctx->mqtt != nullptr) {
            ctx->mqtt->RequestTelemetryPublish();
            ctx->mqtt->RequestShadowReport();
        }
        return;
    }

    if (event == BoardButtonEvent::kLongPressStart) {
        bool expected = false;
        if (ctx->factory_reset_requested.compare_exchange_strong(expected, true)) {
            ESP_LOGW(TAG, "BOOT button long-press (5s): scheduling factory reset");
            if (ctx->main_task != nullptr) {
                xTaskNotifyGive(ctx->main_task);
            }
        }
    }
}

bool IsLanOnboardingPairingActive(LanOnboardingPhase phase) {
    return phase == LanOnboardingPhase::kRequesting ||
           phase == LanOnboardingPhase::kShowCode ||
           phase == LanOnboardingPhase::kVerifying;
}

void ExecuteHeadlessFactoryReset(HeadlessStatusLed& status_led) {
    HeadlessStatusSnapshot warning_snapshot{};
    warning_snapshot.factory_reset_warning = true;
    for (uint32_t step = 0; step < kFactoryResetFlashTicks; ++step) {
        status_led.Tick(warning_snapshot, esp_timer_get_time() / 1000);
        vTaskDelay(pdMS_TO_TICKS(kStatusLedTickMs));
    }

    const bool scheduled = RequestFactoryResetOnNextBoot();
    ESP_LOGW(TAG, "Headless factory reset %s; restarting",
             scheduled ? "scheduled for next boot" : "request write failed");
    std::fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_restart();
}

}  // namespace

int RunHeadlessRodakOs() {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    RunPendingFactoryReset();

    ESP_LOGI(TAG, "Starting RodakOS with Board Manager HAL");

    const esp_err_t gpio_isr_ret =
        gpio_install_isr_service(ESP_INTR_FLAG_LOWMED | ESP_INTR_FLAG_IRAM);
    if (gpio_isr_ret != ESP_OK && gpio_isr_ret != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "GPIO ISR service install failed: %s", esp_err_to_name(gpio_isr_ret));
    }

    ESP_ERROR_CHECK(esp_board_manager_init());
    ESP_LOGI(TAG, "Board manager initialized");

    const TaskHandle_t main_task_handle = xTaskGetCurrentTaskHandle();

    static DeviceCloudConfigService device_cloud_config_service;
    static WiFiAdapter* wifi = CreateWiFiAdapter();
    if (wifi == nullptr || !wifi->Init()) {
        ESP_LOGE(TAG, "WiFi adapter initialization failed");
    }

    static LightService light_service;
    light_service.Init();
    static HeadlessStatusLed status_led(light_service);

    static TempHumidityI2cSensor temp_humidity_sensor;
    static SensorHubService sensor_hub_service(&temp_humidity_sensor);
    static SensorHubMqttProvider sensor_mqtt_provider(sensor_hub_service);

    static OtaUpdateService ota_update_service(device_cloud_config_service, nullptr);
    ota_update_service.SetInternalWorkTask(main_task_handle);

    RODAK_EXT_BSS static UnifiedMqttService unified_mqtt_service(
        device_cloud_config_service, ota_update_service, nullptr, nullptr, &light_service);
    unified_mqtt_service.SetBatteryEnabled(false);
    unified_mqtt_service.SetSensorProvider(&sensor_mqtt_provider);

    static std::vector<BoardButtonDevice> board_buttons = DiscoverBoardButtons();
    const char* features[3] = {};
    size_t feature_count = 0;
    if (light_service.IsAvailable()) {
        features[feature_count++] = "light";
    }
    if (!board_buttons.empty()) {
        features[feature_count++] = "button";
    }
    features[feature_count++] = "sensor.temp_humidity";
    unified_mqtt_service.SetNodeCapabilities({
        .profile = "headless-aiot",
        .ota_mode = "direct-ab",
        .features = features,
        .feature_count = feature_count,
    });

    sensor_hub_service.SetSignificantChangeCallback([](const TempHumiditySnapshot&) {
        unified_mqtt_service.RequestTelemetryPublish();
        unified_mqtt_service.RequestShadowReport();
    });

    static HeadlessButtonContext button_context;
    button_context.sensor_hub = &sensor_hub_service;
    button_context.mqtt = &unified_mqtt_service;
    button_context.main_task = main_task_handle;
    if (!board_buttons.empty() &&
        !RegisterBoardButtonCallbacks(board_buttons, OnHeadlessBoardButtonEvent,
                                      &button_context)) {
        ESP_LOGW(TAG, "No board button callbacks were registered");
    }

    RODAK_EXT_BSS static LanOnboardingService lan_onboarding_service(device_cloud_config_service);
    lan_onboarding_service.SetInternalWorkTask(main_task_handle);
    lan_onboarding_service.SetCompletedCallback([]() {
        unified_mqtt_service.RequestCredentialRefresh();
    });

    static SerialProvisioningService serial_provisioning_service(
        wifi, device_cloud_config_service,
        []() { unified_mqtt_service.RequestCredentialRefresh(); });
    if (!SerialProvisioningService::RecoverPendingTransaction(device_cloud_config_service)) {
        ESP_LOGW(TAG, "Pending serial provisioning recovery did not complete");
    }

    if (!serial_provisioning_service.Start()) {
        ESP_LOGW(TAG, "Serial provisioning service failed to start");
    }
    if (!sensor_hub_service.Start()) {
        ESP_LOGW(TAG, "SensorHub service failed to start");
    }
    if (!unified_mqtt_service.Start()) {
        ESP_LOGW(TAG, "Unified MQTT service failed to start");
    }

    if (!ota_update_service.ConfirmRunningImage()) {
        ESP_LOGW(TAG, "Local boot confirmation did not complete");
    }

    bool cached_has_wifi_creds = false;
    {
        WiFiConfig wifi_config;
        std::string saved_ssid;
        std::string saved_password;
        if (wifi_config.LoadCredentials(saved_ssid, saved_password)) {
            cached_has_wifi_creds = true;
            if (wifi != nullptr) {
                ESP_LOGI(TAG, "Auto-connecting to saved WiFi: %s", saved_ssid.c_str());
                wifi->Connect(saved_ssid, saved_password, [](WiFiStatus status) {
                    if (status == WiFiStatus::kConnected) {
                        ESP_LOGI(TAG, "Auto-connect successful");
                        TimeServiceStartSavedSync();
                    } else {
                        ESP_LOGW(TAG, "Auto-connect failed");
                    }
                });
            }
        }
    }

    bool cached_pairing_pending = false;
    bool cached_lan_pairing_active = false;
    uint32_t last_cloud_diag_revision = 0;
    {
        DeviceCloudConfig boot_cloud;
        device_cloud_config_service.Load(boot_cloud);
        cached_pairing_pending = boot_cloud.has_pairing_request && !boot_cloud.aiot_activated;
        last_cloud_diag_revision = device_cloud_config_service.diagnostic_state().revision;
    }

    ESP_LOGI(TAG, "RodakOS started successfully");

    const auto PumpInternalWork = []() {
        ota_update_service.PumpInternalStackWork();
        lan_onboarding_service.PumpInternalStackWork();
    };

    uint32_t sub_ticks = kTicksPerSecond;
    uint32_t main_health_seconds = 0;
    const TickType_t sub_tick_period = pdMS_TO_TICKS(kStatusLedTickMs);

    while (true) {
        if (button_context.factory_reset_requested.load()) {
            ExecuteHeadlessFactoryReset(status_led);
        }

        PumpInternalWork();

        if (++sub_ticks >= kTicksPerSecond) {
            sub_ticks = 0;
            PumpTaskRetirements();

            const bool wifi_connected =
                wifi != nullptr && wifi->GetStatus() == WiFiStatus::kConnected;
            if (!cached_has_wifi_creds && !wifi_connected) {
                WiFiConfig wifi_config;
                cached_has_wifi_creds = !wifi_config.GetSavedSSID().empty();
            } else if (wifi_connected) {
                cached_has_wifi_creds = true;
            }

            if (!unified_mqtt_service.IsConnected()) {
                const uint32_t diag_rev =
                    device_cloud_config_service.diagnostic_state().revision;
                if (diag_rev != last_cloud_diag_revision) {
                    last_cloud_diag_revision = diag_rev;
                    DeviceCloudConfig cloud_snapshot;
                    device_cloud_config_service.Load(cloud_snapshot);
                    cached_pairing_pending =
                        cloud_snapshot.has_pairing_request && !cloud_snapshot.aiot_activated;
                }
                cached_lan_pairing_active =
                    IsLanOnboardingPairingActive(lan_onboarding_service.Snapshot().phase);
            } else {
                cached_pairing_pending = false;
                cached_lan_pairing_active = false;
            }

            if (++main_health_seconds >= kMainHealthSeconds) {
                main_health_seconds = 0;
                const TempHumiditySnapshot sensor = sensor_hub_service.GetTempHumiditySnapshot();
                char addr_hex[8] = "none";
                if (sensor.i2c_address != 0) {
                    FormatI2cAddressHex(sensor.i2c_address, addr_hex);
                }
                ESP_LOGI(TAG,
                         "Main health: stack_min_free=%u internal_free=%u internal_largest=%u "
                         "default_free=%u mqtt_connected=%d sensor_status=%s sensor_model=%s "
                         "sensor_addr=%s temp_c=%.1f hum_rh=%.1f sensor_seq=%" PRIu32,
                         static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)),
                         static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                         static_cast<unsigned>(
                             heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)),
                         static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_DEFAULT)),
                         unified_mqtt_service.IsConnected() ? 1 : 0,
                         SensorReadStatusName(sensor.status),
                         sensor.model[0] != '\0' ? sensor.model : "none",
                         addr_hex,
                         static_cast<double>(sensor.temperature_c),
                         static_cast<double>(sensor.humidity_rh),
                         sensor.sequence);
            }
        }

        const HeadlessStatusSnapshot led_snapshot{
            .has_wifi_credentials = cached_has_wifi_creds,
            .wifi_connected = wifi != nullptr && wifi->GetStatus() == WiFiStatus::kConnected,
            .mqtt_connected = unified_mqtt_service.IsConnected(),
            .pairing_pending = cached_pairing_pending || cached_lan_pairing_active,
            .ota_busy = ota_update_service.IsBusy(),
            .factory_reset_warning = button_context.factory_reset_requested.load(),
        };
        status_led.Tick(led_snapshot, esp_timer_get_time() / 1000);

        const TickType_t tick_start = xTaskGetTickCount();
        while (true) {
            if (button_context.factory_reset_requested.load()) {
                break;
            }
            const TickType_t remaining =
                RemainingWaitTicks(tick_start, xTaskGetTickCount(), sub_tick_period);
            if (remaining == 0) {
                break;
            }
            if (ulTaskNotifyTake(pdTRUE, remaining) != 0) {
                PumpInternalWork();
            }
        }
    }
}

}  // namespace rodakos
