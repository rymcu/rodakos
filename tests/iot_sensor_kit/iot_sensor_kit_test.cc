#include "service_fixture.h"

#include "diagnostics_support.h"
#include "fake_gpio.h"
#include "fake_i2c.h"
#include "iot_kit/actuator_hub.h"
#include "iot_kit/headless_status_led.h"
#include "iot_kit/relay_gpio_driver.h"
#include "iot_kit/sensor_hub_mqtt_provider.h"
#include "iot_kit/sensor_hub_service.h"
#include "iot_kit/temp_humidity_i2c_sensor.h"
#include "phone_os/mqtt_ota_appearance_handler.h"
#include "phone_os/mqtt_shadow_effects_handler.h"

#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>
#include <vector>

using namespace rodakos;
using namespace mqtt_host;

namespace {

size_t CountSensorDriverLogs() {
    return fake_i2c::SensorLogCount();
}

class StaticSensorProvider final : public MqttSensorStateProvider {
public:
    MqttTempHumidityReport report;
    MqttTempHumidityReport ReadTempHumidity() override { return report; }
};

class CountingBatteryProvider final : public BatteryStateProvider {
public:
    std::atomic<unsigned> reads{0};
    BatterySnapshot snapshot{.level_percent = 87, .voltage_mv = 4050, .charging = true, .charging_valid = true};
    BatterySnapshot Read() override {
        ++reads;
        return snapshot;
    }
};

class ProgrammableSensor final : public ITempHumiditySensor {
public:
    void SetNext(SensorReadStatus status,
                 const char* model,
                 uint8_t address,
                 float temp_c,
                 float hum_rh) {
        std::lock_guard<std::mutex> lock(mutex_);
        status_ = status;
        std::memset(model_, 0, sizeof(model_));
        if (model != nullptr) {
            std::snprintf(model_, sizeof(model_), "%s", model);
        }
        address_ = address;
        temp_c_ = temp_c;
        hum_rh_ = hum_rh;
    }

    unsigned sample_calls() const { return calls_.load(); }

    SensorReadStatus Sample(TempHumiditySnapshot& out, int64_t now_ms) override {
        ++calls_;
        std::lock_guard<std::mutex> lock(mutex_);
        out = {};
        out.status = status_;
        std::memcpy(out.model, model_, sizeof(out.model));
        out.i2c_address = address_;
        out.temperature_c = temp_c_;
        out.humidity_rh = hum_rh_;
        out.sample_time_ms = now_ms;
        return out.status;
    }

private:
    std::mutex mutex_;
    SensorReadStatus status_ = SensorReadStatus::kOffline;
    char model_[16] = {};
    uint8_t address_ = 0;
    float temp_c_ = 0.0f;
    float hum_rh_ = 0.0f;
    std::atomic<unsigned> calls_{0};
};

}  // namespace

