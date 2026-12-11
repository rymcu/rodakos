#include "iot_kit/sensor_hub_service.h"

#if __has_include("phone_os/rodakos_platform.h")
#include "phone_os/rodakos_platform.h"
#endif

#include <esp_log.h>
#include <esp_timer.h>

#include <algorithm>
#include <cmath>
#include <utility>

#ifndef RODAK_APP_CORE_ID
#if defined(CONFIG_SOC_CPU_CORES_NUM) && (CONFIG_SOC_CPU_CORES_NUM > 1)
#define RODAK_APP_CORE_ID 1
#else
#define RODAK_APP_CORE_ID 0
#endif
#endif

namespace rodakos {
namespace {

constexpr const char* TAG = "SensorHub";
constexpr uint32_t kWorkerStackBytes = 4096;
constexpr UBaseType_t kWorkerPriority = 3;
// Compensates for IEEE-754 single-precision rounding (e.g. 25.3f - 25.1f = 0.1999988f < 0.2f).
constexpr float kDeltaEpsilon = 1e-4f;
constexpr uint8_t kRequestImmediateBit = 0x01u;
constexpr uint8_t kRequestForceNotifyBit = 0x02u;

int64_t NowMonotonicMs() {
    return esp_timer_get_time() / 1000;
}

}  // namespace

SensorHubService::SensorHubService(ITempHumiditySensor* temp_humidity_sensor,
                                   SensorHubConfig config)
    : sensor_(temp_humidity_sensor), config_(config) {
    wake_sem_ = xSemaphoreCreateBinaryStatic(&wake_sem_storage_);
    stopped_sem_ = xSemaphoreCreateBinaryStatic(&stopped_sem_storage_);
}

SensorHubService::~SensorHubService() {
    Stop();
}

void SensorHubService::SetTempHumiditySensor(ITempHumiditySensor* sensor) {
    if (running_.load()) {
        return;
    }
    sensor_ = sensor;
}

void SensorHubService::SetSignificantChangeCallback(SignificantChangeCallback callback) {
    std::lock_guard<std::mutex> lock(callback_mutex_);
    on_significant_change_ = std::move(callback);
}

bool SensorHubService::Start() {
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true)) {
        return true;
    }
    if (wake_sem_ != nullptr) {
        xSemaphoreTake(wake_sem_, 0);
    }
    if (stopped_sem_ != nullptr) {
        xSemaphoreTake(stopped_sem_, 0);
    }

    const BaseType_t created = xTaskCreatePinnedToCore(
        WorkerTask, "sensor_hub", kWorkerStackBytes, this, kWorkerPriority, &worker_task_,
        RODAK_APP_CORE_ID);
    if (created != pdPASS) {
        worker_task_ = nullptr;
        running_.store(false);
        ESP_LOGE(TAG, "Failed to start sensor_hub worker (stack=%u)",
                 static_cast<unsigned>(kWorkerStackBytes));
        return false;
    }
    ESP_LOGI(TAG, "SensorHub started (stack=%u core=%d poll_ms=%u)",
             static_cast<unsigned>(kWorkerStackBytes),
             static_cast<int>(RODAK_APP_CORE_ID),
             static_cast<unsigned>(config_.poll_interval_ms));
    return true;
}

void SensorHubService::Stop() {
    if (!running_.exchange(false)) {
        return;
    }
    if (wake_sem_ != nullptr) {
        xSemaphoreGive(wake_sem_);
    }
    if (stopped_sem_ != nullptr) {
        xSemaphoreTake(stopped_sem_, portMAX_DELAY);
    }
    worker_task_ = nullptr;
}

void SensorHubService::RequestImmediateSample(bool force_notify) {
    const uint8_t bits =
        static_cast<uint8_t>(kRequestImmediateBit | (force_notify ? kRequestForceNotifyBit : 0u));
    request_flags_.fetch_or(bits);
    if (wake_sem_ != nullptr) {
        xSemaphoreGive(wake_sem_);
    }
}

TempHumiditySnapshot SensorHubService::GetTempHumiditySnapshot() const noexcept {
    std::lock_guard<std::mutex> lock(snapshot_mutex_);
    return latest_snapshot_;
}

bool SensorHubService::DiffersSignificantlyFromBaseline(
    const TempHumiditySnapshot& candidate) const noexcept {
    if (!has_baseline_) {
        return candidate.status == SensorReadStatus::kOk ||
               candidate.status == SensorReadStatus::kError;
    }
    if (candidate.status != last_notified_.status) {
        return true;
    }
    if (candidate.status != SensorReadStatus::kOk) {
        return false;
    }
    const float temp_delta = std::fabs(candidate.temperature_c - last_notified_.temperature_c);
    const float humidity_delta = std::fabs(candidate.humidity_rh - last_notified_.humidity_rh);
    return (temp_delta + kDeltaEpsilon >= config_.temp_delta_threshold_c) ||
           (humidity_delta + kDeltaEpsilon >= config_.humidity_delta_threshold_rh);
}

