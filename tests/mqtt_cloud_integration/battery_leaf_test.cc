// Battery Stage B leaf against the real BatteryMonitor and MqttShadowEffectsHandler units.
//
// One source compiles three ways: with the resolved leaf on, with it off (sdkconfig.h has no
// CONFIG_RODAKOS_BATTERY_ADC, as kconfgen writes an unmet or n bool), and as the leaf-off
// negative control whose BatteryMonitor is mutated to report a zero battery. The production
// battery_monitor.cc reads its ADC through this file's Board Manager and calibration stand-in.
#include "test_framework.h"

#include "esp_board_manager_includes.h"
#include "phone_os/battery_monitor.h"
#include "phone_os/mqtt_ota_appearance_handler.h"
#include "phone_os/mqtt_shadow_effects_handler.h"
#include "phone_os/ota_update_service.h"

#include <cJSON.h>

#if defined(RODAK_TEST_BATTERY_COUNTED)
#include "battery_lifecycle.h"
#endif

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace {
struct Peripheral {
    periph_adc_handle_t handle{};
    periph_adc_config_t config{};
    int millivolts = -1;
};
std::map<std::string, Peripheral>& Peripherals() {
    static std::map<std::string, Peripheral> peripherals;
    return peripherals;
}
int calibrations_created = 0;
int calibrations_deleted = 0;
int board_queries = 0;
int reads = 0;
adc_oneshot_unit_ctx_t* const kUnitToken = reinterpret_cast<adc_oneshot_unit_ctx_t*>(0x10);
}  // namespace

namespace battery_fake {
void Reset() {
    Peripherals().clear();
    calibrations_created = calibrations_deleted = board_queries = reads = 0;
}
void SetPeripheral(const char* name, int millivolts) {
    const int channel = static_cast<int>(Peripherals().size()) + 1;
    Peripheral& peripheral = Peripherals()[name];
    peripheral.handle.oneshot = kUnitToken;
    peripheral.config.role = ESP_BOARD_PERIPH_ROLE_ONESHOT;
    peripheral.config.cfg.oneshot.channel_id = channel;
    peripheral.millivolts = millivolts;
}
int CalibrationsCreated() { return calibrations_created; }
int CalibrationsDeleted() { return calibrations_deleted; }
int Reads() { return reads; }
int BoardQueries() { return board_queries; }
}  // namespace battery_fake

bool esp_board_manager_check_name(const char* name) {
    ++board_queries;
    return Peripherals().count(name) != 0;
}
esp_err_t esp_board_manager_get_periph_handle(const char* name, void** handle) {
    auto it = Peripherals().find(name);
    if (it == Peripherals().end()) return ESP_FAIL;
    *handle = &it->second.handle;
    return ESP_OK;
}
esp_err_t esp_board_manager_get_periph_config(const char* name, void** config) {
    auto it = Peripherals().find(name);
    if (it == Peripherals().end()) return ESP_FAIL;
    *config = &it->second.config;
    return ESP_OK;
}
esp_err_t adc_cali_create_scheme_curve_fitting(const adc_cali_curve_fitting_config_t* config,
                                               adc_cali_handle_t* handle) {
    ++calibrations_created;
    *handle = reinterpret_cast<adc_cali_handle_t>(static_cast<intptr_t>(0x100 + config->chan));
    return ESP_OK;
}
esp_err_t adc_cali_delete_scheme_curve_fitting(adc_cali_handle_t) {
    ++calibrations_deleted;
    return ESP_OK;
}
esp_err_t adc_oneshot_get_calibrated_result(adc_oneshot_unit_handle_t unit,
                                            adc_cali_handle_t calibration, adc_channel_t channel,
                                            int* millivolts) {
    ++reads;
    if (unit != kUnitToken || reinterpret_cast<intptr_t>(calibration) != 0x100 + channel) {
        return ESP_FAIL;
    }
    for (const auto& entry : Peripherals()) {
        if (entry.second.config.cfg.oneshot.channel_id == channel) {
            if (entry.second.millivolts < 0) return ESP_FAIL;
            *millivolts = entry.second.millivolts;
            return ESP_OK;
        }
    }
    return ESP_FAIL;
}

using namespace rodakos;

