#include "test_framework.h"

#include "fake_gpio.h"
#include "fake_i2c.h"
#include "iot_kit/iot_kit_config.h"
#include "iot_kit/relay_gpio_driver.h"
#include "iot_kit/sensor_hub_service.h"
#if RODAKOS_IOT_ENABLE_TEMP_HUMIDITY_SENSOR
#include "iot_kit/temp_humidity_i2c_sensor.h"
#endif

#include <cmath>
#include <string>

using namespace rodakos;

#if defined(RODAK_TEST_STAGE_B_SHT3X_ONLY)

static_assert(RODAKOS_IOT_KCONFIG_STRICT == 1, "Strict sdkconfig mode must be active");
static_assert(RODAKOS_IOT_ENABLE_DRIVER_SHT3X == 1, "SHT3x leaf driver must be enabled");
static_assert(RODAKOS_IOT_ENABLE_DRIVER_AHT20 == 0,
              "Omitted (#undef) AHT20 bool must resolve to 0 in strict sdkconfig mode");
static_assert(RODAKOS_IOT_ENABLE_DRIVER_RELAY == 0,
              "Omitted (#undef) RELAY bool must resolve to 0 in strict sdkconfig mode");
static_assert(RODAKOS_IOT_ENABLE_DRIVER_SSD1306 == 0,
              "Omitted (#undef) SSD1306 bool must resolve to 0 in strict sdkconfig mode");
static_assert(RODAKOS_IOT_ENABLE_TEMP_HUMIDITY_SENSOR == 1, "One sensor driver keeps the sensor");

RODAK_TEST("Stage B strict sdkconfig trims omitted AHT20 and Relay drivers while keeping SHT3x and Kconfig intervals") {
    fake_i2c::Reset();
    fake_gpio::Reset();

    SensorHubConfig default_cfg{};
    RODAK_CHECK_EQ(default_cfg.poll_interval_ms, 5000u);
    RODAK_CHECK_EQ(default_cfg.min_notify_interval_ms, 1500u);

    // Wire an AHT20 at 0x38: because CONFIG_RODAKOS_IOT_DRIVER_AHT20 is omitted (#undef),
    // TempHumidityI2cSensor must not probe or attach 0x38 and must stay kOffline.
    fake_i2c::AttachAht20(25.2f, 54.0f, /*calibrated=*/true, /*busy_reads=*/0);
    TempHumidityI2cSensor sensor;
    TempHumiditySnapshot snap{};
    RODAK_CHECK(sensor.Sample(snap, 1000) == SensorReadStatus::kOffline);
    RODAK_CHECK_EQ(fake_i2c::ActiveDeviceNodes(), 0u);

    // Wire an SHT3x at 0x44: enabled leaf driver probes and samples normally.
    fake_i2c::AttachSht3x(0x44, 21.8f, 47.5f);
    RODAK_CHECK(sensor.Sample(snap, 2000) == SensorReadStatus::kOk);
    RODAK_CHECK_EQ(std::string(snap.model), "sht3x");
    RODAK_CHECK_EQ(snap.i2c_address, 0x44u);
    RODAK_CHECK(std::fabs(snap.temperature_c - 21.8f) < 0.05f);

    // Disabled relay leaf driver refuses Init cleanly with zero GPIO register operations.
    GpioRelayDriver relay(4, /*active_high=*/false);
    RODAK_CHECK_FALSE(relay.Init(false));
    RODAK_CHECK_FALSE(relay.IsAvailable());
    RODAK_CHECK_FALSE(relay.WriteState(true));
    RODAK_CHECK_EQ(fake_gpio::Events().size(), 0u);
}

#elif defined(RODAK_TEST_STAGE_B_AHT20_ONLY)

static_assert(RODAKOS_IOT_KCONFIG_STRICT == 1, "Strict sdkconfig mode must be active");
static_assert(RODAKOS_IOT_ENABLE_DRIVER_SHT3X == 0,
              "Omitted (#undef) SHT3X bool must resolve to 0 in strict sdkconfig mode");