RODAK_TEST("TempHumidityI2cSensor stays quiet while offline and hot-plugs SHT3x and AHT20 cleanly") {
    ResetGuard reset;
    fake_i2c::Reset();
    ResetDiagnosticLogs();

    {
        TempHumidityI2cSensor sensor;
        TempHumiditySnapshot snap{};

        // Bare DevKit boot with no sensor wired: logs once, zero spam on repeated re-probes.
        RODAK_CHECK(sensor.Sample(snap, 1000) == SensorReadStatus::kOffline);
        RODAK_CHECK_EQ(CountSensorDriverLogs(), 1u);
        for (int i = 0; i < 6; ++i) {
            RODAK_CHECK(sensor.Sample(snap, 2000 + i * 1000) == SensorReadStatus::kOffline);
        }
        RODAK_CHECK_EQ(CountSensorDriverLogs(), 1u);
        RODAK_CHECK_EQ(fake_i2c::BusRefCount(), 1);
        RODAK_CHECK_EQ(fake_i2c::ActiveDeviceNodes(), 0u);

        // Hot-plug SHT3x at secondary address 0x45: auto-probed and read cleanly.
        fake_i2c::AttachSht3x(0x45, 23.6f, 48.2f);
        RODAK_CHECK(sensor.Sample(snap, 10000) == SensorReadStatus::kOk);
        RODAK_CHECK_EQ(std::string(snap.model), "sht3x");
        RODAK_CHECK_EQ(snap.i2c_address, 0x45u);
        RODAK_CHECK(std::fabs(snap.temperature_c - 23.6f) < 0.05f);
        RODAK_CHECK(std::fabs(snap.humidity_rh - 48.2f) < 0.05f);
        RODAK_CHECK_EQ(CountSensorDriverLogs(), 2u);

        // Consecutive healthy reads emit zero extra transition logs.
        fake_i2c::SetReadings(0x45, 24.1f, 49.0f);
        RODAK_CHECK(sensor.Sample(snap, 20000) == SensorReadStatus::kOk);
        RODAK_CHECK_EQ(CountSensorDriverLogs(), 2u);

        // Corrupt CRC transitions to kError with zeroed values (never guessed), then recovers.
        fake_i2c::SetCorruptCrc(0x45, true);
        RODAK_CHECK(sensor.Sample(snap, 30000) == SensorReadStatus::kError);
        RODAK_CHECK_EQ(snap.temperature_c, 0.0f);
        RODAK_CHECK_EQ(snap.humidity_rh, 0.0f);
        RODAK_CHECK_EQ(CountSensorDriverLogs(), 3u);

        fake_i2c::SetCorruptCrc(0x45, false);
        RODAK_CHECK(sensor.Sample(snap, 40000) == SensorReadStatus::kOk);
        RODAK_CHECK_EQ(CountSensorDriverLogs(), 4u);

        // Hot-unplug SHT3x, then wire an uncalibrated AHT20 at 0x38 with 1 busy status poll.
        fake_i2c::DetachAddress(0x45);
        RODAK_CHECK(sensor.Sample(snap, 50000) == SensorReadStatus::kOffline);
        RODAK_CHECK_EQ(fake_i2c::ActiveDeviceNodes(), 0u);
        RODAK_CHECK_EQ(CountSensorDriverLogs(), 5u);

        fake_i2c::AttachAht20(26.4f, 61.5f, /*calibrated=*/false, /*busy_reads=*/1);
        RODAK_CHECK(sensor.Sample(snap, 60000) == SensorReadStatus::kOk);
        RODAK_CHECK_EQ(std::string(snap.model), "aht20");
        RODAK_CHECK_EQ(snap.i2c_address, 0x38u);
        RODAK_CHECK(std::fabs(snap.temperature_c - 26.4f) < 0.05f);
        RODAK_CHECK(std::fabs(snap.humidity_rh - 61.5f) < 0.05f);
        RODAK_CHECK_EQ(fake_i2c::EndpointState(0x38).init_commands, 1u);
        RODAK_CHECK_EQ(CountSensorDriverLogs(), 6u);
    }

    // Destructor releases active I2C device node and unrefs Board Manager peripheral handle.
    RODAK_CHECK_EQ(fake_i2c::ActiveDeviceNodes(), 0u);
    RODAK_CHECK_EQ(fake_i2c::BusRefCount(), 0);
}

