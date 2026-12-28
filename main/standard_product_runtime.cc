#include "standard_product_runtime.h"
#if defined(RODAKOS_QEMU_SMOKE_ACTIVE) && RODAKOS_QEMU_SMOKE_ACTIVE
#include "qemu_smoke_workload.h"
#endif

#include "factory_reset.h"
#include "phone_os/app_actor_loop.h"
#include "phone_os/crash_record.h"
#include "phone_os/device_cloud_config.h"
#include "phone_os/internal_work_slot.h"
#include "phone_os/light_service.h"
#include "phone_os/ota_direct_ab.h"
#include "phone_os/ota_update_service.h"
#include "phone_os/product_stage_runner.h"
#include "phone_os/rodakos_platform.h"
#include "phone_os/serial_provisioning_service.h"
#include "phone_os/standard_button_router.h"
#include "phone_os/task-retirement.h"
#include "phone_os/time_service.h"
#include "phone_os/unified_mqtt_service.h"
#include "phone_os/user_app_runtime.h"
#include "rodakos_adapters/board_device_adapter.h"
#include "rodakos_adapters/wifi_adapter.h"
#include "rodakos_adapters/wifi_config.h"

#include "sdkconfig.h"

// ESP-IDF omits a disabled bool from sdkconfig.h (#undef), never 0.
#if defined(CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING) && CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING
#define RODAKOS_STANDARD_HAS_LAN_ONBOARDING 1
#include "phone_os/lan_onboarding_service.h"
#else
#define RODAKOS_STANDARD_HAS_LAN_ONBOARDING 0
#endif
#if defined(CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING) && CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING
#define RODAKOS_STANDARD_HAS_SERIAL_PROVISIONING 1
#else
#define RODAKOS_STANDARD_HAS_SERIAL_PROVISIONING 0
#endif

// The root post-project gate defines this privately on main only for a declarative battery claim
// that passed its ADC, profile, amendment and Board Manager metadata checks.
#if defined(RODAK_STANDARD_BATTERY_PROVIDER) && RODAK_STANDARD_BATTERY_PROVIDER
#define RODAK_STANDARD_HAS_BATTERY_PROVIDER 1
#include "phone_os/battery_monitor.h"
#else
#define RODAK_STANDARD_HAS_BATTERY_PROVIDER 0
#endif

#if __has_include("iot_kit/iot_kit_config.h")
#define RODAKOS_STANDARD_HAS_IOT_KIT 1
#include "iot_kit/iot_kit_config.h"
#if RODAKOS_IOT_ENABLE_ACTUATOR_HUB
#include "iot_kit/actuator_hub.h"
#endif
#if RODAKOS_IOT_ENABLE_STATUS_LED
#include "iot_kit/headless_status_led.h"
#endif
#if RODAKOS_IOT_ENABLE_TEMP_HUMIDITY_SENSOR
#include "iot_kit/sensor_hub_mqtt_provider.h"
#include "iot_kit/sensor_hub_service.h"
#include "iot_kit/temp_humidity_i2c_sensor.h"
#endif
#else
#define RODAKOS_STANDARD_HAS_IOT_KIT 0
#endif

#if RODAK_STANDARD_HAS_COMPACT_DISPLAY
#include <dev_display_lcd.h>
#include <esp_board_manager.h>
#include <esp_lvgl_port.h>
#if defined(RODAKOS_RELEASE_TESTS)
#include "phone_os/release_test_wiring.h"
#endif
#endif

#if defined(RODAK_MAIN_HAS_STORAGE) && RODAK_MAIN_HAS_STORAGE
#define RODAKOS_STANDARD_HAS_STORAGE 1
#include "rodakos_adapters/file_service.h"
#else
#define RODAKOS_STANDARD_HAS_STORAGE 0
#endif

#if defined(RODAK_MAIN_HAS_AUDIO) && RODAK_MAIN_HAS_AUDIO
#define RODAKOS_STANDARD_HAS_AUDIO 1
#include "phone_os/audio_output_service.h"
#else
#define RODAKOS_STANDARD_HAS_AUDIO 0
#endif

#if defined(RODAK_MAIN_HAS_MOTION) && RODAK_MAIN_HAS_MOTION
#define RODAKOS_STANDARD_HAS_MOTION 1
#include "phone_os/motion_service.h"
#include "rodakos_adapters/qmi8658_motion_sensor.h"
#else
#define RODAKOS_STANDARD_HAS_MOTION 0
#endif

#include <driver/gpio.h>
#include <esp_err.h>
#include <esp_heap_caps.h>
#include <esp_intr_alloc.h>
#include <esp_log.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <inttypes.h>

#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace rodak {
namespace {

constexpr const char* TAG = "RodakOS";
constexpr uint32_t kStatusLedTickMs = 100;
constexpr uint32_t kTicksPerSecond = 1000 / kStatusLedTickMs;
#if RODAKOS_STANDARD_HAS_IOT_KIT && RODAKOS_IOT_ENABLE_STATUS_LED
constexpr uint32_t kFactoryResetFlashTicks = 10;
#endif
#if RODAKOS_STANDARD_HAS_IOT_KIT && RODAKOS_IOT_ENABLE_TEMP_HUMIDITY_SENSOR
constexpr uint32_t kFirstSampleWaitMaxMs = 300;
constexpr uint32_t kFirstSamplePollStepMs = 10;
#endif

#if defined(RODAKOS_RELEASE_TESTS) && RODAK_STANDARD_HAS_COMPACT_DISPLAY && \
    RODAKOS_STANDARD_HAS_SERIAL_PROVISIONING
lv_display_t* g_release_compact_display = nullptr;
#endif

struct StandardRuntimeState {
    const UserAppDescriptor* descriptor = nullptr;
    void* user_app_state = nullptr;
    ComposeStandardFn compose_fn = nullptr;
    const StandardProductSpec* spec = nullptr;
    const StandardDisplayHooks* display_hooks = nullptr;

