# IoT Sensor & Actuator Kit Host Tests

## What This Suite Compiles

1. **`rodakos_temp_humidity_codec_unit_tests`** (strict C++20, zero ESP-IDF fake include paths):
   - `rodakos_modules/rodakos_iot_kit/iot_kit/thing_capability.h`
   - `rodakos_modules/rodakos_iot_kit/iot_kit/temp_humidity_codec.{h,cc}`
   - `rodakos_modules/rodakos_iot_kit/iot_kit/actuator_hub.{h,cc}`
   Verifies POD trivial copyability (`TempHumiditySnapshot`, `ThingCapabilityValue`, `RelayChannelSnapshot`), the 6 Smart Home capability primitives, Sensirion/AHT20 CRC-8 (`poly = 0x31`, `init = 0xFF`), AHT20 (`0x38`) + SHT3x (`0x44`, `0x45`) command builders and dual-CRC validation, plus `ActuatorHub` mechanical-chatter cooldown protection (`min_switch_interval_ms`), timed auto-off pulses (`PulseRelay` + `Tick`), `ToggleRelay`, `EmergencyAllOff`, and `ThingCapability` `kToggle` read/apply projection.

2. **`rodakos_iot_sensor_kit_tests`** (complete production units against deterministic I2C, GPIO, RMT LED strip, and ESP-MQTT host fakes):
   - `rodakos_modules/rodakos_iot_kit/iot_kit/temp_humidity_i2c_sensor.{h,cc}`
   - `rodakos_modules/rodakos_iot_kit/iot_kit/sensor_hub_service.{h,cc}` and `rodakos_modules/rodakos_iot_kit/iot_kit/sensor_hub_mqtt_provider.h`
   - `rodakos_modules/rodakos_iot_kit/iot_kit/actuator_hub.{h,cc}` and `rodakos_modules/rodakos_iot_kit/iot_kit/relay_gpio_driver.{h,cc}`
   - `rodakos_modules/rodakos_iot_kit/iot_kit/headless_status_led.{h,cc}`
   - `components/rodakos_cloud/phone_os/mqtt_shadow_effects_handler.{h,cc}` and `components/rodakos_cloud/phone_os/unified_mqtt_service.{h,cc}`
   - `components/rodakos_core/phone_os/light_service.{h,cc}` and `components/rodakos_core/rodakos_adapters/board_device_adapter.{h,cc}`
   Verifies I2C auto-probing (`0x44`, `0x45`, `0x38`), transition-only logging, hot-plug/unplug and AHT20 uncalibrated-init recovery, `SensorHubService` delta thresholds (`0.2 C` / `1.0 %RH`) with `2 s` rate limiting and forced immediate button sampling, `GpioRelayDriver` output pre-latching before `gpio_config` (preventing active-low optocoupler relay boot chatter) and safe de-energize before `gpio_reset_pin`, byte-identical BigSmart default shadow output, strict omission of guessed numbers on offline/failed/NaN sensor reads, live `RequestTelemetryPublish()` / `RequestShadowReport()` delivery, and `HeadlessStatusLed` WS2812 overlay patterns.

3. **`rodakos_iot_stage_b_sht3x_only_tests` & `rodakos_iot_stage_b_aht20_only_tests`** (Stage B intra-module leaf driver trimming under strict ESP-IDF `sdkconfig.h` semantics where `bool=n` options are omitted/`#undef`):
   - `rodakos_modules/rodakos_iot_kit/iot_kit/iot_kit_config.h`
   - `rodakos_modules/rodakos_iot_kit/iot_kit/temp_humidity_i2c_sensor.{h,cc}`
   - `rodakos_modules/rodakos_iot_kit/iot_kit/relay_gpio_driver.{h,cc}`
   Verifies that omitted `CONFIG_RODAKOS_IOT_DRIVER_AHT20`, `CONFIG_RODAKOS_IOT_DRIVER_SHT3X`, and `CONFIG_RODAKOS_IOT_DRIVER_RELAY` resolve to `0` under strict Kconfig mode, prevent disabled I2C/GPIO leaf drivers from probing or touching hardware, and propagate `CONFIG_RODAKOS_IOT_SENSOR_POLL_INTERVAL_MS` / `CONFIG_RODAKOS_IOT_SENSOR_MIN_NOTIFY_INTERVAL_MS` into `SensorHubConfig`.

## What This Suite Does Not Prove

- Physical I2C pull-up rise times, jumper-wire capacitance, or real AHT20/SHT3x conversion timing on ESP32, ESP32-C3, or ESP32-S3 hardware.
- Physical relay coil flyback transients, optocoupler current draw, or WS2812 RMT waveform timing across GPIO17 (`ESP32`), GPIO8 (`ESP32-C3`), or GPIO38 (`ESP32-S3`).
- Full ESP-IDF firmware linking and boot of `main/standard_product_runtime.cc` and `main/headless_runtime.cc` on physical DevKit boards.