RODAK_TEST("SensorHubService enforces delta thresholds, 2s rate limit, and immediate button sample") {
    ProgrammableSensor fake_sensor;
    SensorHubService hub(&fake_sensor, {
        .poll_interval_ms = 10000,
        .min_notify_interval_ms = 2000,
        .temp_delta_threshold_c = 0.2f,
        .humidity_delta_threshold_rh = 1.0f,
    });

    std::mutex events_mutex;
    std::vector<TempHumiditySnapshot> notified;
    hub.SetSignificantChangeCallback([&](const TempHumiditySnapshot& snap) {
        std::lock_guard<std::mutex> lock(events_mutex);
        notified.push_back(snap);
    });

    // Initial offline sample establishes baseline quietly without spurious notification.
    fake_sensor.SetNext(SensorReadStatus::kOffline, "", 0, 0.0f, 0.0f);
    hub.PollOnce(1000);
    RODAK_CHECK_EQ(notified.size(), 0u);
    RODAK_CHECK_EQ(hub.GetTempHumiditySnapshot().sequence, 1u);

    // Offline -> Ok notifies immediately.
    fake_sensor.SetNext(SensorReadStatus::kOk, "sht3x", 0x44, 25.1f, 50.0f);
    hub.PollOnce(2000);
    RODAK_CHECK_EQ(notified.size(), 1u);

    // Sub-threshold drift (+0.15 C, +0.8 %RH) does not notify.
    fake_sensor.SetNext(SensorReadStatus::kOk, "sht3x", 0x44, 25.25f, 50.8f);
    hub.PollOnce(5000);
    RODAK_CHECK_EQ(notified.size(), 1u);

    // Exact +0.2 C step (25.1f -> 25.3f) triggers notification.
    fake_sensor.SetNext(SensorReadStatus::kOk, "sht3x", 0x44, 25.3f, 50.8f);
    hub.PollOnce(6000);
    RODAK_CHECK_EQ(notified.size(), 2u);

    // Rapid +1.5 %RH jump 500 ms later (< 2000 ms) is rate-limited, then flushes once due.
    fake_sensor.SetNext(SensorReadStatus::kOk, "sht3x", 0x44, 25.3f, 52.5f);
    hub.PollOnce(6500);
    RODAK_CHECK_EQ(notified.size(), 2u);
    hub.FlushRateLimitedNotification(7999);
    RODAK_CHECK_EQ(notified.size(), 2u);
    hub.FlushRateLimitedNotification(8000);
    RODAK_CHECK_EQ(notified.size(), 3u);
    RODAK_CHECK(std::fabs(notified.back().humidity_rh - 52.5f) < 0.01f);

    // Live worker thread wakes immediately on RequestImmediateSample(force_notify=true).
    RODAK_CHECK(hub.Start());
    RODAK_CHECK(WaitUntil([&]() { return fake_sensor.sample_calls() >= 6u; }));
    const size_t before_click = [&]() {
        std::lock_guard<std::mutex> lock(events_mutex);
        return notified.size();
    }();
    hub.RequestImmediateSample(true);
    RODAK_CHECK(WaitUntil([&]() {
        std::lock_guard<std::mutex> lock(events_mutex);
        return notified.size() > before_click;
    }));
    hub.Stop();
    RODAK_CHECK_FALSE(hub.IsRunning());
}

