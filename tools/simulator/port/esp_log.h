#pragma once

template<class... Args>
inline void SimLog(Args&&...) {}
#define ESP_LOGD SimLog
#define ESP_LOGI SimLog
#define ESP_LOGW SimLog
#define ESP_LOGE SimLog
