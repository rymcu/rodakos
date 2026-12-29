#include "esp_sntp.h"
#include "esp_timer.h"
#include <lvgl.h>

#include <cstdlib>
#include <ctime>

namespace {
// The same instant at the start of every recording, 2026-12-29 10:08 in Shanghai.
constexpr int64_t kEpoch = 1798510080;
sntp_sync_status_t status = SNTP_SYNC_STATUS_RESET;
void (*on_sync)(timeval*) = nullptr;
uint32_t ready_at = 0;

timeval Now() {
    const uint32_t ms = lv_tick_get();
    timeval t{};
    t.tv_sec = kEpoch + ms / 1000;
    t.tv_usec = (ms % 1000) * 1000;
    return t;
}
}  // namespace

int64_t esp_timer_get_time() { return static_cast<int64_t>(lv_tick_get()) * 1000; }
extern "C" int sim_gettimeofday(timeval* t, void*) noexcept {
    *t = Now();
    return 0;
}
extern "C" time_t time(time_t* out)
#ifndef __EMSCRIPTEN__
    noexcept
#endif
{
    const auto now = Now().tv_sec;
    if (out != nullptr) *out = now;
    return now;
}

#ifdef __EMSCRIPTEN__
// Browser libc uses the visitor's locale even after tzset(). The sample date is in winter
// for every DST zone offered by TimeService, so the standard POSIX offset is sufficient.
extern "C" tm* localtime_r(const time_t* input, tm* out) {
    const char* zone = std::getenv("TZ");
    const int west = zone && *zone ? std::atoi(zone + 3) : -8;
    const time_t local = *input - west * 3600;
    return gmtime_r(&local, out);
}
#endif

void esp_sntp_set_time_sync_notification_cb(void (*cb)(timeval*)) { on_sync = cb; }
void esp_sntp_init() {
    status = SNTP_SYNC_STATUS_IN_PROGRESS;
    ready_at = lv_tick_get() + 500;
}
sntp_sync_status_t esp_sntp_get_sync_status() {
    if (status == SNTP_SYNC_STATUS_IN_PROGRESS && lv_tick_get() >= ready_at) {
        status = SNTP_SYNC_STATUS_COMPLETED;
        auto now = Now();
        if (on_sync) on_sync(&now);
    }
    return status;
}