RODAK_TEST("BigSmart default BuildShadowReport stays 100% byte-identical while headless extensions never guess values") {
    ResetGuard reset;
    DeviceCloudConfigService cloud;
    OtaUpdateService ota;
    std::mutex mqtt_mutex;
    MqttOtaAppearanceHandler appearance(ota, mqtt_mutex);
    AudioOutputService audio;
    CountingBatteryProvider battery;
    LightService lights;
    lights.Init();

    MqttShadowEffectsHandler baseline_handler(&audio, &battery, &lights);
    std::string baseline_identity;
    const std::string baseline_report =
        baseline_handler.BuildShadowReport(appearance, nullptr, baseline_identity);

    // Baseline BigSmart report has neither capabilities nor sensors.
    const auto baseline_json = Parse(baseline_report);
    RODAK_CHECK(Get(baseline_json.get(), "capabilities") == nullptr);
    RODAK_CHECK(Get(baseline_json.get(), "sensors") == nullptr);
    RODAK_CHECK_EQ(Get(baseline_json.get(), "battery")->valueint, 87);
    RODAK_CHECK_EQ(battery.reads.load(), 1u);

    // Clearing capabilities returns output to exact byte-identity with untouched BigSmart handler.
    MqttShadowEffectsHandler toggled_handler(&audio, &battery, &lights);
    {
        const char* local_features[] = {"light", "button", "sensor.temp_humidity"};
        toggled_handler.SetNodeCapabilities({
            .profile = "headless-aiot",
            .ota_mode = "direct-ab",
            .features = local_features,
            .feature_count = 3,
        });
    }
    toggled_handler.ClearNodeCapabilities();
    std::string toggled_identity;
    RODAK_CHECK_EQ(toggled_handler.BuildShadowReport(appearance, nullptr, toggled_identity),
                   baseline_report);

    // Headless handler with SetBatteryEnabled(false) skips battery reads and emits capabilities + sensors.
    CountingBatteryProvider disabled_battery;
    MqttShadowEffectsHandler headless_handler(nullptr, &disabled_battery, &lights);
    headless_handler.SetBatteryEnabled(false);
    {
        // Stack-local feature array verifies StoredCapabilities deep-copies strings safely.
        std::string dynamic_feature = "sensor.temp_humidity";
        const char* local_features[] = {"light", "button", dynamic_feature.c_str()};
        headless_handler.SetNodeCapabilities({
            .profile = "headless-aiot",
            .ota_mode = "direct-ab",
            .features = local_features,
            .feature_count = 3,
        });
    }

    StaticSensorProvider sensor_provider;
    sensor_provider.report = {
        .present = true,
        .valid = false,
        .status = "offline",
        .model = nullptr,
        .address = nullptr,
        .temperature_c = 99.9,
        .humidity_rh = 88.8,
    };
    headless_handler.SetSensorProvider(&sensor_provider);

    // Offline sensor: telemetry omits "sensors" completely; shadow reports status="offline" with NO numbers!
    cJSON* offline_telemetry = cJSON_CreateObject();
    headless_handler.AddTelemetry(offline_telemetry);
    RODAK_CHECK(Get(offline_telemetry, "sensors") == nullptr);
    RODAK_CHECK(Get(offline_telemetry, "battery") == nullptr);
    cJSON_Delete(offline_telemetry);
    RODAK_CHECK_EQ(disabled_battery.reads.load(), 0u);

    std::string headless_identity;
    const auto offline_shadow =
        Parse(headless_handler.BuildShadowReport(appearance, nullptr, headless_identity));
    RODAK_CHECK(Get(offline_shadow.get(), "battery") == nullptr);
    const cJSON* caps = Get(offline_shadow.get(), "capabilities");
    RODAK_CHECK(cJSON_IsObject(caps));
    RODAK_CHECK_EQ(std::string(cJSON_GetStringValue(Get(caps, "profile"))), "headless-aiot");
    RODAK_CHECK_EQ(std::string(cJSON_GetStringValue(Get(caps, "ota_mode"))), "direct-ab");
    RODAK_CHECK_EQ(cJSON_GetArraySize(Get(caps, "features")), 3);

    const cJSON* offline_sensors = Get(offline_shadow.get(), "sensors");
    RODAK_CHECK(cJSON_IsObject(offline_sensors));
    RODAK_CHECK(Get(offline_sensors, "temperature_c") == nullptr);
    RODAK_CHECK(Get(offline_sensors, "humidity_rh") == nullptr);
    const cJSON* offline_th = Get(offline_sensors, "temp_humidity");
    RODAK_CHECK_EQ(std::string(cJSON_GetStringValue(Get(offline_th, "status"))), "offline");
    RODAK_CHECK(Get(offline_th, "temperature_c") == nullptr);
    RODAK_CHECK(Get(offline_th, "humidity_rh") == nullptr);

    // Even if a faulty caller marks valid=true with NaN or out-of-range numbers, handler refuses to emit numbers!
    sensor_provider.report.valid = true;
    sensor_provider.report.status = "error";
    sensor_provider.report.temperature_c = std::numeric_limits<double>::quiet_NaN();
    cJSON* nan_telemetry = cJSON_CreateObject();
    headless_handler.AddTelemetry(nan_telemetry);
    RODAK_CHECK(Get(nan_telemetry, "sensors") == nullptr);
    cJSON_Delete(nan_telemetry);

    // Valid sensor reading: rounded to 0.1 in both telemetry and shadow report.
    sensor_provider.report = {
        .present = true,
        .valid = true,
        .status = "ok",
        .model = "aht20",
        .address = "0x38",
        .temperature_c = 24.66,
        .humidity_rh = 53.24,
    };
    cJSON* ok_telemetry = cJSON_CreateObject();
    headless_handler.AddTelemetry(ok_telemetry);
    const cJSON* tele_sensors = Get(ok_telemetry, "sensors");
    RODAK_CHECK(cJSON_IsObject(tele_sensors));
    RODAK_CHECK(std::fabs(Get(tele_sensors, "temperature_c")->valuedouble - 24.7) < 1e-6);
    RODAK_CHECK(std::fabs(Get(tele_sensors, "humidity_rh")->valuedouble - 53.2) < 1e-6);
    const cJSON* tele_th = Get(tele_sensors, "temp_humidity");
    RODAK_CHECK_EQ(std::string(cJSON_GetStringValue(Get(tele_th, "status"))), "ok");
    RODAK_CHECK_EQ(std::string(cJSON_GetStringValue(Get(tele_th, "model"))), "aht20");
    RODAK_CHECK_EQ(std::string(cJSON_GetStringValue(Get(tele_th, "address"))), "0x38");
    cJSON_Delete(ok_telemetry);
}

