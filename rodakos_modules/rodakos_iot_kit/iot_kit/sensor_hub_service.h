#pragma once

#include "iot_kit/iot_kit_config.h"
#include "iot_kit/thing_capability.h"

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>

namespace rodakos {

struct SensorHubConfig {
    uint32_t poll_interval_ms = RODAKOS_IOT_DEFAULT_SENSOR_POLL_INTERVAL_MS;
    uint32_t min_notify_interval_ms = RODAKOS_IOT_DEFAULT_SENSOR_MIN_NOTIFY_INTERVAL_MS;
    float temp_delta_threshold_c = 0.2f;
    float humidity_delta_threshold_rh = 1.0f;
};

class SensorHubService {
public:
    using SignificantChangeCallback = std::function<void(const TempHumiditySnapshot&)>;

    explicit SensorHubService(ITempHumiditySensor* temp_humidity_sensor = nullptr,
                              SensorHubConfig config = {});
    ~SensorHubService();

    SensorHubService(const SensorHubService&) = delete;
    SensorHubService& operator=(const SensorHubService&) = delete;

    void SetTempHumiditySensor(ITempHumiditySensor* sensor);
    void SetSignificantChangeCallback(SignificantChangeCallback callback);

    bool Start();
    void Stop();
    bool IsRunning() const noexcept { return running_.load(); }

    // Wakes the background worker immediately. When force_notify is true (e.g. a physical button
    // single-click), the resulting sample invokes on_significant_change regardless of delta/rate.
    void RequestImmediateSample(bool force_notify = false);

    // POD copy under a short leaf mutex; performs zero heap or std::string allocations.
    TempHumiditySnapshot GetTempHumiditySnapshot() const noexcept;

    // Public for deterministic clock-stepped host tests.
    void PollOnce(int64_t now_ms, bool force_notify = false);
    void FlushRateLimitedNotification(int64_t now_ms);

private:
    static void WorkerTask(void* arg);
    void WorkerLoop();
    bool DiffersSignificantlyFromBaseline(const TempHumiditySnapshot& candidate) const noexcept;
    void EvaluateAndNotify(const TempHumiditySnapshot& snapshot, int64_t now_ms, bool force_notify);
    uint32_t ComputeNextWaitMs(int64_t now_ms) const noexcept;

    ITempHumiditySensor* sensor_ = nullptr;
    SensorHubConfig config_;

    mutable std::mutex snapshot_mutex_;
    TempHumiditySnapshot latest_snapshot_{};
    uint32_t sequence_ = 0;

    mutable std::mutex callback_mutex_;
    SignificantChangeCallback on_significant_change_;

    // Notification state is owned exclusively by the poller (WorkerLoop or host-test PollOnce).
    bool has_baseline_ = false;
    TempHumiditySnapshot last_notified_{};
    int64_t last_notify_ms_ = 0;
    bool has_notified_once_ = false;
    bool pending_rate_limited_notify_ = false;
    int64_t last_poll_ms_ = 0;
    bool has_polled_once_ = false;

    std::atomic<bool> running_{false};
    std::atomic<uint8_t> request_flags_{0};
    TaskHandle_t worker_task_ = nullptr;
    StaticSemaphore_t wake_sem_storage_ = {};
    SemaphoreHandle_t wake_sem_ = nullptr;
    StaticSemaphore_t stopped_sem_storage_ = {};
    SemaphoreHandle_t stopped_sem_ = nullptr;
};

}  // namespace rodakos