    TaskHandle_t main_task = nullptr;
    rodakos::DeviceCloudConfigService* cloud_config = nullptr;
    WiFiAdapter* wifi = nullptr;
    rodakos::LightService* light = nullptr;
#if RODAKOS_STANDARD_HAS_IOT_KIT
#if RODAKOS_IOT_ENABLE_STATUS_LED
    rodakos::HeadlessStatusLed* status_led = nullptr;
#endif
#if RODAKOS_IOT_ENABLE_TEMP_HUMIDITY_SENSOR
    rodakos::SensorHubService* sensor_hub = nullptr;
    rodakos::SensorHubMqttProvider* sensor_mqtt_provider = nullptr;
#endif
#if RODAKOS_IOT_ENABLE_ACTUATOR_HUB
    rodakos::ActuatorHub* actuator_hub = nullptr;
#endif
#endif
#if RODAKOS_STANDARD_HAS_STORAGE
    rodakos::FileService* file_service = nullptr;
#endif
#if RODAKOS_STANDARD_HAS_AUDIO
    rodakos::AudioOutputService* audio_output = nullptr;
#endif
#if RODAKOS_STANDARD_HAS_MOTION
    rodakos::MotionService* motion = nullptr;
#endif
    rodakos::OtaUpdateService* ota_update = nullptr;
    rodakos::UnifiedMqttService* unified_mqtt = nullptr;
#if RODAKOS_STANDARD_HAS_LAN_ONBOARDING
    rodakos::LanOnboardingService* lan_onboarding = nullptr;
#endif
#if RODAKOS_STANDARD_HAS_SERIAL_PROVISIONING
    rodakos::SerialProvisioningService* serial_provisioning = nullptr;
#endif
    std::vector<rodakos::BoardButtonDevice>* board_buttons = nullptr;

    std::optional<UserAppRuntime> app_runtime;
    std::atomic<UserAppRuntime*> published_app_runtime{nullptr};
    std::atomic<uint32_t> pending_early_signals{0};
    std::atomic<uint32_t> button_event_sequence{0};
    std::mutex early_events_mutex;
    std::array<Event, 8> pending_early_events{};
    size_t pending_early_event_count = 0;
    StandardCtx compose_ctx{};

    std::atomic<bool> factory_reset_requested{false};
    bool cached_has_wifi_creds = false;
    bool cached_pairing_pending = false;
    bool cached_lan_pairing_active = false;
    uint32_t last_cloud_diag_revision = 0;
    uint32_t sub_ticks = kTicksPerSecond;
};

void SignalStandardActorBits(StandardRuntimeState& state, uint32_t bits) {
    if (UserAppRuntime* rt = state.published_app_runtime.load(std::memory_order_acquire);
        rt != nullptr) {
        rt->SignalSystemBits(bits);
        return;
    }
    state.pending_early_signals.fetch_or(bits, std::memory_order_acq_rel);
    if (UserAppRuntime* rt = state.published_app_runtime.load(std::memory_order_acquire);
        rt != nullptr) {
        const uint32_t early = state.pending_early_signals.exchange(0, std::memory_order_acq_rel);
        if (early != 0) {
            rt->SignalSystemBits(early);
        }
    } else if (state.main_task != nullptr) {
        xTaskNotifyGive(state.main_task);
    }
}

void PostStandardActorEvent(StandardRuntimeState& state, const Event& event) {
    if (UserAppRuntime* rt = state.published_app_runtime.load(std::memory_order_acquire);
        rt != nullptr) {
        (void)rt->PostToApp(event);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(state.early_events_mutex);
        if (state.pending_early_event_count < state.pending_early_events.size()) {
            state.pending_early_events[state.pending_early_event_count++] = event;
        }
    }
    if (UserAppRuntime* rt = state.published_app_runtime.load(std::memory_order_acquire);
        rt != nullptr) {
        std::array<Event, 8> drained{};
        size_t drained_count = 0;
        {
            std::lock_guard<std::mutex> lock(state.early_events_mutex);
            drained = state.pending_early_events;
            drained_count = state.pending_early_event_count;
            state.pending_early_event_count = 0;
        }
        for (size_t i = 0; i < drained_count; ++i) {
            (void)rt->PostToApp(drained[i]);
        }
    } else if (state.main_task != nullptr) {
        xTaskNotifyGive(state.main_task);
    }
}

#if RODAKOS_STANDARD_HAS_LAN_ONBOARDING
bool IsLanOnboardingPairingActive(rodakos::LanOnboardingPhase phase) {
    return phase == rodakos::LanOnboardingPhase::kRequesting ||
           phase == rodakos::LanOnboardingPhase::kShowCode ||
           phase == rodakos::LanOnboardingPhase::kVerifying;
}
#endif

void OnStandardBoardButtonEvent(const char* button_id, rodakos::BoardButtonEvent event,
                                void* user_data) {
    auto* state = static_cast<StandardRuntimeState*>(user_data);
    if (state == nullptr || button_id == nullptr || button_id[0] == '\0') {
        return;
    }
    const std::span<const rodakos::BoardButtonDevice> known_buttons =
        state->board_buttons != nullptr
            ? std::span<const rodakos::BoardButtonDevice>(*state->board_buttons)
            : std::span<const rodakos::BoardButtonDevice>{};
    const uint32_t seq =
        state->button_event_sequence.fetch_add(1, std::memory_order_relaxed) + 1u;
    const StandardButtonRouteDecision decision =
        ClassifyStandardButtonEvent(known_buttons, button_id, event, seq);
    switch (decision.action) {
        case StandardButtonActionKind::kBootSingleClick:
            SignalStandardActorBits(*state, ActorSignalBits::kButtonSingleClick);
            return;
        case StandardButtonActionKind::kBootFactoryReset: {
            bool expected = false;
            if (state->factory_reset_requested.compare_exchange_strong(expected, true)) {
                ESP_LOGW(TAG, "BOOT button long-press (5s): scheduling factory reset");
                SignalStandardActorBits(*state, ActorSignalBits::kButtonLongPress);
            }
            return;
        }
        case StandardButtonActionKind::kPostButtonEvent:
            PostStandardActorEvent(*state, decision.event);
            return;
        case StandardButtonActionKind::kIgnore:
            return;
    }
}

void ExecuteFactoryResetSequence(StandardRuntimeState& state) {
    (void)state;
#if RODAKOS_STANDARD_HAS_IOT_KIT && RODAKOS_IOT_ENABLE_ACTUATOR_HUB
    if (state.actuator_hub != nullptr) {
        (void)state.actuator_hub->EmergencyAllOff(esp_timer_get_time() / 1000);
    }
#endif
#if RODAKOS_STANDARD_HAS_IOT_KIT && RODAKOS_IOT_ENABLE_STATUS_LED
    if (state.status_led != nullptr) {
        rodakos::HeadlessStatusSnapshot warning_snapshot{};
        warning_snapshot.factory_reset_warning = true;
        for (uint32_t step = 0; step < kFactoryResetFlashTicks; ++step) {
            state.status_led->Tick(warning_snapshot, esp_timer_get_time() / 1000);
            vTaskDelay(pdMS_TO_TICKS(kStatusLedTickMs));
        }
    }
#endif
    const bool scheduled = RequestFactoryResetOnNextBoot();
    ESP_LOGW(TAG, "Standard product factory reset %s; restarting",
             scheduled ? "scheduled for next boot" : "request write failed");
    std::fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_restart();
}

int64_t DeviceNowUs(void*) {
    return esp_timer_get_time();
}

bool DeviceWaitDoorbell(void* ctx, uint32_t timeout_ms) {
    auto* state = static_cast<StandardRuntimeState*>(ctx);
    if (state != nullptr && state->factory_reset_requested.load(std::memory_order_acquire)) {
        return true;
    }
#if defined(RODAKOS_RELEASE_TESTS) && RODAK_STANDARD_HAS_COMPACT_DISPLAY
    const uint32_t diagnostic_ms = rodakos::ReleaseTestDiagnosticWaitMs();
    if (diagnostic_ms < 1000 && diagnostic_ms < timeout_ms) timeout_ms = diagnostic_ms;
#endif
    const TickType_t ticks =
        static_cast<TickType_t>(MsToWaitTicksCeil(timeout_ms, configTICK_RATE_HZ));
    return ulTaskNotifyTake(pdTRUE, ticks) != 0;
}

void DeviceRingDoorbell(void* ctx) {
    auto* state = static_cast<StandardRuntimeState*>(ctx);
    if (state != nullptr && state->main_task != nullptr) {
        xTaskNotifyGive(state->main_task);
    }
}

uint32_t DeviceReadStackMinFreeBytes(void*) {
    // On ESP-IDF FreeRTOS, uxTaskGetStackHighWaterMark returns bytes (StackType_t is uint8_t).
    return static_cast<uint32_t>(uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t));
}