namespace {
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;

class FixedProvider final : public BatteryStateProvider {
public:
    BatterySnapshot Read() override {
        ++reads;
        return {.level_percent = 64, .voltage_mv = 3870, .charging = false, .charging_valid = true};
    }
    int reads = 0;
};

// Telemetry of one handler: the fields the battery path owns, read back from real JSON.
struct BatteryFields {
    bool has_battery = false;
    int battery = -1;
    bool has_charging = false;
    bool charging = false;
};

BatteryFields Telemetry(MqttShadowEffectsHandler& handler) {
    Json root(cJSON_CreateObject(), cJSON_Delete);
    handler.AddTelemetry(root.get());
    BatteryFields fields;
    const cJSON* battery = cJSON_GetObjectItemCaseSensitive(root.get(), "battery");
    const cJSON* charging = cJSON_GetObjectItemCaseSensitive(root.get(), "charging");
    fields.has_battery = battery != nullptr;
    fields.battery = cJSON_IsNumber(battery) ? battery->valueint : -1;
    fields.has_charging = charging != nullptr;
    fields.charging = cJSON_IsTrue(charging);
    return fields;
}

Json ShadowReport(MqttShadowEffectsHandler& handler) {
    OtaUpdateService ota;
    std::mutex mutex;
    MqttOtaAppearanceHandler appearance(ota, mutex);
    std::string identity;
    return Json(cJSON_Parse(handler.BuildShadowReport(appearance, nullptr, identity).c_str()),
                cJSON_Delete);
}

void DeclareBigSmartAdcs(int charge_mv, int divider_mv) {
    battery_fake::Reset();
    battery_fake::SetPeripheral("adc_battery_charge", charge_mv);
    battery_fake::SetPeripheral("adc_battery_voltage", divider_mv);
}
}  // namespace

RODAK_TEST("An injected battery provider is reported whatever the ADC leaf resolved to") {
    DeclareBigSmartAdcs(500, 2050);
    FixedProvider provider;
    MqttShadowEffectsHandler handler(nullptr, &provider, nullptr);
    const BatteryFields fields = Telemetry(handler);
    RODAK_CHECK(fields.has_battery);
    RODAK_CHECK_EQ(fields.battery, 64);
    RODAK_CHECK(fields.has_charging);
    RODAK_CHECK_FALSE(fields.charging);
    RODAK_CHECK_EQ(provider.reads, 1);
    // The fallback ADC path is never touched while a provider is injected.
    RODAK_CHECK_EQ(battery_fake::BoardQueries(), 0);
    RODAK_CHECK_EQ(battery_fake::Reads(), 0);
}

RODAK_TEST("A disabled battery capability omits the fields and reads nothing") {
    DeclareBigSmartAdcs(500, 2050);
    FixedProvider provider;
    MqttShadowEffectsHandler handler(nullptr, &provider, nullptr);
    handler.SetBatteryEnabled(false);
    const BatteryFields fields = Telemetry(handler);
    RODAK_CHECK_FALSE(fields.has_battery);
    RODAK_CHECK_FALSE(fields.has_charging);
    RODAK_CHECK_EQ(provider.reads, 0);
    RODAK_CHECK_EQ(battery_fake::BoardQueries(), 0);
}

RODAK_TEST("A headless-aiot node with no provider never falls back to BatteryMonitor") {
    DeclareBigSmartAdcs(500, 2050);
    MqttShadowEffectsHandler handler(nullptr, nullptr, nullptr);
    const char* features[] = {"light"};
    handler.SetNodeCapabilities({.profile = "headless-aiot", .ota_mode = "direct-ab",
                                 .features = features, .feature_count = 1});
    const BatteryFields fields = Telemetry(handler);
    RODAK_CHECK_FALSE(fields.has_battery);
    RODAK_CHECK_FALSE(fields.has_charging);
    RODAK_CHECK_EQ(battery_fake::BoardQueries(), 0);
}

