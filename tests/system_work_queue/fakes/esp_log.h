#pragma once
#include <cstdio>
#define RODAK_SWQ_LOG(level, tag, format, ...) \
    std::fprintf(stderr, level " %s: " format "\n", tag, ##__VA_ARGS__)
#define ESP_LOGI(tag, format, ...) RODAK_SWQ_LOG("I", tag, format, ##__VA_ARGS__)
#define ESP_LOGW(tag, format, ...) RODAK_SWQ_LOG("W", tag, format, ##__VA_ARGS__)
#define ESP_LOGE(tag, format, ...) RODAK_SWQ_LOG("E", tag, format, ##__VA_ARGS__)