void DeviceOnActorWarning(void*, const char* category, int64_t value) {
    ESP_LOGW(TAG, "AppActorLoop warning: %s=%" PRId64,
             category != nullptr ? category : "unknown", value);
}

bool PumpStandardInternalWork(void* ctx) {
    auto& state = *static_cast<StandardRuntimeState*>(ctx);
    if (state.factory_reset_requested.load(std::memory_order_acquire)) {
        ExecuteFactoryResetSequence(state);
    }
    bool ran = false;
    if (state.ota_update != nullptr && state.ota_update->PumpInternalStackWork()) {
        ran = true;
    }
#if RODAKOS_STANDARD_HAS_LAN_ONBOARDING
    if (state.lan_onboarding != nullptr && state.lan_onboarding->PumpInternalStackWork()) {
        ran = true;
    }
#endif
#if defined(RODAKOS_RELEASE_TESTS) && RODAK_STANDARD_HAS_COMPACT_DISPLAY
    rodakos::PumpReleaseTestDiagnostics();
#endif
    return ran;
}

void OnStandardSystemSignals(void* ctx, uint32_t signal_bits, AppCtx& app_ctx) {
    auto& state = *static_cast<StandardRuntimeState*>(ctx);
    if ((signal_bits & ActorSignalBits::kButtonLongPress) != 0 ||
        state.factory_reset_requested.load(std::memory_order_acquire)) {
        ExecuteFactoryResetSequence(state);
    }
    if ((signal_bits & ActorSignalBits::kButtonSingleClick) != 0) {
        ESP_LOGI(TAG, "BOOT button single-click: sampling sensor and notifying UserApp");
#if RODAKOS_STANDARD_HAS_IOT_KIT && RODAKOS_IOT_ENABLE_TEMP_HUMIDITY_SENSOR
        if (state.sensor_hub != nullptr && state.sensor_hub->IsRunning()) {
            state.sensor_hub->RequestImmediateSample(true);
        } else if (state.unified_mqtt != nullptr) {
            state.unified_mqtt->RequestTelemetryPublish();
            state.unified_mqtt->RequestShadowReport();
        }
#else
        if (state.unified_mqtt != nullptr) {
            state.unified_mqtt->RequestTelemetryPublish();
            state.unified_mqtt->RequestShadowReport();
        }
#endif
        if (state.descriptor != nullptr && state.descriptor->on_event != nullptr) {
            state.descriptor->on_event(
                app_ctx,
                Event{
                    .kind = EventKind::kButton,
                    .subkind = static_cast<uint8_t>(rodakos::BoardButtonEvent::kSingleClick),
                    .source_id = 0,
                });
        }
    }
#if RODAKOS_STANDARD_HAS_IOT_KIT && RODAKOS_IOT_ENABLE_TEMP_HUMIDITY_SENSOR
    if ((signal_bits & ActorSignalBits::kSensorUpdated) != 0 && state.sensor_hub != nullptr) {
        const rodakos::TempHumiditySnapshot snap = state.sensor_hub->GetTempHumiditySnapshot();
        if (state.descriptor != nullptr && state.descriptor->on_event != nullptr) {
            state.descriptor->on_event(
                app_ctx,
                Event{
                    .kind = EventKind::kSensorUpdated,
                    .subkind = static_cast<uint8_t>(snap.status),
                    .source_id = snap.i2c_address,
                    .value_a = static_cast<int32_t>(snap.temperature_c * 100.0f),
                    .value_b = static_cast<int32_t>(snap.humidity_rh * 100.0f),
                    .sequence = snap.sequence,
                });
        }
        if (state.unified_mqtt != nullptr) {
            state.unified_mqtt->RequestTelemetryPublish();
            state.unified_mqtt->RequestShadowReport();
        }
    }
#endif
}

void OnStandardAfterDispatch(void* ctx, int64_t now_us) {
    auto& state = *static_cast<StandardRuntimeState*>(ctx);
    if (state.display_hooks != nullptr && state.display_hooks->on_tick != nullptr) {
        state.display_hooks->on_tick(state.display_hooks->context, now_us);
    }
#if defined(RODAKOS_RELEASE_TESTS) && RODAK_STANDARD_HAS_COMPACT_DISPLAY
    rodakos::PumpReleaseTestDiagnostics();
#endif
}