static_assert(RODAKOS_IOT_ENABLE_DRIVER_AHT20 == 1, "AHT20 leaf driver must be enabled");
static_assert(RODAKOS_IOT_ENABLE_TEMP_HUMIDITY_SENSOR == 1, "One sensor driver keeps the sensor");

RODAK_TEST("Stage B strict sdkconfig trims omitted SHT3x driver while keeping AHT20 hot-plug active") {
    fake_i2c::Reset();

    // Wire an SHT3x at 0x44: because CONFIG_RODAKOS_IOT_DRIVER_SHT3X is omitted (#undef),
    // TempHumidityI2cSensor ignores 0x44 and remains kOffline until AHT20 is attached.
    fake_i2c::AttachSht3x(0x44, 23.0f, 50.0f);
    TempHumidityI2cSensor sensor;
    TempHumiditySnapshot snap{};
    RODAK_CHECK(sensor.Sample(snap, 1000) == SensorReadStatus::kOffline);
    RODAK_CHECK_EQ(fake_i2c::ActiveDeviceNodes(), 0u);

    fake_i2c::AttachAht20(26.1f, 58.3f, /*calibrated=*/true, /*busy_reads=*/0);
    RODAK_CHECK(sensor.Sample(snap, 2000) == SensorReadStatus::kOk);
    RODAK_CHECK_EQ(std::string(snap.model), "aht20");
    RODAK_CHECK_EQ(snap.i2c_address, 0x38u);
    RODAK_CHECK(std::fabs(snap.temperature_c - 26.1f) < 0.05f);
}


#elif defined(RODAK_TEST_STAGE_B_SENSORS_OFF)

// Production iot_kit sources the component registers with both sensor drivers, the relay and the
// SSD1306 pair off. The target links none of temp_humidity_i2c_sensor.cc, temp_humidity_codec.cc,
// relay_gpio_driver.cc or ssd1306_*.cc, so any reference left to them fails the link.
static_assert(RODAKOS_IOT_KCONFIG_STRICT == 1, "Strict sdkconfig mode must be active");
static_assert(RODAKOS_IOT_ENABLE_DRIVER_AHT20 == 0, "Omitted AHT20 must resolve to 0");
static_assert(RODAKOS_IOT_ENABLE_DRIVER_SHT3X == 0, "Omitted SHT3X must resolve to 0");
static_assert(RODAKOS_IOT_ENABLE_DRIVER_RELAY == 0, "Omitted RELAY must resolve to 0");
static_assert(RODAKOS_IOT_ENABLE_DRIVER_SSD1306 == 0, "Omitted SSD1306 must resolve to 0");
static_assert(RODAKOS_IOT_ENABLE_TEMP_HUMIDITY_SENSOR == 0,
              "Both sensor drivers off must drop TempHumidityI2cSensor and the codec");

// fake_i2c.cc links the codec for its sensor encoders, so this target keeps the log sink local.
namespace fake_i2c {
void CaptureSensorLog(char, const char*, const char*, ...) {}
}  // namespace fake_i2c

RODAK_TEST("Stage B with both sensor drivers off keeps SensorHub safe with no sensor or codec linked") {
    SensorHubService hub;
    hub.SetSignificantChangeCallback([](const TempHumiditySnapshot&) {});
    hub.PollOnce(1000, /*force_notify=*/true);
    const TempHumiditySnapshot snap = hub.GetTempHumiditySnapshot();
    RODAK_CHECK(snap.status == SensorReadStatus::kOffline);
    RODAK_CHECK_EQ(snap.sequence, 1u);
    RODAK_CHECK_EQ(snap.i2c_address, 0u);
    hub.FlushRateLimitedNotification(2000);
}

#elif defined(RODAK_TEST_STAGE_B_STRICT_DEFAULTS)