RODAK_TEST("UnifiedMqttService RequestShadowReport and RequestTelemetryPublish stream live SensorHub snapshots") {
    Fixture fixture;
    ProgrammableSensor sensor;
    sensor.SetNext(SensorReadStatus::kOk, "sht3x", 0x44, 22.84f, 44.12f);
    SensorHubService hub(&sensor);
    hub.PollOnce(1000);
    SensorHubMqttProvider provider(hub);

    const char* kFeatures[] = {"light", "button", "sensor.temp_humidity"};
    fixture.service.SetSensorProvider(&provider);
    fixture.service.SetNodeCapabilities({
        .profile = "headless-aiot",
        .ota_mode = "direct-ab",
        .features = kFeatures,
        .feature_count = 3,
    });
    fixture.Start();

    const std::string tele_topic = Config().mqtt_topic_telemetry;
    const std::string shadow_topic = Config().mqtt_topic_shadow_report;

    sensor.SetNext(SensorReadStatus::kOk, "sht3x", 0x44, 27.36f, 61.94f);
    hub.PollOnce(4000);

    const size_t before = Publications().size();
    fixture.service.RequestTelemetryPublish();
    fixture.service.RequestShadowReport();

    std::string tele_payload;
    std::string shadow_payload;
    RODAK_CHECK(WaitUntil([&]() {
        const auto items = Publications();
        for (size_t i = before; i < items.size(); ++i) {
            if (items[i].topic == tele_topic) {
                tele_payload = items[i].payload;
            } else if (items[i].topic == shadow_topic) {
                shadow_payload = items[i].payload;
            }
        }
        return !tele_payload.empty() && !shadow_payload.empty();
    }));

    const auto tele_json = Parse(tele_payload);
    const cJSON* tele_sensors = Get(tele_json.get(), "sensors");
    RODAK_CHECK(cJSON_IsObject(tele_sensors));
    RODAK_CHECK(std::fabs(Get(tele_sensors, "temperature_c")->valuedouble - 27.4) < 1e-6);
    RODAK_CHECK(std::fabs(Get(tele_sensors, "humidity_rh")->valuedouble - 61.9) < 1e-6);

    const auto shadow_json = Parse(shadow_payload);
    const cJSON* shadow_sensors = Get(shadow_json.get(), "sensors");
    RODAK_CHECK(cJSON_IsObject(shadow_sensors));
    RODAK_CHECK(std::fabs(Get(shadow_sensors, "temperature_c")->valuedouble - 27.4) < 1e-6);
    RODAK_CHECK_EQ(
        std::string(cJSON_GetStringValue(Get(Get(shadow_sensors, "temp_humidity"), "address"))),
        "0x44");
}