void OnStandardLedTick(void* ctx, int64_t now_us) {
    auto& state = *static_cast<StandardRuntimeState*>(ctx);
    if (state.factory_reset_requested.load(std::memory_order_acquire)) {
        ExecuteFactoryResetSequence(state);
    }

    if (++state.sub_ticks >= kTicksPerSecond) {
        state.sub_ticks = 0;
        rodakos::PumpTaskRetirements();

        const bool wifi_connected =
            state.wifi != nullptr && state.wifi->GetStatus() == WiFiStatus::kConnected;
        if (!state.cached_has_wifi_creds && !wifi_connected) {
            WiFiConfig wifi_config;
            state.cached_has_wifi_creds = !wifi_config.GetSavedSSID().empty();
        } else if (wifi_connected) {
            state.cached_has_wifi_creds = true;
        }

        if (state.unified_mqtt != nullptr && !state.unified_mqtt->IsConnected()) {
            if (state.cloud_config != nullptr) {
                const uint32_t diag_rev = state.cloud_config->diagnostic_state().revision;
                if (diag_rev != state.last_cloud_diag_revision) {
                    state.last_cloud_diag_revision = diag_rev;
                    rodakos::DeviceCloudConfig cloud_snapshot;
                    state.cloud_config->Load(cloud_snapshot);
                    state.cached_pairing_pending =
                        cloud_snapshot.has_pairing_request && !cloud_snapshot.aiot_activated;
                }
            }
#if RODAKOS_STANDARD_HAS_LAN_ONBOARDING
            if (state.lan_onboarding != nullptr) {
                state.cached_lan_pairing_active =
                    IsLanOnboardingPairingActive(state.lan_onboarding->Snapshot().phase);
            }
#endif
        } else {
            state.cached_pairing_pending = false;
            state.cached_lan_pairing_active = false;
        }
    }

#if RODAKOS_STANDARD_HAS_IOT_KIT && RODAKOS_IOT_ENABLE_ACTUATOR_HUB
    if (state.actuator_hub != nullptr && state.actuator_hub->Tick(now_us / 1000) > 0) {
        if (state.unified_mqtt != nullptr) {
            state.unified_mqtt->RequestShadowReport();
        }
    }
#endif
#if RODAKOS_STANDARD_HAS_IOT_KIT && RODAKOS_IOT_ENABLE_STATUS_LED
    if (state.status_led != nullptr) {
        const rodakos::HeadlessStatusSnapshot led_snapshot{
            .has_wifi_credentials = state.cached_has_wifi_creds,
            .wifi_connected =
                state.wifi != nullptr && state.wifi->GetStatus() == WiFiStatus::kConnected,
            .mqtt_connected =
                state.unified_mqtt != nullptr && state.unified_mqtt->IsConnected(),
            .pairing_pending = state.cached_pairing_pending || state.cached_lan_pairing_active,
            .ota_busy = state.ota_update != nullptr && state.ota_update->IsBusy(),
            .factory_reset_warning =
                state.factory_reset_requested.load(std::memory_order_acquire),
        };
        state.status_led->Tick(led_snapshot, now_us / 1000);
    }
#endif

    if (state.display_hooks != nullptr && state.display_hooks->on_tick != nullptr) {
        state.display_hooks->on_tick(state.display_hooks->context, now_us);
    }
#if defined(RODAKOS_RELEASE_TESTS) && RODAK_STANDARD_HAS_COMPACT_DISPLAY
    rodakos::PumpReleaseTestDiagnostics();
#endif
}

void OnStandardHealthTick(void* ctx, int64_t, uint32_t lowest_stack_free) {
    auto& state = *static_cast<StandardRuntimeState*>(ctx);
    const uint32_t internal_free =
        static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    const uint32_t internal_largest =
        static_cast<uint32_t>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    RecordCrashHealthWatermark(internal_free, internal_largest);
#if RODAKOS_STANDARD_HAS_IOT_KIT && RODAKOS_IOT_ENABLE_TEMP_HUMIDITY_SENSOR
    if (state.sensor_hub != nullptr) {
        const rodakos::TempHumiditySnapshot sensor = state.sensor_hub->GetTempHumiditySnapshot();
        char addr_hex[8] = "none";
        if (sensor.i2c_address != 0) {
            rodakos::FormatI2cAddressHex(sensor.i2c_address, addr_hex);
        }
        ESP_LOGI(TAG,
                 "Main health: stack_min_free=%u actor_lowest_stack=%u internal_free=%u "
                 "internal_largest=%u default_free=%u mqtt_connected=%d sensor_status=%s "
                 "sensor_model=%s sensor_addr=%s temp_c=%.1f hum_rh=%.1f sensor_seq=%" PRIu32,
                 static_cast<unsigned>(DeviceReadStackMinFreeBytes(nullptr)),
                 static_cast<unsigned>(lowest_stack_free),
                 static_cast<unsigned>(internal_free),
                 static_cast<unsigned>(internal_largest),
                 static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_DEFAULT)),
                 (state.unified_mqtt != nullptr && state.unified_mqtt->IsConnected()) ? 1 : 0,
                 rodakos::SensorReadStatusName(sensor.status),
                 sensor.model[0] != '\0' ? sensor.model : "none",
                 addr_hex,
                 static_cast<double>(sensor.temperature_c),
                 static_cast<double>(sensor.humidity_rh),
                 sensor.sequence);
        return;
    }
#endif
    ESP_LOGI(TAG,
             "Main health: stack_min_free=%u actor_lowest_stack=%u internal_free=%u "
             "internal_largest=%u default_free=%u mqtt_connected=%d",
             static_cast<unsigned>(DeviceReadStackMinFreeBytes(nullptr)),
             static_cast<unsigned>(lowest_stack_free),
             static_cast<unsigned>(internal_free),
             static_cast<unsigned>(internal_largest),
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_DEFAULT)),
             (state.unified_mqtt != nullptr && state.unified_mqtt->IsConnected()) ? 1 : 0);
}

// Topological StandardComposeOps step implementations.
bool StepInitCloudConfig(StandardCtx& ctx) {
    auto& state = *static_cast<StandardRuntimeState*>(ctx.runtime_state);
    static rodakos::DeviceCloudConfigService cloud_config;
    state.cloud_config = &cloud_config;
    ctx.RegisterService("cloud_config", &cloud_config);
    return true;
}

bool StepInitWifi(StandardCtx& ctx) {
    auto& state = *static_cast<StandardRuntimeState*>(ctx.runtime_state);
    static WiFiAdapter* wifi = CreateWiFiAdapter();
    if (wifi == nullptr || !wifi->Init()) {
        ESP_LOGE(TAG, "WiFi adapter initialization failed");
    }
    state.wifi = wifi;
    if (wifi != nullptr) {
        ctx.RegisterService("wifi", wifi);
    }
    return true;
}