// Kconfig defaults: every leaf resolved to y. Single drivers keep their own probes (above); here
// both sensors and the SSD1306 pair stay compiled exactly as before Stage B trimming.
static_assert(RODAKOS_IOT_KCONFIG_STRICT == 1, "Strict sdkconfig mode must be active");
static_assert(RODAKOS_IOT_ENABLE_DRIVER_AHT20 == 1 && RODAKOS_IOT_ENABLE_DRIVER_SHT3X == 1 &&
                  RODAKOS_IOT_ENABLE_DRIVER_RELAY == 1 && RODAKOS_IOT_ENABLE_DRIVER_SSD1306 == 1 &&
                  RODAKOS_IOT_ENABLE_TEMP_HUMIDITY_SENSOR == 1,
              "Leaves resolved to y must all stay enabled");

RODAK_TEST("Stage B default leaves keep SHT3x-first probing, AHT20 fallback and the relay driver") {
    fake_i2c::Reset();
    fake_gpio::Reset();
    fake_i2c::AttachAht20(24.0f, 40.0f, /*calibrated=*/true, /*busy_reads=*/0);
    TempHumidityI2cSensor sensor;
    TempHumiditySnapshot snap{};
    RODAK_CHECK(sensor.Sample(snap, 1000) == SensorReadStatus::kOk);
    RODAK_CHECK_EQ(std::string(snap.model), "aht20");
    sensor.ReleaseHardware();

    fake_i2c::AttachSht3x(0x45, 22.0f, 45.0f);
    TempHumidityI2cSensor both;
    RODAK_CHECK(both.Sample(snap, 2000) == SensorReadStatus::kOk);
    RODAK_CHECK_EQ(std::string(snap.model), "sht3x");
    RODAK_CHECK_EQ(snap.i2c_address, 0x45u);

    GpioRelayDriver relay(4, /*active_high=*/true);
    RODAK_CHECK(relay.Init(false));
    RODAK_CHECK(relay.WriteState(true));
    RODAK_CHECK_EQ(relay.last_level(), 1u);
}

#elif defined(RODAK_TEST_STAGE_B_HOST_LEGACY)

// Standalone host builds without ESP_PLATFORM or strict mode keep every leaf unless a test
// overrides it with -DCONFIG_*=0; an explicit 0 trims, an absent symbol does not.
static_assert(RODAKOS_IOT_KCONFIG_STRICT == 0, "Host legacy mode must be active");
static_assert(RODAKOS_IOT_ENABLE_DRIVER_AHT20 == 1, "Absent AHT20 keeps the host default");
static_assert(RODAKOS_IOT_ENABLE_DRIVER_SHT3X == 0, "Explicit 0 trims SHT3X on the host");
static_assert(RODAKOS_IOT_ENABLE_DRIVER_RELAY == 1, "Absent RELAY keeps the host default");
static_assert(RODAKOS_IOT_ENABLE_DRIVER_SSD1306 == 1, "Absent SSD1306 keeps the host default");
static_assert(RODAKOS_IOT_ENABLE_TEMP_HUMIDITY_SENSOR == 1, "AHT20 alone keeps the sensor");

RODAK_TEST("Stage B host legacy mode keeps absent leaves on and trims only explicit zeros") {
    fake_i2c::Reset();
    fake_i2c::AttachSht3x(0x44, 23.0f, 50.0f);
    TempHumidityI2cSensor sensor;
    TempHumiditySnapshot snap{};
    RODAK_CHECK(sensor.Sample(snap, 1000) == SensorReadStatus::kOffline);
    fake_i2c::AttachAht20(26.0f, 55.0f, /*calibrated=*/true, /*busy_reads=*/0);
    RODAK_CHECK(sensor.Sample(snap, 2000) == SensorReadStatus::kOk);
    RODAK_CHECK_EQ(std::string(snap.model), "aht20");
}

#endif