#if defined(RODAK_TEST_BATTERY_LEAF_ON)
RODAK_TEST("Leaf on: the BigSmart ADC fallback measures and reports battery and charging") {
    DeclareBigSmartAdcs(500, 2050);
    {
        MqttShadowEffectsHandler handler(nullptr, nullptr, nullptr);
        const BatteryFields fields = Telemetry(handler);
        // 2050 mV at the divider is 4100 mV at the cell, which the discharge curve puts at 90 %.
        RODAK_CHECK(fields.has_battery);
        RODAK_CHECK_EQ(fields.battery, 90);
        RODAK_CHECK(fields.has_charging);
        RODAK_CHECK(fields.charging);
        RODAK_CHECK_EQ(battery_fake::CalibrationsCreated(), 2);
        RODAK_CHECK_EQ(battery_fake::Reads(), 30);
        const Json shadow = ShadowReport(handler);
        RODAK_CHECK_EQ(cJSON_GetObjectItemCaseSensitive(shadow.get(), "battery")->valueint, 90);
    }
    RODAK_CHECK_EQ(battery_fake::CalibrationsDeleted(), 2);
}

RODAK_TEST("Leaf on: a failed or missing ADC still omits the unverified field") {
    DeclareBigSmartAdcs(1500, -1);
    MqttShadowEffectsHandler handler(nullptr, nullptr, nullptr);
    BatteryFields fields = Telemetry(handler);
    RODAK_CHECK_FALSE(fields.has_battery);
    RODAK_CHECK(fields.has_charging);
    RODAK_CHECK_FALSE(fields.charging);

    battery_fake::Reset();
    MqttShadowEffectsHandler no_adc(nullptr, nullptr, nullptr);
    fields = Telemetry(no_adc);
    RODAK_CHECK_FALSE(fields.has_battery);
    RODAK_CHECK_FALSE(fields.has_charging);
    RODAK_CHECK_EQ(battery_fake::CalibrationsCreated(), 0);
}
#else
RODAK_TEST("Leaf off: BatteryMonitor reads no ADC and the payload omits battery and charging") {
    // The same declared peripherals the leaf-on build measures.
    DeclareBigSmartAdcs(500, 2050);
    {
        // The wire comes first: it is what the guessed-zero negative control must trip.
        MqttShadowEffectsHandler handler(nullptr, nullptr, nullptr);
        const BatteryFields fields = Telemetry(handler);
        RODAK_CHECK_FALSE(fields.has_battery);
        RODAK_CHECK_FALSE(fields.has_charging);
        const Json shadow = ShadowReport(handler);
        RODAK_CHECK(shadow != nullptr);
        RODAK_CHECK(cJSON_GetObjectItemCaseSensitive(shadow.get(), "battery") == nullptr);
        RODAK_CHECK(cJSON_GetObjectItemCaseSensitive(shadow.get(), "charging") == nullptr);

        BatteryMonitor monitor;
        const BatterySnapshot snapshot = monitor.Read();
        RODAK_CHECK_EQ(snapshot.level_percent, -1);
        RODAK_CHECK_EQ(snapshot.voltage_mv, -1);
        RODAK_CHECK_FALSE(snapshot.charging_valid);
    }
    RODAK_CHECK_EQ(battery_fake::BoardQueries(), 0);
    RODAK_CHECK_EQ(battery_fake::CalibrationsCreated(), 0);
    RODAK_CHECK_EQ(battery_fake::CalibrationsDeleted(), 0);
    RODAK_CHECK_EQ(battery_fake::Reads(), 0);
}
#endif

#if defined(RODAK_TEST_BATTERY_LIFECYCLE)
// BatteryMonitor's mutex is counted here (CMakeLists.txt swaps its type in a generated copy of
// battery_monitor.h): on the device each one is a pthread_mutex_init, a heap block and a FreeRTOS
// mutex, so the count is the resource the handler's battery storage must not duplicate.
namespace {
class CountedProvider final : public BatteryStateProvider {
public:
    ~CountedProvider() override { ++destroyed; }
    BatterySnapshot Read() override {
        ++reads;
        return {.level_percent = 41, .voltage_mv = 3720, .charging = true, .charging_valid = true};
    }
    int reads = 0;
    static inline int destroyed = 0;
};

void ResetLifecycle() {
    battery_lifecycle::constructed = 0;
    battery_lifecycle::destroyed = 0;
    CountedProvider::destroyed = 0;
}

const char* const kLifecycleFeatures[] = {"light"};
const MqttNodeCapabilities kHeadlessCapabilities{.profile = "headless-aiot", .ota_mode = "direct-ab",
                                                 .features = kLifecycleFeatures, .feature_count = 1};
const MqttNodeCapabilities kHybridCapabilities{.profile = "hybrid-aiot", .ota_mode = "direct-ab",
                                               .features = kLifecycleFeatures, .feature_count = 1};
}  // namespace