bool StepInitLight(StandardCtx& ctx) {
    auto& state = *static_cast<StandardRuntimeState*>(ctx.runtime_state);
    static rodakos::LightService light_service;
    light_service.Init();
    state.light = &light_service;
    ctx.RegisterService("light", &light_service);
    return true;
}

bool StepInitStatusLed(StandardCtx& ctx) {
#if RODAKOS_STANDARD_HAS_IOT_KIT && RODAKOS_IOT_ENABLE_STATUS_LED
    auto& state = *static_cast<StandardRuntimeState*>(ctx.runtime_state);
    if (state.light == nullptr) {
        return false;
    }
    static rodakos::HeadlessStatusLed status_led(*state.light);
    state.status_led = &status_led;
    ctx.RegisterService("status_led", &status_led);
#else
    (void)ctx;
#endif
    return true;
}

bool StepInitTempHumiditySensor(StandardCtx& ctx) {
// The post-project gate refuses a temp_humidity_sensor claim with both drivers off, so this step
// only runs then on a misconfigured recipe; sensor_hub stays null and every reader skips it.
#if RODAKOS_STANDARD_HAS_IOT_KIT && RODAKOS_IOT_ENABLE_TEMP_HUMIDITY_SENSOR
    auto& state = *static_cast<StandardRuntimeState*>(ctx.runtime_state);
    static rodakos::TempHumidityI2cSensor temp_humidity_sensor;
    static rodakos::SensorHubService sensor_hub(&temp_humidity_sensor);
    static rodakos::SensorHubMqttProvider sensor_mqtt_provider(sensor_hub);
    state.sensor_hub = &sensor_hub;
    state.sensor_mqtt_provider = &sensor_mqtt_provider;
    ctx.RegisterService("sensor_hub", &sensor_hub);
#else
    (void)ctx;
#endif
    return true;
}

bool StepInitActuatorHub(StandardCtx& ctx) {
#if RODAKOS_STANDARD_HAS_IOT_KIT && RODAKOS_IOT_ENABLE_ACTUATOR_HUB
    auto& state = *static_cast<StandardRuntimeState*>(ctx.runtime_state);
    static rodakos::ActuatorHub actuator_hub;
    state.actuator_hub = &actuator_hub;
    ctx.RegisterService("actuator_hub", &actuator_hub);
#else
    (void)ctx;
#endif
    return true;
}

bool StepInitSdStorage(StandardCtx& ctx) {
#if RODAKOS_STANDARD_HAS_STORAGE
    auto& state = *static_cast<StandardRuntimeState*>(ctx.runtime_state);
    static rodakos::FileService* file_service = rodakos::CreateFileService();
    state.file_service = file_service;
    if (file_service != nullptr) {
        ctx.RegisterService("file_service", file_service);
    }
#else
    (void)ctx;
#endif
    return true;
}

bool StepInitAudioOutput(StandardCtx& ctx) {
#if RODAKOS_STANDARD_HAS_AUDIO
    auto& state = *static_cast<StandardRuntimeState*>(ctx.runtime_state);
    static rodakos::AudioOutputService audio_output;
    state.audio_output = &audio_output;
    ctx.RegisterService("audio_output", &audio_output);
#else
    (void)ctx;
#endif
    return true;
}

bool StepInitMotionSensor(StandardCtx& ctx) {
#if RODAKOS_STANDARD_HAS_MOTION
    auto& state = *static_cast<StandardRuntimeState*>(ctx.runtime_state);
    RODAK_EXT_BSS static rodakos::Qmi8658MotionSensor qmi8658_sensor;
    static rodakos::MotionService motion_service(&qmi8658_sensor);
    state.motion = &motion_service;
    ctx.RegisterService("motion", &motion_service);
#else
    (void)ctx;
#endif
    return true;
}

bool StepInitOtaDirectAb(StandardCtx& ctx) {
    auto& state = *static_cast<StandardRuntimeState*>(ctx.runtime_state);
    if (state.cloud_config == nullptr) {
        return false;
    }
    static rodakos::DirectAbOtaStagingBackend direct_ab_backend;
    static rodakos::OtaUpdateService ota_update(*state.cloud_config, direct_ab_backend);
    ota_update.SetInternalWorkTask(state.main_task);
    state.ota_update = &ota_update;
    return true;
}

bool StepInitUnifiedMqtt(StandardCtx& ctx) {
    auto& state = *static_cast<StandardRuntimeState*>(ctx.runtime_state);
    if (state.cloud_config == nullptr || state.ota_update == nullptr) {
        return false;
    }
#if RODAK_STANDARD_HAS_BATTERY_PROVIDER
    rodakos::BatteryStateProvider* battery_provider = nullptr;
    if (ctx.spec != nullptr && ctx.spec->capabilities.battery) {
        // Constructed before the service that borrows it, so it is destroyed after it.
        static rodakos::BatteryMonitor battery_monitor;
        battery_provider = &battery_monitor;
    }
#else
    // Without a validated claim, a spec that still says battery must not reach the shadow
    // handler's own ADC fallback.
    rodakos::BatteryStateProvider* const battery_provider = nullptr;
#endif
#if defined(RODAK_MAIN_HAS_AUDIO) && RODAK_MAIN_HAS_AUDIO
    RODAK_EXT_BSS static rodakos::UnifiedMqttService unified_mqtt(
        *state.cloud_config, *state.ota_update, state.audio_output, battery_provider, state.light);
#else
    RODAK_EXT_BSS static rodakos::UnifiedMqttService unified_mqtt(
        *state.cloud_config, *state.ota_update, nullptr, battery_provider, state.light);
#endif
    unified_mqtt.SetBatteryEnabled(battery_provider != nullptr);
#if RODAKOS_STANDARD_HAS_IOT_KIT && RODAKOS_IOT_ENABLE_TEMP_HUMIDITY_SENSOR
    if (state.sensor_mqtt_provider != nullptr) {
        unified_mqtt.SetSensorProvider(state.sensor_mqtt_provider);
    }
    if (state.sensor_hub != nullptr) {
        static StandardRuntimeState* s_sensor_cb_state = nullptr;
        s_sensor_cb_state = &state;
        state.sensor_hub->SetSignificantChangeCallback([](const rodakos::TempHumiditySnapshot&) {
            if (s_sensor_cb_state != nullptr) {
                SignalStandardActorBits(*s_sensor_cb_state, ActorSignalBits::kSensorUpdated);
            }
        });
    }
#endif
    state.unified_mqtt = &unified_mqtt;
    return true;
}

