#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
void rodak_test_esp_log_e(const char* tag, const char* fmt, ...);

#ifdef __cplusplus
}
#endif

#define ESP_LOGE(...) rodak_test_esp_log_e(__VA_ARGS__)
#define ESP_LOGW(...) ((void)0)
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGD(...) ((void)0)
