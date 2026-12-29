#pragma once

#include <sys/time.h>

enum sntp_sync_status_t {
    SNTP_SYNC_STATUS_RESET,
    SNTP_SYNC_STATUS_IN_PROGRESS,
    SNTP_SYNC_STATUS_COMPLETED,
};
constexpr int SNTP_OPMODE_POLL = 0;
inline void esp_sntp_setoperatingmode(int) {}
inline void esp_sntp_setservername(int, const char*) {}
inline void esp_sntp_set_sync_status(sntp_sync_status_t) {}
inline bool esp_sntp_enabled() { return false; }
inline void esp_sntp_stop() {}
void esp_sntp_init();
void esp_sntp_set_time_sync_notification_cb(void (*cb)(timeval*));
sntp_sync_status_t esp_sntp_get_sync_status();