RODAK_TEST("Lifecycle: an injected provider is borrowed and no fallback monitor ever exists") {
    ResetLifecycle();
    DeclareBigSmartAdcs(500, 2050);
    {
        CountedProvider provider;
        {
            MqttShadowEffectsHandler handler(nullptr, &provider, nullptr);
            RODAK_CHECK_EQ(battery_lifecycle::constructed, 0);
            const BatteryFields fields = Telemetry(handler);
            RODAK_CHECK(fields.has_battery);
            RODAK_CHECK_EQ(fields.battery, 41);
            RODAK_CHECK(fields.charging);
            handler.SetNodeCapabilities(kHeadlessCapabilities);
            RODAK_CHECK_EQ(Telemetry(handler).battery, 41);
            RODAK_CHECK_EQ(provider.reads, 2);
        }
        RODAK_CHECK_EQ(battery_lifecycle::constructed, 0);
        RODAK_CHECK_EQ(battery_lifecycle::destroyed, 0);
        // The handler's end leaves the borrowed provider alive and usable.
        RODAK_CHECK_EQ(CountedProvider::destroyed, 0);
        RODAK_CHECK_EQ(provider.Read().level_percent, 41);
    }
    RODAK_CHECK_EQ(CountedProvider::destroyed, 1);
    RODAK_CHECK_EQ(battery_fake::BoardQueries(), 0);
    RODAK_CHECK_EQ(battery_fake::Reads(), 0);
}

RODAK_TEST("Lifecycle: without a provider the handler owns exactly one in-place monitor") {
    ResetLifecycle();
    DeclareBigSmartAdcs(500, 2050);
    {
        MqttShadowEffectsHandler handler(nullptr, nullptr, nullptr);
        RODAK_CHECK_EQ(battery_lifecycle::constructed, 1);
        // Capabilities arrive after construction: unconfigured and hybrid nodes read the
        // fallback, a headless node omits the fields, and clearing restores the fallback.
        const BatteryFields unconfigured = Telemetry(handler);
        handler.SetNodeCapabilities(kHybridCapabilities);
        const BatteryFields hybrid = Telemetry(handler);
        const int reads_before_headless = battery_fake::Reads();
        handler.SetNodeCapabilities(kHeadlessCapabilities);
        const BatteryFields headless = Telemetry(handler);
        RODAK_CHECK_FALSE(headless.has_battery);
        RODAK_CHECK_FALSE(headless.has_charging);
        RODAK_CHECK_EQ(battery_fake::Reads(), reads_before_headless);
        handler.ClearNodeCapabilities();
        const BatteryFields cleared = Telemetry(handler);
#if defined(RODAK_TEST_BATTERY_LEAF_ON)
        RODAK_CHECK(unconfigured.has_battery);
        RODAK_CHECK_EQ(unconfigured.battery, 90);
        RODAK_CHECK(hybrid.has_battery);
        RODAK_CHECK(cleared.has_battery);
        RODAK_CHECK_EQ(battery_fake::CalibrationsCreated(), 2);
#else
        RODAK_CHECK_FALSE(unconfigured.has_battery || hybrid.has_battery || cleared.has_battery);
        RODAK_CHECK_EQ(battery_fake::BoardQueries(), 0);
#endif
        RODAK_CHECK_EQ(battery_lifecycle::constructed, 1);
        RODAK_CHECK_EQ(battery_lifecycle::destroyed, 0);
    }
    RODAK_CHECK_EQ(battery_lifecycle::destroyed, 1);
#if defined(RODAK_TEST_BATTERY_LEAF_ON)
    RODAK_CHECK_EQ(battery_fake::CalibrationsDeleted(), 2);
#endif
}

RODAK_TEST("Lifecycle: two handlers without a provider never share a monitor") {
    ResetLifecycle();
    {
        MqttShadowEffectsHandler first(nullptr, nullptr, nullptr);
        MqttShadowEffectsHandler second(nullptr, nullptr, nullptr);
        RODAK_CHECK_EQ(battery_lifecycle::constructed, 2);
    }
    RODAK_CHECK_EQ(battery_lifecycle::destroyed, 2);
}