bool StepInitBoardButtons(StandardCtx& ctx) {
    auto& state = *static_cast<StandardRuntimeState*>(ctx.runtime_state);
    static std::vector<rodakos::BoardButtonDevice> buttons = rodakos::DiscoverBoardButtons();
    state.board_buttons = &buttons;
    ctx.RegisterService("board_buttons", &buttons);
    if (!buttons.empty() &&
        !rodakos::RegisterBoardButtonCallbacks(buttons, OnStandardBoardButtonEvent, &state)) {
        ESP_LOGW(TAG, "No board button callbacks were registered");
    }
    return true;
}

// Generated compositions always run both channel steps; a disabled channel keeps the step
// successful and leaves no service, slot binding or callback behind.
bool StepInitLanOnboarding(StandardCtx& ctx) {
    auto& state = *static_cast<StandardRuntimeState*>(ctx.runtime_state);
    if (state.cloud_config == nullptr || state.unified_mqtt == nullptr) {
        return false;
    }
#if RODAKOS_STANDARD_HAS_LAN_ONBOARDING
    RODAK_EXT_BSS static rodakos::LanOnboardingService lan_onboarding(*state.cloud_config);
    lan_onboarding.SetInternalWorkTask(state.main_task);
    static rodakos::UnifiedMqttService* s_mqtt = nullptr;
    s_mqtt = state.unified_mqtt;
    lan_onboarding.SetCompletedCallback([]() {
        if (s_mqtt != nullptr) {
            s_mqtt->RequestCredentialRefresh();
        }
    });
    state.lan_onboarding = &lan_onboarding;
#endif
    return true;
}

bool StepInitSerialProvisioning(StandardCtx& ctx) {
    auto& state = *static_cast<StandardRuntimeState*>(ctx.runtime_state);
    if (state.cloud_config == nullptr || state.unified_mqtt == nullptr) {
        return false;
    }
#if RODAKOS_STANDARD_HAS_SERIAL_PROVISIONING
    static rodakos::UnifiedMqttService* s_mqtt = nullptr;
    s_mqtt = state.unified_mqtt;
    static rodakos::SerialProvisioningService serial_provisioning(
        state.wifi, *state.cloud_config, []() {
            if (s_mqtt != nullptr) {
                s_mqtt->RequestCredentialRefresh();
            }
        });
#endif
    // Runs with the serial channel off too: setup QR shares the marker, and a marker left by an
    // earlier firmware must still be recovered.
    if (!rodakos::SerialProvisioningService::RecoverPendingTransaction(*state.cloud_config)) {
        ESP_LOGW(TAG, "Pending serial provisioning recovery did not complete");
    }
#if RODAKOS_STANDARD_HAS_SERIAL_PROVISIONING
    state.serial_provisioning = &serial_provisioning;
#endif
    return true;
}

bool StepBindUserAppRuntime(StandardCtx& ctx) {
    auto& state = *static_cast<StandardRuntimeState*>(ctx.runtime_state);
    if (state.unified_mqtt == nullptr || state.descriptor == nullptr) {
        return false;
    }

    const char* reported_features[12] = {};
    size_t feature_count = 0;
    if (state.light != nullptr && state.light->IsAvailable()) {
        reported_features[feature_count++] = "light";
    }
    if (state.board_buttons != nullptr && !state.board_buttons->empty()) {
        reported_features[feature_count++] = "button";
    }
    if (ctx.spec != nullptr && ctx.spec->capabilities.temp_humidity_sensor) {
        reported_features[feature_count++] = "sensor.temp_humidity";
    }
    if (ctx.spec != nullptr && ctx.spec->capabilities.relay_actuator) {
        reported_features[feature_count++] = "actuator.relay";
    }
    if (ctx.spec != nullptr && ctx.spec->capabilities.compact_display) {
        reported_features[feature_count++] = "display.compact";
    }
    if (ctx.spec != nullptr && ctx.spec->capabilities.sd_storage) {
        reported_features[feature_count++] = "storage.sd";
    }
    if (ctx.spec != nullptr && ctx.spec->capabilities.audio_output) {
        reported_features[feature_count++] = "audio.output";
    }
    if (ctx.spec != nullptr && ctx.spec->capabilities.motion_sensor) {
        reported_features[feature_count++] = "sensor.motion";
    }
    state.unified_mqtt->SetNodeCapabilities({
        .profile = (ctx.spec != nullptr && ctx.spec->profile != nullptr) ? ctx.spec->profile
                                                                         : "headless-aiot",
        .ota_mode = (ctx.spec != nullptr && ctx.spec->ota_mode != nullptr) ? ctx.spec->ota_mode
                                                                           : "direct-ab",
        .features = reported_features,
        .feature_count = feature_count,
    });

    const ActorPlatformOps platform_ops{
        .context = &state,
        .now_us = DeviceNowUs,
        .wait_doorbell = DeviceWaitDoorbell,
        .ring_doorbell = DeviceRingDoorbell,
        .read_stack_min_free_bytes = DeviceReadStackMinFreeBytes,
        .on_warning = DeviceOnActorWarning,
    };
    const UserAppRuntimeHooks runtime_hooks{
        .context = &state,
        .pump_internal_work = PumpStandardInternalWork,
        .on_led_tick = OnStandardLedTick,
        .on_health_tick = OnStandardHealthTick,
        .on_system_signals = OnStandardSystemSignals,
        .on_after_dispatch = OnStandardAfterDispatch,
    };
    state.app_runtime.emplace(*state.descriptor, state.user_app_state, state.unified_mqtt,
                              platform_ops, runtime_hooks, ctx.registered_services());
    state.published_app_runtime.store(&(*state.app_runtime), std::memory_order_release);
    if (const uint32_t early = state.pending_early_signals.exchange(0, std::memory_order_acq_rel);
        early != 0) {
        state.app_runtime->SignalSystemBits(early);
    }
    {
        std::array<Event, 8> early_events{};
        size_t early_count = 0;
        {
            std::lock_guard<std::mutex> lock(state.early_events_mutex);
            early_events = state.pending_early_events;
            early_count = state.pending_early_event_count;
            state.pending_early_event_count = 0;
        }
        for (size_t i = 0; i < early_count; ++i) {
            (void)state.app_runtime->PostToApp(early_events[i]);
        }
    }
    return state.app_runtime->AttachToMqtt();
}