RODAK_TEST("HeadlessStatusLed drives distinct WS2812 status overlays and clears overlay when online") {
    fake_light::Reset();
    LightService lights;
    RODAK_CHECK(lights.Init());
    // Configure user MQTT light color (warm green at 50% brightness -> {10, 100, 20}).
    RODAK_CHECK(lights.SetState(0, true, 50, {20, 200, 40}));
    RODAK_CHECK_EQ(fake_light::Pixels()[0].green, 100u);

    HeadlessStatusLed status_led(lights);

    // 1. Unconfigured Wi-Fi -> slow blue pulse overlay (user configuration untouched).
    status_led.Tick({.has_wifi_credentials = false}, 1000);
    RODAK_CHECK(status_led.current_mode() == HeadlessLedMode::kUnconfiguredWifi);
    RODAK_CHECK(lights.HasOverlay(0));
    RODAK_CHECK(fake_light::Pixels()[0].blue > 0u);
    RODAK_CHECK_EQ(fake_light::Pixels()[0].red, 0u);

    // 2. Connecting Wi-Fi / Cloud -> cyan blink.
    status_led.Tick({.has_wifi_credentials = true, .wifi_connected = false}, 100);
    RODAK_CHECK(status_led.current_mode() == HeadlessLedMode::kConnecting);
    RODAK_CHECK(fake_light::Pixels()[0].green > 0u);
    RODAK_CHECK(fake_light::Pixels()[0].blue > 0u);

    // 3. Pairing pending -> amber double-blink (on at 50 ms, off at 250 ms, on at 450 ms, off at 900 ms).
    const HeadlessStatusSnapshot pairing{.has_wifi_credentials = true,
                                         .wifi_connected = true,
                                         .mqtt_connected = false,
                                         .pairing_pending = true};
    status_led.Tick(pairing, 50);
    RODAK_CHECK(status_led.current_mode() == HeadlessLedMode::kPairingPending);
    RODAK_CHECK(fake_light::Pixels()[0].red > 0u);
    RODAK_CHECK(fake_light::Pixels()[0].green > 0u);
    RODAK_CHECK_EQ(fake_light::Pixels()[0].blue, 0u);
    status_led.Tick(pairing, 250);
    RODAK_CHECK_EQ(fake_light::Pixels()[0].red, 0u);
    status_led.Tick(pairing, 450);
    RODAK_CHECK(fake_light::Pixels()[0].red > 0u);
    status_led.Tick(pairing, 900);
    RODAK_CHECK_EQ(fake_light::Pixels()[0].red, 0u);

    // 4. OTA in progress overrides online status with purple fast blink.
    status_led.Tick({.has_wifi_credentials = true,
                     .wifi_connected = true,
                     .mqtt_connected = true,
                     .ota_busy = true},
                    50);
    RODAK_CHECK(status_led.current_mode() == HeadlessLedMode::kOtaInProgress);
    RODAK_CHECK(fake_light::Pixels()[0].red > 0u);
    RODAK_CHECK_EQ(fake_light::Pixels()[0].green, 0u);
    RODAK_CHECK(fake_light::Pixels()[0].blue > 0u);

    // 5. Online & healthy clears overlay so user MQTT light.patch state shows immediately,
    // and subsequent ticks perform zero redundant RMT refreshes!
    status_led.Tick({.has_wifi_credentials = true,
                     .wifi_connected = true,
                     .mqtt_connected = true,
                     .ota_busy = false},
                    500);
    RODAK_CHECK(status_led.current_mode() == HeadlessLedMode::kOnlineHealthy);
    RODAK_CHECK_FALSE(lights.HasOverlay(0));
    RODAK_CHECK_EQ(fake_light::Pixels()[0].red, 10u);
    RODAK_CHECK_EQ(fake_light::Pixels()[0].green, 100u);
    RODAK_CHECK_EQ(fake_light::Pixels()[0].blue, 20u);

    const unsigned refreshes_after_clear = fake_light::refresh_calls.load();
    status_led.Tick({.has_wifi_credentials = true,
                     .wifi_connected = true,
                     .mqtt_connected = true},
                    1500);
    RODAK_CHECK_EQ(fake_light::refresh_calls.load(), refreshes_after_clear);
}