RODAK_TEST("Lifecycle: disabled battery reads nothing from either storage") {
    ResetLifecycle();
    DeclareBigSmartAdcs(500, 2050);
    CountedProvider provider;
    {
        MqttShadowEffectsHandler borrowed(nullptr, &provider, nullptr);
        MqttShadowEffectsHandler owned(nullptr, nullptr, nullptr);
        borrowed.SetBatteryEnabled(false);
        owned.SetBatteryEnabled(false);
        const BatteryFields borrowed_fields = Telemetry(borrowed);
        const BatteryFields owned_fields = Telemetry(owned);
        RODAK_CHECK_FALSE(borrowed_fields.has_battery || borrowed_fields.has_charging);
        RODAK_CHECK_FALSE(owned_fields.has_battery || owned_fields.has_charging);
        RODAK_CHECK_EQ(battery_lifecycle::constructed, 1);
    }
    RODAK_CHECK_EQ(provider.reads, 0);
    RODAK_CHECK_EQ(battery_fake::BoardQueries(), 0);
    RODAK_CHECK_EQ(battery_fake::Reads(), 0);
    RODAK_CHECK_EQ(battery_lifecycle::destroyed, 1);
    RODAK_CHECK_EQ(CountedProvider::destroyed, 0);
}
#endif

#if defined(RODAK_TEST_STANDARD_WIRING)
// The Standard runtime's StepInitUnifiedMqtt and its provider prelude, cut verbatim from
// main/standard_product_runtime.cc by CMakeLists.txt (or one of its mutants). The step constructs
// rodakos::UnifiedMqttService; here that name is a recorder that keeps the constructor's provider
// argument and forwards it, as the service does, to a real MqttShadowEffectsHandler. The ADC leaf
// is on and the BigSmart ADCs are declared, so the handler's own BatteryMonitor fallback would
// report a battery too: telemetry alone cannot tell an injected provider from a null one.
#include "phone_os/rodakos_platform.h"
#include "phone_os/standard_product_runner.h"

#if !defined(RODAK_TEST_BATTERY_LEAF_ON) || !defined(RODAK_TEST_BATTERY_COUNTED)
#error "The Standard wiring harness needs the battery leaf on and the counted monitor"
#endif

namespace rodakos {
struct StandardWiringCloud {};

class RecordingUnifiedMqttService {
public:
    RecordingUnifiedMqttService(StandardWiringCloud&, OtaUpdateService&,
                                MqttVolumeOutputBinding audio_output,
                                BatteryStateProvider* battery_provider, LightService* light_service)
        : shadow_effects(audio_output, battery_provider, light_service),
          provider(battery_provider) {
        ++constructions;
    }
    void SetBatteryEnabled(bool enabled) {
        ++battery_enable_calls;
        shadow_effects.SetBatteryEnabled(enabled);
    }

    MqttShadowEffectsHandler shadow_effects;
    BatteryStateProvider* const provider;
    int battery_enable_calls = 0;
    static inline int constructions = 0;
};
}  // namespace rodakos

namespace rodak {
namespace {
struct StandardRuntimeState {
    rodakos::StandardWiringCloud* cloud_config = nullptr;
    rodakos::OtaUpdateService* ota_update = nullptr;
    rodakos::LightService* light = nullptr;
    rodakos::RecordingUnifiedMqttService* unified_mqtt = nullptr;
};
}  // namespace
}  // namespace rodak

#define RODAKOS_STANDARD_HAS_IOT_KIT 0
#define UnifiedMqttService RecordingUnifiedMqttService
#include "standard_battery_step.inc"
#undef UnifiedMqttService