constexpr StandardComposeOps kDeviceComposeOps{
    .init_cloud_config = StepInitCloudConfig,
    .init_wifi = StepInitWifi,
    .init_light = StepInitLight,
    .init_status_led = StepInitStatusLed,
    .init_temp_humidity_sensor = StepInitTempHumiditySensor,
    .init_actuator_hub = StepInitActuatorHub,
    .init_sd_storage = StepInitSdStorage,
    .init_audio_output = StepInitAudioOutput,
    .init_motion_sensor = StepInitMotionSensor,
    .init_ota_direct_ab = StepInitOtaDirectAb,
    .init_unified_mqtt = StepInitUnifiedMqtt,
    .init_board_buttons = StepInitBoardButtons,
    .init_lan_onboarding = StepInitLanOnboarding,
    .init_serial_provisioning = StepInitSerialProvisioning,
    .bind_user_app_runtime = StepBindUserAppRuntime,
};

void ShapeStandardHeap(void*) {
    ESP_LOGI(TAG, "Starting RodakOS Standard Product with Board Manager HAL");
    const esp_err_t gpio_isr_ret =
        gpio_install_isr_service(ESP_INTR_FLAG_LOWMED | ESP_INTR_FLAG_IRAM);
    if (gpio_isr_ret != ESP_OK && gpio_isr_ret != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "GPIO ISR service install failed: %s", esp_err_to_name(gpio_isr_ret));
    }
}

bool DisplayStandard(ProductContext& boot_ctx) {
    auto& state = *static_cast<StandardRuntimeState*>(boot_ctx.user_state);
    if (state.display_hooks == nullptr || state.display_hooks->init_display == nullptr) {
        return true;
    }
    return state.display_hooks->init_display(state.display_hooks->context, boot_ctx);
}

void AutoConnectStandardWifi(void* raw_state) {
    auto& state = *static_cast<StandardRuntimeState*>(raw_state);
    WiFiConfig wifi_config;
    std::string saved_ssid;
    std::string saved_password;
    if (wifi_config.LoadCredentials(saved_ssid, saved_password)) {
        state.cached_has_wifi_creds = true;
        if (state.wifi != nullptr) {
            ESP_LOGI(TAG, "Auto-connecting to saved WiFi: %s", saved_ssid.c_str());
            state.wifi->Connect(saved_ssid, saved_password, [](WiFiStatus status) {
                if (status == WiFiStatus::kConnected) {
                    ESP_LOGI(TAG, "Auto-connect successful");
                    ::TimeServiceStartSavedSync();
                } else {
                    ESP_LOGW(TAG, "Auto-connect failed");
                }
            });
        }
    }
}

void RunStandardMainLoop(void* raw_state) {
    auto& state = *static_cast<StandardRuntimeState*>(raw_state);
    if (state.cloud_config != nullptr) {
        rodakos::DeviceCloudConfig boot_cloud;
        state.cloud_config->Load(boot_cloud);
        state.cached_pairing_pending =
            boot_cloud.has_pairing_request && !boot_cloud.aiot_activated;
        state.last_cloud_diag_revision = state.cloud_config->diagnostic_state().revision;
    }
    if (state.app_runtime.has_value()) {
        state.app_runtime->RunLoop();
    }
}

bool ComposeStandardStage(ProductContext& boot_ctx) {
    auto& state = *static_cast<StandardRuntimeState*>(boot_ctx.user_state);
    state.main_task = xTaskGetCurrentTaskHandle();
    state.compose_ctx = StandardCtx{
        .spec = state.spec,
        .ops = &kDeviceComposeOps,
        .runtime_state = &state,
        .boot_ctx = &boot_ctx,
    };
    if (state.compose_fn == nullptr || !state.compose_fn(state.compose_ctx)) {
        ESP_LOGE(TAG, "Standard product composition failed");
        return false;
    }

#if defined(RODAKOS_RELEASE_TESTS) && RODAK_STANDARD_HAS_COMPACT_DISPLAY && \
    RODAKOS_STANDARD_HAS_SERIAL_PROVISIONING
    if (g_release_compact_display != nullptr) {
        rodakos::InstallCompactReleaseScreenMirror({
            .serial_provisioning = state.serial_provisioning,
            .ui = nullptr,
            .lvgl_display = g_release_compact_display,
            .wake_main_loop = DeviceRingDoorbell,
            .wake_main_loop_context = &state,
        });
    }
#endif

    if (state.wifi != nullptr) {
        auto* cloud_config = state.cloud_config;
        state.wifi->SetTrialRequiresCloudCheck([cloud_config]() {
            return cloud_config == nullptr || cloud_config->WiFiTrialRequiresCloudConfirmation();
        });
        if (state.unified_mqtt != nullptr &&
            !state.unified_mqtt->SetWiFiTrialObserver(state.wifi)) {
            ESP_LOGE(TAG, "WiFi trial MQTT observer was not registered");
            return false;
        }
    }

    boot_ctx.wifi_adapter = state.wifi;
#if RODAKOS_STANDARD_HAS_SERIAL_PROVISIONING
    boot_ctx.serial_provisioning_ctx = state.serial_provisioning;
    boot_ctx.start_serial_provisioning = [](void* svc) {
        return static_cast<rodakos::SerialProvisioningService*>(svc)->Start();
    };
#endif
    boot_ctx.mqtt_ctx = state.unified_mqtt;
    boot_ctx.start_mqtt = [](void* svc) {
        return static_cast<rodakos::UnifiedMqttService*>(svc)->Start();
    };
    boot_ctx.ota_ctx = state.ota_update;
    boot_ctx.confirm_running_image = [](void* svc) {
        return static_cast<rodakos::OtaUpdateService*>(svc)->ConfirmRunningImage();
    };
    boot_ctx.wifi_connect_ctx = &state;
    boot_ctx.auto_connect_wifi = AutoConnectStandardWifi;
    boot_ctx.main_loop_ctx = &state;
    boot_ctx.run_main_loop = RunStandardMainLoop;
    return true;
}