RODAK_TEST("GpioRelayDriver pre-latches inactive output level before gpio_config and safely releases on destruction") {
    fake_gpio::Reset();

    // Input-only pin (GPIO 34) and negative pin must fail Init cleanly without touching hardware.
    {
        GpioRelayDriver bad_pin(34, /*active_high=*/true);
        RODAK_CHECK_FALSE(bad_pin.Init(false));
        RODAK_CHECK_FALSE(bad_pin.IsAvailable());
        GpioRelayDriver neg_pin(-1, /*active_high=*/true);
        RODAK_CHECK_FALSE(neg_pin.Init(false));
        RODAK_CHECK_EQ(fake_gpio::Events().size(), 0u);
    }

    // Active-low optocoupler relay on GPIO 4 initialized OFF: output level MUST be pre-latched to 1
    // BEFORE gpio_config enables GPIO_MODE_OUTPUT so the relay never chatters at boot.
    {
        GpioRelayDriver active_low(4, /*active_high=*/false);
        ActuatorHub hub;
        RODAK_CHECK(hub.RegisterRelay(
            {.id = "fan", .title = "Exhaust Fan", .gpio_num = 4, .active_high = false},
            &active_low, 100));
        const auto events = fake_gpio::Events();
        RODAK_CHECK(events.size() >= 2u);
        RODAK_CHECK(events[0].kind == fake_gpio::OpKind::kSetLevel);
        RODAK_CHECK_EQ(events[0].pin, 4);
        RODAK_CHECK_EQ(events[0].level, 1u);
        RODAK_CHECK(events[1].kind == fake_gpio::OpKind::kConfig);
        RODAK_CHECK(events[1].mode == GPIO_MODE_OUTPUT);
        RODAK_CHECK_EQ(events[1].level, 1u);

        // Energizing active-low relay drives GPIO 4 low (0).
        RODAK_CHECK(hub.SetRelayState("fan", true, 200) == ActuatorWriteStatus::kOk);
        RODAK_CHECK_EQ(fake_gpio::GetPinState(4).level, 0u);

        // Simulated GPIO write error surfaces kHardwareError without corrupting snapshot state.
        fake_gpio::SetFailSetLevel(true);
        RODAK_CHECK(hub.SetRelayState("fan", false, 300) == ActuatorWriteStatus::kHardwareError);
        RelayChannelSnapshot snap{};
        RODAK_CHECK(hub.GetChannelSnapshot("fan", snap));
        RODAK_CHECK(snap.on);
        fake_gpio::SetFailSetLevel(false);
    }

    // Destructor de-energizes active-low relay back to inactive high (1) and resets GPIO.
    const auto pin4 = fake_gpio::GetPinState(4);
    RODAK_CHECK_FALSE(pin4.configured_output);
    RODAK_CHECK_EQ(pin4.level, 1u);
    RODAK_CHECK_EQ(pin4.reset_calls, 1u);
}