namespace {
struct StandardWiring {
    bool step_ok = false;
    rodakos::RecordingUnifiedMqttService* service = nullptr;
    rodakos::BatteryStateProvider* provider = nullptr;
    int board_queries_during_init = 0;
    int reads_during_init = 0;
    int monitors_constructed = 0;
    int monitors_destroyed = 0;
};

// The step's objects are boot-lifetime statics, so the composition runs once per process.
const StandardWiring& Wiring() {
    static const StandardWiring wiring = [] {
        DeclareBigSmartAdcs(500, 2050);
        static rodakos::StandardWiringCloud cloud;
        static OtaUpdateService ota;
        static rodak::StandardRuntimeState state;
        state.cloud_config = &cloud;
        state.ota_update = &ota;
        static rodak::StandardProductSpec spec;
        spec.product_name = "standard_battery_wiring";
        spec.board_name = "rymcu_bigsmart";
        spec.profile = "hybrid-aiot";
        spec.capabilities.battery = RODAK_TEST_WIRING_SPEC == 2;
        rodak::StandardCtx ctx;
        ctx.spec = RODAK_TEST_WIRING_SPEC == 0 ? nullptr : &spec;
        ctx.runtime_state = &state;
        StandardWiring result;
        const int constructed_before = battery_lifecycle::constructed;
        const int destroyed_before = battery_lifecycle::destroyed;
        result.step_ok = rodak::StepInitUnifiedMqtt(ctx);
        result.monitors_constructed = battery_lifecycle::constructed - constructed_before;
        result.monitors_destroyed = battery_lifecycle::destroyed - destroyed_before;
        result.board_queries_during_init = battery_fake::BoardQueries();
        result.reads_during_init = battery_fake::Reads();
        result.service = state.unified_mqtt;
        if (result.service != nullptr) {
            result.provider = result.service->provider;
            // The bind stage reports the spec's profile; hybrid keeps the handler's fallback live.
            const char* features[] = {"display.compact"};
            result.service->shadow_effects.SetNodeCapabilities(
                {.profile = spec.profile, .ota_mode = "direct-ab", .features = features,
                 .feature_count = 1});
        }
        return result;
    }();
    return wiring;
}
}  // namespace

RODAK_TEST("Standard runtime injects its long-lived BatteryMonitor only for a validated claim") {
    const StandardWiring& wiring = Wiring();
    RODAK_CHECK(wiring.step_ok);
    RODAK_CHECK(wiring.service != nullptr);
    RODAK_CHECK_EQ(rodakos::RecordingUnifiedMqttService::constructions, 1);
#if RODAK_TEST_WIRING_EXPECT_INJECTED
    RODAK_CHECK(wiring.provider != nullptr);
    RODAK_CHECK(dynamic_cast<BatteryMonitor*>(wiring.provider) != nullptr);
    RODAK_CHECK(wiring.service->shadow_effects.battery_enabled());
#else
    RODAK_CHECK(wiring.provider == nullptr);
    RODAK_CHECK_FALSE(wiring.service->shadow_effects.battery_enabled());
#endif
    // One monitor either way: the injected static one, or the handler's own fallback. The
    // handler never builds its fallback beside an injected provider, not even briefly.
    RODAK_CHECK_EQ(wiring.monitors_constructed, 1);
    RODAK_CHECK_EQ(wiring.monitors_destroyed, 0);
    RODAK_CHECK_EQ(wiring.service->battery_enable_calls, 1);
    // Composition only wires the monitor; the first ADC access is the first telemetry read.
    RODAK_CHECK_EQ(wiring.board_queries_during_init, 0);
    RODAK_CHECK_EQ(wiring.reads_during_init, 0);
}

RODAK_TEST("Standard runtime telemetry reports battery only for a validated claim") {
    const StandardWiring& wiring = Wiring();
    RODAK_CHECK(wiring.service != nullptr);
    MqttShadowEffectsHandler& handler = wiring.service->shadow_effects;
    const BatteryFields fields = Telemetry(handler);
    const Json shadow = ShadowReport(handler);
    RODAK_CHECK(shadow != nullptr);
#if RODAK_TEST_WIRING_EXPECT_INJECTED
    // 2050 mV at the divider is 4100 mV at the cell: 90 %, charging below the 800 mV threshold.
    RODAK_CHECK(fields.has_battery);
    RODAK_CHECK_EQ(fields.battery, 90);
    RODAK_CHECK(fields.has_charging);
    RODAK_CHECK(fields.charging);
    RODAK_CHECK_EQ(cJSON_GetObjectItemCaseSensitive(shadow.get(), "battery")->valueint, 90);
#else
    RODAK_CHECK_FALSE(fields.has_battery);
    RODAK_CHECK_FALSE(fields.has_charging);
    RODAK_CHECK(cJSON_GetObjectItemCaseSensitive(shadow.get(), "battery") == nullptr);
    RODAK_CHECK(cJSON_GetObjectItemCaseSensitive(shadow.get(), "charging") == nullptr);
    RODAK_CHECK_EQ(battery_fake::BoardQueries(), 0);
    RODAK_CHECK_EQ(battery_fake::Reads(), 0);
#endif
}
#endif