bool StartStandardStage(ProductContext& boot_ctx) {
    auto& state = *static_cast<StandardRuntimeState*>(boot_ctx.user_state);
#if RODAKOS_STANDARD_HAS_IOT_KIT && RODAKOS_IOT_ENABLE_TEMP_HUMIDITY_SENSOR
    // Blueprint Section 4.1 Stage 7: start resident lightweight sensors with a bounded first-sample
    // wait (<= 300 ms) so initial telemetry/shadow carries real readings when hardware is attached.
    if (state.sensor_hub != nullptr) {
        if (!state.sensor_hub->Start()) {
            ESP_LOGW(TAG, "SensorHub service failed to start");
        } else {
            uint32_t waited_ms = 0;
            while (waited_ms < kFirstSampleWaitMaxMs) {
                if (state.sensor_hub->GetTempHumiditySnapshot().sequence > 0) {
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(kFirstSamplePollStepMs));
                waited_ms += kFirstSamplePollStepMs;
            }
        }
    }
#endif
    if (state.app_runtime.has_value()) {
        state.app_runtime->StartOnAppMain();
    }
    return true;
}

#if RODAK_STANDARD_HAS_COMPACT_DISPLAY
constexpr const char* kCompactDisplayTag = "CompactDisplay";

// Owned by the esp_lvgl_port global context for the rest of the boot. A failed add_disp leaves the
// port task running exactly as before: esp_lvgl_port 2.8 deinit only requests task exit and its init
// resets the global context, so neither is a safe rollback here.
void* OpenEspLvglCompactDisplay(void*, const CompactDisplayConfig& config) {
    dev_display_lcd_config_t* lcd_cfg = nullptr;
    void* raw_lcd_handle = nullptr;
    if (esp_board_manager_get_device_config("display_lcd",
                                            reinterpret_cast<void**>(&lcd_cfg)) != ESP_OK ||
        lcd_cfg == nullptr ||
        esp_board_manager_get_device_handle("display_lcd", &raw_lcd_handle) != ESP_OK ||
        raw_lcd_handle == nullptr) {
        ESP_LOGW(kCompactDisplayTag,
                 "Compact SPI display_lcd unavailable; continuing in headless-compatible mode");
        return nullptr;
    }

    const auto* lcd_handles = static_cast<const dev_display_lcd_handles_t*>(raw_lcd_handle);
    lvgl_port_cfg_t lvgl_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    lvgl_cfg.task_priority = config.task_priority;
    lvgl_cfg.task_stack = config.task_stack;
#if CONFIG_SOC_CPU_CORES_NUM > 1
    lvgl_cfg.task_affinity = config.task_core;
#endif
    if (lvgl_port_init(&lvgl_cfg) != ESP_OK) {
        ESP_LOGW(kCompactDisplayTag, "lvgl_port_init failed; continuing without compact display");
        return nullptr;
    }

    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = lcd_handles->io_handle,
        .panel_handle = lcd_handles->panel_handle,
        .control_handle = nullptr,
        .buffer_size = static_cast<uint32_t>(lcd_cfg->lcd_width) * config.draw_buffer_rows,
        .double_buffer = true,
        .trans_size = 0,
        .hres = lcd_cfg->lcd_width,
        .vres = lcd_cfg->lcd_height,
        .monochrome = false,
        .rotation = {
            .swap_xy = static_cast<bool>(lcd_cfg->swap_xy),
            .mirror_x = static_cast<bool>(lcd_cfg->mirror_x),
            .mirror_y = static_cast<bool>(lcd_cfg->mirror_y),
        },
        .rounder_cb = nullptr,
        .color_format = LV_COLOR_FORMAT_RGB565,
        .flags = {
            .buff_dma = true,
            .buff_spiram = false,
            .sw_rotate = false,
            .swap_bytes = true,
            .full_refresh = false,
            .direct_mode = false,
        },
    };
    lv_display_t* disp = lvgl_port_add_disp(&disp_cfg);
    if (disp == nullptr) {
        ESP_LOGW(kCompactDisplayTag,
                 "lvgl_port_add_disp returned null; continuing without compact display");
        return nullptr;
    }
    ESP_LOGI(kCompactDisplayTag, "Compact SPI display registered (%ux%u, DMA=%u B)",
             static_cast<unsigned>(lcd_cfg->lcd_width),
             static_cast<unsigned>(lcd_cfg->lcd_height),
             static_cast<unsigned>(disp_cfg.buffer_size * sizeof(uint16_t) * 2));
#if defined(RODAKOS_RELEASE_TESTS) && RODAKOS_STANDARD_HAS_SERIAL_PROVISIONING
    g_release_compact_display = disp;
#endif
    return disp;
}

bool LockEspLvglCompactDisplay(void*, uint32_t timeout_ms) {
    return lvgl_port_lock(timeout_ms);
}

void UnlockEspLvglCompactDisplay(void*) {
    lvgl_port_unlock();
}

constexpr CompactDisplayPortOps kEspLvglCompactDisplayPortOps{
    .context = nullptr,
    .open = OpenEspLvglCompactDisplay,
    .lock = LockEspLvglCompactDisplay,
    .unlock = UnlockEspLvglCompactDisplay,
};
#endif

}  // namespace

#if RODAK_STANDARD_HAS_COMPACT_DISPLAY
const CompactDisplayPortOps& EspLvglCompactDisplayPortOps() {
    return kEspLvglCompactDisplayPortOps;
}
#endif

int RunStandardProduct(const UserAppDescriptor& descriptor,
                       void* user_state,
                       ComposeStandardFn compose_fn,
                       const StandardProductSpec& spec,
                       const StandardDisplayHooks* display_hooks) {
    RODAK_EXT_BSS static StandardRuntimeState state{};
    state.published_app_runtime.store(nullptr, std::memory_order_release);
    state.pending_early_signals.store(0, std::memory_order_release);
    state.button_event_sequence.store(0, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(state.early_events_mutex);
        state.pending_early_event_count = 0;
    }
    state.descriptor = &descriptor;
    state.user_app_state = user_state;
    state.compose_fn = compose_fn;
    state.spec = &spec;
    state.display_hooks = display_hooks;

    const ProductHooks hooks{
        .user_state = &state,
        .early_gate = nullptr,
        .shape_heap = ShapeStandardHeap,
        .display = display_hooks != nullptr ? DisplayStandard : nullptr,
        .compose = ComposeStandardStage,
        .start = StartStandardStage,
        .post_transport = nullptr,
    };
#if defined(RODAKOS_QEMU_SMOKE_ACTIVE) && RODAKOS_QEMU_SMOKE_ACTIVE
    return Run(hooks, &rodakos::QemuSmokeSystemOps()) == BootOutcome::kCompleted ? 0 : 1;
#else
    return Run(hooks) == BootOutcome::kCompleted ? 0 : 1;
#endif
}

}  // namespace rodak
