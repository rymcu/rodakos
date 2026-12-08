#pragma once

namespace mqtt_host {
void CaptureLog(char level, const char* tag, const char* format, ...)
    __attribute__((format(printf, 3, 4)));
}

namespace fake_i2c {
void CaptureSensorLog(char level, const char* tag, const char* format, ...)
    __attribute__((format(printf, 3, 4)));
}

#define ESP_LOGE(tag, ...)                                      \
    do {                                                        \
        ::mqtt_host::CaptureLog('E', tag, __VA_ARGS__);         \
        ::fake_i2c::CaptureSensorLog('E', tag, __VA_ARGS__);    \
    } while (0)
#define ESP_LOGW(tag, ...)                                      \
    do {                                                        \
        ::mqtt_host::CaptureLog('W', tag, __VA_ARGS__);         \
        ::fake_i2c::CaptureSensorLog('W', tag, __VA_ARGS__);    \
    } while (0)
#define ESP_LOGI(tag, ...)                                      \
    do {                                                        \
        ::mqtt_host::CaptureLog('I', tag, __VA_ARGS__);         \
        ::fake_i2c::CaptureSensorLog('I', tag, __VA_ARGS__);    \
    } while (0)
#define ESP_LOGD(tag, ...)                                      \
    do {                                                        \
        ::mqtt_host::CaptureLog('D', tag, __VA_ARGS__);         \
        ::fake_i2c::CaptureSensorLog('D', tag, __VA_ARGS__);    \
    } while (0)
