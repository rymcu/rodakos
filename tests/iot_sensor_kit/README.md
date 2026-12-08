# IoT Sensor Kit Host Tests

## What This Suite Compiles

1. **`rodakos_temp_humidity_codec_unit_tests`** (strict C++17, zero ESP-IDF fake include paths):
   - `main/iot_kit/thing_capability.h`
   - `main/iot_kit/temp_humidity_codec.{h,cc}`
   Verifies POD trivial copyability, the 6 Smart Home capability primitives, Sensirion/AHT20 CRC-8 (`poly = 0x31`, `init = 0xFF`), and AHT20 (`0x38`) + SHT3x (`0x44`, `0x45`) command builders, busy/calibration bit checks, dual-CRC validation, and out-of-range rejection.

2. **`rodakos_iot_sensor_kit_tests`** (complete production units against deterministic I2C, RMT LED strip, and ESP-MQTT host fakes):
   - `main/iot_kit/temp_humidity_i2c_sensor.{h,cc}`
   - `main/iot_kit/sensor_hub_service.{h,cc}` and `main/iot_kit/sensor_hub_mqtt_provider.h`
   - `main/iot_kit/headless_status_led.{h,cc}`
   - `main/phone_os/mqtt_shadow_effects_handler.{h,cc}` and `main/phone_os/unified_mqtt_service.{h,cc}`
   - `main/phone_os/light_service.{h,cc}` and `main/rodakos_adapters/board_device_adapter.{h,cc}`
   Verifies I2C auto-probing (`0x44`, `0x45`, `0x38`), transition-only logging (no log spam when offline), hot-plug/unplug and AHT20 uncalibrated-init recovery, `SensorHubService` delta thresholds (`0.2 C` / `1.0 %RH`) with `2 s` rate limiting and forced immediate button sampling, byte-identical BigSmart default shadow output, strict omission of guessed numbers on offline/failed/NaN sensor reads, live `RequestTelemetryPublish()` / `RequestShadowReport()` delivery, and `HeadlessStatusLed` WS2812 overlay patterns plus overlay removal when online.

## What This Suite Does Not Prove

- Physical I2C pull-up rise times, jumper-wire capacitance, or real AHT20/SHT3x conversion timing on ESP32, ESP32-C3, or ESP32-S3 hardware.
- Physical WS2812 RMT waveform timing across GPIO17 (`ESP32`), GPIO8 (`ESP32-C3`), or GPIO38 (`ESP32-S3`).
- Full ESP-IDF firmware linking and boot of `main/headless_runtime.cc` on physical DevKit boards.