void SensorHubService::EvaluateAndNotify(const TempHumiditySnapshot& snapshot,
                                         int64_t now_ms,
                                         bool force_notify) {
    const bool significant = force_notify || DiffersSignificantlyFromBaseline(snapshot);
    if (!has_baseline_ && !significant) {
        has_baseline_ = true;
        last_notified_ = snapshot;
        pending_rate_limited_notify_ = false;
        return;
    }
    if (!significant) {
        pending_rate_limited_notify_ = false;
        return;
    }

    const int64_t min_interval = static_cast<int64_t>(config_.min_notify_interval_ms);
    const bool rate_limited = !force_notify && has_notified_once_ && min_interval > 0 &&
                              (now_ms - last_notify_ms_) < min_interval;
    if (rate_limited) {
        pending_rate_limited_notify_ = true;
        return;
    }

    has_baseline_ = true;
    last_notified_ = snapshot;
    last_notify_ms_ = now_ms;
    has_notified_once_ = true;
    pending_rate_limited_notify_ = false;

    SignificantChangeCallback callback;
    {
        std::lock_guard<std::mutex> lock(callback_mutex_);
        callback = on_significant_change_;
    }
    if (callback) {
        callback(snapshot);
    }
}

void SensorHubService::PollOnce(int64_t now_ms, bool force_notify) {
    TempHumiditySnapshot sampled{};
    sampled.sample_time_ms = now_ms;
    if (sensor_ == nullptr) {
        sampled.status = SensorReadStatus::kOffline;
    } else {
        sensor_->Sample(sampled, now_ms);
        sampled.sample_time_ms = now_ms;
        if (sampled.status != SensorReadStatus::kOk) {
            sampled.temperature_c = 0.0f;
            sampled.humidity_rh = 0.0f;
        }
    }

    {
        std::lock_guard<std::mutex> lock(snapshot_mutex_);
        ++sequence_;
        sampled.sequence = sequence_;
        latest_snapshot_ = sampled;
    }

    last_poll_ms_ = now_ms;
    has_polled_once_ = true;
    EvaluateAndNotify(sampled, now_ms, force_notify);
}

void SensorHubService::FlushRateLimitedNotification(int64_t now_ms) {
    if (!pending_rate_limited_notify_) {
        return;
    }
    const TempHumiditySnapshot current = GetTempHumiditySnapshot();
    EvaluateAndNotify(current, now_ms, false);
}

uint32_t SensorHubService::ComputeNextWaitMs(int64_t now_ms) const noexcept {
    uint32_t wait_ms = config_.poll_interval_ms > 0 ? config_.poll_interval_ms : 1000;
    if (has_polled_once_) {
        const int64_t elapsed_poll = std::max<int64_t>(0, now_ms - last_poll_ms_);
        const int64_t poll_interval = static_cast<int64_t>(wait_ms);
        wait_ms = elapsed_poll >= poll_interval
                      ? 0
                      : static_cast<uint32_t>(poll_interval - elapsed_poll);
    }
    if (pending_rate_limited_notify_ && has_notified_once_) {
        const int64_t elapsed_notify = std::max<int64_t>(0, now_ms - last_notify_ms_);
        const int64_t min_notify = static_cast<int64_t>(config_.min_notify_interval_ms);
        const uint32_t until_notify_ms =
            elapsed_notify >= min_notify ? 0 : static_cast<uint32_t>(min_notify - elapsed_notify);
        wait_ms = std::min(wait_ms, until_notify_ms);
    }
    return wait_ms;
}

void SensorHubService::WorkerTask(void* arg) {
    auto* self = static_cast<SensorHubService*>(arg);
    self->WorkerLoop();
    if (self->stopped_sem_ != nullptr) {
        xSemaphoreGive(self->stopped_sem_);
    }
    vTaskDelete(nullptr);
}

void SensorHubService::WorkerLoop() {
    while (running_.load()) {
        const int64_t now_ms = NowMonotonicMs();
        const uint8_t flags = request_flags_.exchange(0);
        const bool immediate = (flags & kRequestImmediateBit) != 0;
        const bool force_notify = (flags & kRequestForceNotifyBit) != 0;
        const bool poll_due =
            !has_polled_once_ || immediate ||
            (now_ms - last_poll_ms_) >= static_cast<int64_t>(config_.poll_interval_ms);
        if (poll_due) {
            PollOnce(now_ms, force_notify);
        } else {
            FlushRateLimitedNotification(now_ms);
        }

        if (!running_.load()) {
            break;
        }
        if ((request_flags_.load() & kRequestImmediateBit) != 0) {
            continue;
        }

        const uint32_t wait_ms = ComputeNextWaitMs(NowMonotonicMs());
        if (wait_ms > 0 && wake_sem_ != nullptr) {
            xSemaphoreTake(wake_sem_, pdMS_TO_TICKS(wait_ms));
        }
    }
}

}  // namespace rodakos
