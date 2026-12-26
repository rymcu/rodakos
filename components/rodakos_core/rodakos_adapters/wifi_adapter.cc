#include "rodakos_adapters/wifi_adapter.h"
#include "rodakos_adapters/wifi_config.h"
#include "rodakos_adapters/wifi_connection_policy.h"

#include <esp_event.h>
#include <esp_log.h>
#include <esp_mac.h>
#include <esp_netif.h>
#include <esp_wifi.h>
#include <esp_wifi_default.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/timers.h>
#include <mdns.h>
#include <nvs_flash.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

static const char* TAG = "WiFiAdapter";
ESP_EVENT_DEFINE_BASE(RODAK_WIFI_RECOVERY_EVENT);

namespace {

// esp_event runs handlers synchronously on its event task.  This flag is used
// to reject waits that would require that same task to dispatch another event.
thread_local bool g_in_wifi_event_handler = false;

constexpr uint32_t kConnectDisconnectTimeoutMs = 2000;
constexpr int64_t kRecoveryAttemptTimeoutUs = 20000000;
constexpr int64_t kRecoveryStopPollUs = 1000000;

struct TimerDrain {
    std::mutex mutex;
    std::condition_variable condition;
    bool done = false;
};

void DrainTimerCallback(void* argument, uint32_t) {
    auto* drain = static_cast<TimerDrain*>(argument);
    std::lock_guard<std::mutex> lock(drain->mutex);
    drain->done = true;
    drain->condition.notify_all();
}

void DeleteRecoveryTimer(TimerHandle_t timer) {
    if (timer == nullptr) return;
    // Delete and barrier share the daemon FIFO. It must release every callback
    // that could still reference this adapter before its storage is destroyed.
    while (xTimerDelete(timer, portMAX_DELAY) != pdPASS) vTaskDelay(1);
    TimerDrain drain;
    while (xTimerPendFunctionCall(DrainTimerCallback, &drain, 0, portMAX_DELAY) != pdPASS) {
        vTaskDelay(1);
    }
    std::unique_lock<std::mutex> lock(drain.mutex);
    drain.condition.wait(lock, [&drain]() { return drain.done; });
}

bool EventSSIDMatchesOrUnknown(const std::string& target_ssid,
                               const uint8_t* event_ssid,
                               size_t event_ssid_length) {
    if (event_ssid == nullptr) {
        return false;
    }
    // Some IDF disconnect paths omit the SSID.  The driver-state verification
    // performed after this match is then the authority.
    if (event_ssid_length == 0) {
        return true;
    }
    return WiFiEventMatchesTargetSSID(target_ssid, event_ssid, event_ssid_length);
}

bool IsExplicitlyDisconnected(esp_err_t error) {
    // Do not treat an unknown/control-block error as proof that an in-flight
    // station operation has stopped.
    return error == ESP_ERR_WIFI_NOT_CONNECT;
}

bool APMatchesSSID(const wifi_ap_record_t& ap, const uint8_t* ssid, size_t length) {
    return length <= 32 && memcmp(ap.ssid, ssid, length) == 0 &&
           (length == 32 || ap.ssid[length] == 0);
}

void WipePassword(std::string& password) {
    if (!password.empty()) {
        std::fill(password.begin(), password.end(), '\0');
        password.clear();
    }
}

void WipeWifiConfigPassword(wifi_config_t& config) {
    std::memset(config.sta.password, 0, sizeof(config.sta.password));
}

}  // namespace

/**
 * ESP32-S3 WiFi 适配器实现
 */
class ESP32WiFiAdapter : public WiFiAdapter {
public:
    ESP32WiFiAdapter() = default;
    ~ESP32WiFiAdapter() override { Deinit(); }

    bool Init() override;
    void Deinit() override;
    bool StartScan(std::function<void(const std::vector<WiFiScanResult>&)> callback) override;
    bool Connect(const std::string& ssid,
                 const std::string& password,
                 std::function<void(WiFiStatus)> callback) override;
    void Disconnect() override;
    bool DisconnectAndWait(uint32_t timeout_ms) override;
    WiFiStatus GetStatus() const override;
    std::string GetConnectedSSID() const override;
    std::string GetIPAddress() const override;
    WiFiLinkInfo GetLinkInfo() const override;
    bool LastFailureWasAuthRejected() const override;
    std::string AuthRejectedSSID() const override;
    void SetTrialRequiresCloudCheck(std::function<bool()> probe) override;
    void NotifyCloudReachable() override;
    void SyncTrialFromStorage() override;
    void SetTrialRollbackCallback(
        std::function<void(const std::string&, const std::string&)> callback) override;

private:
    void AnnounceLocalHostname(esp_netif_t* sta_netif);
    static void WiFiEventHandler(void* arg, esp_event_base_t event_base,
                                 int32_t event_id, void* event_data);
    void HandleWiFiEvent(esp_event_base_t event_base, int32_t event_id, void* event_data);

    // Public calls are serialized separately from state protection.  No
    // esp_wifi_* call is made while state_mutex_ is held; api_mutex_ is the
    // single owner lock for the driver API and is also used by event retries.
    std::mutex operation_mutex_;
    mutable std::mutex state_mutex_;
    std::mutex api_mutex_;
    std::condition_variable disconnect_condition_;
    std::condition_variable event_idle_condition_;

    bool initialized_ = false;
    bool wifi_driver_initialized_ = false;
    bool wifi_driver_started_ = false;
    void* sta_netif_ = nullptr;
    esp_event_handler_instance_t wifi_event_instance_ = nullptr;
    esp_event_handler_instance_t ip_event_instance_ = nullptr;
    esp_event_handler_instance_t recovery_event_instance_ = nullptr;
    TimerHandle_t recovery_timer_ = nullptr;

    WiFiStatus status_ = WiFiStatus::kDisconnected;
    uint32_t connection_generation_ = 0;
    uint32_t sta_connected_generation_ = 0;
    bool connect_command_pending_ = false;
    bool connect_callback_notified_ = false;
    std::string target_ssid_;
    std::string connected_ssid_;
    std::string ip_address_;
    std::function<void(WiFiStatus)> connect_callback_;
    int retry_count_ = 0;
    static constexpr int kMaxRetries = 3;
    bool last_failure_auth_rejected_ = false;
    std::string auth_rejected_ssid_;
    enum class RecoveryPhase { kIdle, kBackoff, kConnecting, kStopping };
    static constexpr int32_t kRecoveryEventTick = 0;
    static constexpr int32_t kTrialEventTick = 1;
    bool connection_established_ = false;
    RecoveryPhase recovery_phase_ = RecoveryPhase::kIdle;
    uint32_t recovery_retry_count_ = 0;
    int64_t recovery_due_us_ = 0;

    std::function<bool()> trial_requires_cloud_probe_;
    std::function<void(const std::string&, const std::string&)> trial_rollback_callback_;
    bool trial_active_ = false;
    bool trial_has_backup_ = false;
    bool trial_requires_cloud_ = false;
    int32_t trial_prior_attempts_ = 0;
    int64_t trial_started_us_ = 0;
    int64_t trial_deadline_us_ = 0;
    uint32_t cloud_reachable_generation_ = 0;
    bool rollback_pending_ = false;
    uint32_t rollback_generation_ = 0;
    int64_t rollback_due_us_ = 0;
    std::string rollback_failed_ssid_;
    std::string rollback_ssid_;
    std::string rollback_password_;

    bool disconnect_pending_ = false;
    bool disconnect_command_pending_ = false;
    bool disconnect_event_seen_ = false;
    bool disconnect_was_associated_ = false;
    bool disconnect_verify_in_flight_ = false;
    uint32_t disconnect_event_serial_ = 0;
    std::string disconnect_target_ssid_;

    bool scan_pending_ = false;
    bool scan_command_pending_ = false;
    bool scan_processing_ = false;
    bool scan_event_seen_ = false;
    uint32_t scan_generation_ = 0;
    std::function<void(const std::vector<WiFiScanResult>&)> scan_callback_;

    std::atomic<void*> event_task_handle_{nullptr};
    size_t event_callbacks_in_flight_ = 0;

    uint32_t NextConnectionGenerationLocked();
    uint32_t NextScanGenerationLocked();
    bool IsEventTaskContext() const;
    bool HasActiveAttemptLocked() const;
    void CompleteDisconnectLocked();
    void CancelPendingScan();
    bool DisconnectAndWaitWithOperation(uint32_t timeout_ms);
    bool StartDisconnectWithoutOperation();
    void VerifyDisconnect(uint32_t generation, uint32_t event_serial);
    void ProcessScanDone(const wifi_event_sta_scan_done_t* event,
                         uint32_t expected_generation = 0);
    static void RecoveryTimerCallback(TimerHandle_t timer);
    void HandleRecoveryTick(uint32_t generation);
    void HandleTrialTick(uint32_t generation);
    bool HandleRecoveryDisconnect(const wifi_event_sta_disconnected_t& event);
    void ScheduleRecoveryLocked();
    void CancelRecoveryLocked();
    void ClearTrialStateLocked();
    void WipeRollbackSecretsLocked();
    bool BeginTrialRollback(uint32_t expected_generation,
                            const std::string& failed_ssid,
                            bool was_associated);
    void TryCompletePendingRollback(uint32_t expected_generation,
                                    bool issue_disconnect_if_unclear);
    bool CompleteRollbackConnectWithApiLock(
        uint32_t expected_generation,
        std::string& out_failed_ssid,
        std::string& out_restored_ssid,
        std::function<void(const std::string&, const std::string&)>& out_callback);
};

uint32_t ESP32WiFiAdapter::NextConnectionGenerationLocked() {
    CancelRecoveryLocked();
    ClearTrialStateLocked();
    WipeRollbackSecretsLocked();
    cloud_reachable_generation_ = 0;
    ++connection_generation_;
    if (connection_generation_ == 0) {
        ++connection_generation_;
    }
    return connection_generation_;
}

void ESP32WiFiAdapter::CancelRecoveryLocked() {
    connection_established_ = false;
    recovery_phase_ = RecoveryPhase::kIdle;
    recovery_retry_count_ = 0;
    recovery_due_us_ = 0;
}

void ESP32WiFiAdapter::ClearTrialStateLocked() {
    trial_active_ = false;
    trial_has_backup_ = false;
    trial_requires_cloud_ = false;
    trial_prior_attempts_ = 0;
    trial_started_us_ = 0;
    trial_deadline_us_ = 0;
}

void ESP32WiFiAdapter::WipeRollbackSecretsLocked() {
    rollback_pending_ = false;
    rollback_generation_ = 0;
    rollback_due_us_ = 0;
    rollback_failed_ssid_.clear();
    rollback_ssid_.clear();
    WipePassword(rollback_password_);
}

void ESP32WiFiAdapter::ScheduleRecoveryLocked() {
    const uint32_t delay = WiFiRecoveryBackoffMs(recovery_retry_count_);
    if (recovery_retry_count_ < 5) ++recovery_retry_count_;
    recovery_due_us_ = esp_timer_get_time() + static_cast<int64_t>(delay) * 1000;
    recovery_phase_ = RecoveryPhase::kBackoff;
    status_ = WiFiStatus::kConnecting;
    sta_connected_generation_ = 0;
    connected_ssid_.clear();
    ip_address_.clear();
    connect_callback_notified_ = false;
    ESP_LOGI(TAG, "WiFi recovery scheduled in %u ms", static_cast<unsigned>(delay));
}

void ESP32WiFiAdapter::RecoveryTimerCallback(TimerHandle_t timer) {
    auto* self = static_cast<ESP32WiFiAdapter*>(pvTimerGetTimerID(timer));
    uint32_t recovery_generation = 0;
    bool post_recovery = false;
    uint32_t trial_generation = 0;
    bool post_trial = false;
    {
        std::lock_guard<std::mutex> lock(self->state_mutex_);
        if (!self->initialized_ || self->disconnect_pending_) return;
        const int64_t now_us = esp_timer_get_time();
        if (self->connection_established_ &&
            self->recovery_phase_ != RecoveryPhase::kIdle &&
            now_us >= self->recovery_due_us_) {
            recovery_generation = self->connection_generation_;
            post_recovery = true;
        }
        if (self->rollback_pending_) {
            if (now_us >= self->rollback_due_us_) {
                trial_generation = self->rollback_generation_;
                post_trial = true;
            }
        } else if (self->trial_active_ && now_us >= self->trial_deadline_us_) {
            trial_generation = self->connection_generation_;
            post_trial = true;
        }
    }
    // Never run driver APIs or block the shared timer daemon. A full event
    // queue is retried on the next tick, with the same generation/deadline.
    if (post_recovery) {
        (void)esp_event_post(RODAK_WIFI_RECOVERY_EVENT, kRecoveryEventTick,
                             &recovery_generation, sizeof(recovery_generation), 0);
    }
    if (post_trial) {
        (void)esp_event_post(RODAK_WIFI_RECOVERY_EVENT, kTrialEventTick,
                             &trial_generation, sizeof(trial_generation), 0);
    }
}

void ESP32WiFiAdapter::HandleTrialTick(uint32_t generation) {
    bool complete_pending_rollback = false;
    bool promote_trial = false;
    bool trigger_rollback = false;
    bool was_associated = false;
    std::string target_ssid;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!initialized_ || disconnect_pending_) return;
        const int64_t now_us = esp_timer_get_time();
        if (rollback_pending_) {
            if (rollback_generation_ == generation && now_us >= rollback_due_us_) {
                complete_pending_rollback = true;
            }
        } else if (trial_active_ && connection_generation_ == generation) {
            WiFiTrialEvaluationInput eval;
            eval.trial_active = trial_active_;
            eval.has_backup = trial_has_backup_;
            eval.requires_cloud_confirmation = trial_requires_cloud_;
            eval.has_ip = (status_ == WiFiStatus::kConnected);
            eval.cloud_confirmed =
                eval.has_ip && (cloud_reachable_generation_ == connection_generation_);
            eval.failed_attempts = trial_prior_attempts_;
            eval.elapsed_ms = (now_us - trial_started_us_) / 1000;
            const WiFiTrialDecision decision = EvaluateWiFiTrial(eval);
            if (decision == WiFiTrialDecision::kPromote) {
                promote_trial = true;
                target_ssid = target_ssid_;
                ClearTrialStateLocked();
            } else if (decision == WiFiTrialDecision::kRollback) {
                trigger_rollback = true;
                target_ssid = target_ssid_;
                was_associated = status_ == WiFiStatus::kConnected ||
                                 sta_connected_generation_ != 0 ||
                                 connection_established_ ||
                                 !connected_ssid_.empty();
                ClearTrialStateLocked();
            }
        }
    }

    if (complete_pending_rollback) {
        TryCompletePendingRollback(generation, true);
    } else if (promote_trial) {
        WiFiConfig wifi_config_store;
        (void)wifi_config_store.ConfirmTrial(target_ssid);
    } else if (trigger_rollback) {
        (void)BeginTrialRollback(generation, target_ssid, was_associated);
    }
}

bool ESP32WiFiAdapter::CompleteRollbackConnectWithApiLock(
    uint32_t expected_generation,
    std::string& out_failed_ssid,
    std::string& out_restored_ssid,
    std::function<void(const std::string&, const std::string&)>& out_callback) {
    out_failed_ssid.clear();
    out_restored_ssid.clear();
    out_callback = nullptr;

    std::string restored_password;
    uint32_t connect_generation = 0;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!initialized_ || disconnect_pending_ || !rollback_pending_ ||
            rollback_generation_ != expected_generation) {
            return false;
        }
        out_failed_ssid = std::move(rollback_failed_ssid_);
        out_restored_ssid = std::move(rollback_ssid_);
        restored_password = std::move(rollback_password_);
        WipeRollbackSecretsLocked();
        connect_generation = NextConnectionGenerationLocked();
        sta_connected_generation_ = 0;
        connect_command_pending_ = true;
        connect_callback_notified_ = false;
        target_ssid_ = out_restored_ssid;
        connected_ssid_.clear();
        ip_address_.clear();
        disconnect_target_ssid_.clear();
        connect_callback_ = [](WiFiStatus) {};
        retry_count_ = 0;
        status_ = WiFiStatus::kConnecting;
        out_callback = trial_rollback_callback_;
    }

    wifi_config_t backup_config = {};
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (!out_restored_ssid.empty() &&
        out_restored_ssid.size() <= sizeof(backup_config.sta.ssid) &&
        restored_password.size() < sizeof(backup_config.sta.password)) {
        std::memcpy(backup_config.sta.ssid, out_restored_ssid.data(), out_restored_ssid.size());
        if (!restored_password.empty()) {
            std::memcpy(backup_config.sta.password, restored_password.data(),
                        restored_password.size());
        }
        err = esp_wifi_set_config(WIFI_IF_STA, &backup_config);
        if (err == ESP_OK) {
            err = esp_wifi_connect();
        }
    }
    WipeWifiConfigPassword(backup_config);
    WipePassword(restored_password);

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (connection_generation_ == connect_generation) {
            connect_command_pending_ = false;
            if (err != ESP_OK) {
                status_ = WiFiStatus::kFailed;
                connect_callback_ = nullptr;
                target_ssid_.clear();
            }
        }
    }

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to reconnect rolled-back WiFi '%s': %s",
                 out_restored_ssid.c_str(), esp_err_to_name(err));
    } else {
        ESP_LOGW(TAG, "WiFi trial rolled back from '%s' to '%s'",
                 out_failed_ssid.c_str(), out_restored_ssid.c_str());
    }
    return true;
}

bool ESP32WiFiAdapter::BeginTrialRollback(uint32_t expected_generation,
                                          const std::string& failed_ssid,
                                          bool was_associated) {
    WiFiConfig wifi_config_store;
    std::string restored_ssid;
    std::string restored_password;
    if (!wifi_config_store.RollbackTrial(restored_ssid, restored_password, failed_ssid)) {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (initialized_ && !disconnect_pending_ &&
            connection_generation_ == expected_generation &&
            !connection_established_) {
            status_ = WiFiStatus::kFailed;
            target_ssid_.clear();
            connect_command_pending_ = false;
            connect_callback_ = nullptr;
        }
        return false;
    }

    bool completed = false;
    std::string cb_failed_ssid;
    std::string cb_restored_ssid;
    std::function<void(const std::string&, const std::string&)> rollback_cb;
    {
        std::lock_guard<std::mutex> api_lock(api_mutex_);
        uint32_t rollback_gen = 0;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (!initialized_ || disconnect_pending_ ||
                connection_generation_ != expected_generation) {
                WipePassword(restored_password);
                return false;
            }
            rollback_gen = NextConnectionGenerationLocked();
            rollback_pending_ = true;
            rollback_generation_ = rollback_gen;
            rollback_due_us_ = esp_timer_get_time() + kRecoveryStopPollUs;
            rollback_failed_ssid_ = failed_ssid;
            rollback_ssid_ = std::move(restored_ssid);
            rollback_password_ = std::move(restored_password);
            sta_connected_generation_ = 0;
            connect_command_pending_ = false;
            connect_callback_notified_ = false;
            connect_callback_ = nullptr;
            target_ssid_ = rollback_ssid_;
            connected_ssid_.clear();
            ip_address_.clear();
            status_ = WiFiStatus::kConnecting;
        }
        WipePassword(restored_password);

        if (!was_associated) {
            completed = CompleteRollbackConnectWithApiLock(
                rollback_gen, cb_failed_ssid, cb_restored_ssid, rollback_cb);
        } else {
            const esp_err_t disc_err = esp_wifi_disconnect();
            if (IsExplicitlyDisconnected(disc_err)) {
                completed = CompleteRollbackConnectWithApiLock(
                    rollback_gen, cb_failed_ssid, cb_restored_ssid, rollback_cb);
            } else {
                std::lock_guard<std::mutex> lock(state_mutex_);
                if (initialized_ && !disconnect_pending_ && rollback_pending_ &&
                    rollback_generation_ == rollback_gen) {
                    rollback_due_us_ = esp_timer_get_time() + kRecoveryStopPollUs;
                }
            }
        }
    }

    if (completed && rollback_cb) {
        rollback_cb(cb_failed_ssid, cb_restored_ssid);
    }
    return true;
}

void ESP32WiFiAdapter::TryCompletePendingRollback(uint32_t expected_generation,
                                                  bool issue_disconnect_if_unclear) {
    bool completed = false;
    std::string cb_failed_ssid;
    std::string cb_restored_ssid;
    std::function<void(const std::string&, const std::string&)> rollback_cb;
    {
        std::lock_guard<std::mutex> api_lock(api_mutex_);
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (!initialized_ || disconnect_pending_ || !rollback_pending_ ||
                rollback_generation_ != expected_generation) {
                return;
            }
        }
        wifi_ap_record_t current_ap = {};
        const esp_err_t ap_err = esp_wifi_sta_get_ap_info(&current_ap);
        bool driver_disconnected = IsExplicitlyDisconnected(ap_err);
        if (!driver_disconnected && (ap_err == ESP_OK || issue_disconnect_if_unclear)) {
            const esp_err_t disc_err = esp_wifi_disconnect();
            driver_disconnected = IsExplicitlyDisconnected(disc_err);
        }
        if (driver_disconnected) {
            completed = CompleteRollbackConnectWithApiLock(
                expected_generation, cb_failed_ssid, cb_restored_ssid, rollback_cb);
        } else {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (initialized_ && !disconnect_pending_ && rollback_pending_ &&
                rollback_generation_ == expected_generation) {
                rollback_due_us_ = esp_timer_get_time() + kRecoveryStopPollUs;
            }
        }
    }

    if (completed && rollback_cb) {
        rollback_cb(cb_failed_ssid, cb_restored_ssid);
    }
}

void ESP32WiFiAdapter::HandleRecoveryTick(uint32_t generation) {
    std::lock_guard<std::mutex> api_lock(api_mutex_);
    RecoveryPhase phase;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!initialized_ || disconnect_pending_ || connection_generation_ != generation ||
            !connection_established_ || recovery_phase_ == RecoveryPhase::kIdle ||
            esp_timer_get_time() < recovery_due_us_) return;
        phase = recovery_phase_;
        if (phase == RecoveryPhase::kBackoff) {
            recovery_phase_ = RecoveryPhase::kConnecting;
            recovery_due_us_ = esp_timer_get_time() + kRecoveryAttemptTimeoutUs;
            connect_command_pending_ = true;
        } else {
            // A timed-out association/DHCP attempt cannot overlap a new one.
            recovery_phase_ = RecoveryPhase::kStopping;
            recovery_due_us_ = esp_timer_get_time() + kRecoveryStopPollUs;
            sta_connected_generation_ = 0;
            connected_ssid_.clear();
            ip_address_.clear();
        }
    }
    if (phase == RecoveryPhase::kBackoff) {
        ESP_LOGI(TAG, "Recovering WiFi connection");
        const esp_err_t error = esp_wifi_connect();
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (initialized_ && connection_generation_ == generation && !disconnect_pending_) {
            connect_command_pending_ = false;
            if (error != ESP_OK) ScheduleRecoveryLocked();
        }
    } else {
        if (phase == RecoveryPhase::kConnecting) {
            ESP_LOGW(TAG, "WiFi recovery attempt timed out; waiting for disconnect");
        }
        const esp_err_t error = esp_wifi_disconnect();
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (initialized_ && connection_generation_ == generation && !disconnect_pending_ &&
            recovery_phase_ == RecoveryPhase::kStopping && IsExplicitlyDisconnected(error)) {
            ScheduleRecoveryLocked();
        }
    }
}

bool ESP32WiFiAdapter::HandleRecoveryDisconnect(const wifi_event_sta_disconnected_t& event) {
    std::lock_guard<std::mutex> api_lock(api_mutex_);
    uint32_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!initialized_ || disconnect_pending_ || !connection_established_) return false;
        if (connect_command_pending_ || recovery_phase_ == RecoveryPhase::kBackoff ||
            !EventSSIDMatchesOrUnknown(target_ssid_, event.ssid, event.ssid_len)) return true;
        generation = connection_generation_;
    }
    wifi_ap_record_t current_ap = {};
    const esp_err_t error = esp_wifi_sta_get_ap_info(&current_ap);
    // A delayed DISCONNECTED for the same SSID cannot tear down a live link.
    if (error == ESP_OK) return true;
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (initialized_ && !disconnect_pending_ && connection_generation_ == generation &&
        connection_established_ && recovery_phase_ != RecoveryPhase::kBackoff) {
        if (IsExplicitlyDisconnected(error)) {
            ScheduleRecoveryLocked();
        } else {
            // Unknown driver state is not proof of a closed attempt. Keep the
            // cancellation barrier armed and retry it without overlapping STA work.
            recovery_phase_ = RecoveryPhase::kStopping;
            recovery_due_us_ = esp_timer_get_time() + kRecoveryStopPollUs;
            status_ = WiFiStatus::kConnecting;
            sta_connected_generation_ = 0;
            connected_ssid_.clear();
            ip_address_.clear();
        }
    }
    return true;
}

uint32_t ESP32WiFiAdapter::NextScanGenerationLocked() {
    ++scan_generation_;
    if (scan_generation_ == 0) {
        ++scan_generation_;
    }
    return scan_generation_;
}

bool ESP32WiFiAdapter::IsEventTaskContext() const {
    if (g_in_wifi_event_handler) {
        return true;
    }
    void* event_task = event_task_handle_.load(std::memory_order_acquire);
    return event_task != nullptr &&
           event_task == static_cast<void*>(xTaskGetCurrentTaskHandle());
}

bool ESP32WiFiAdapter::HasActiveAttemptLocked() const {
    if (rollback_pending_) {
        return true;
    }
    // A failed attempt was already torn down by the disconnect event that failed it.
    if (status_ == WiFiStatus::kFailed && target_ssid_.empty() && connected_ssid_.empty() &&
        !connect_command_pending_ && sta_connected_generation_ == 0 && !connect_callback_) {
        return false;
    }
    return status_ != WiFiStatus::kDisconnected ||
           connect_command_pending_ ||
           sta_connected_generation_ != 0 ||
           !target_ssid_.empty() ||
           !connected_ssid_.empty() ||
           static_cast<bool>(connect_callback_);
}

void ESP32WiFiAdapter::CompleteDisconnectLocked() {
    ClearTrialStateLocked();
    WipeRollbackSecretsLocked();
    cloud_reachable_generation_ = 0;
    disconnect_pending_ = false;
    disconnect_command_pending_ = false;
    disconnect_event_seen_ = false;
    disconnect_was_associated_ = false;
    disconnect_verify_in_flight_ = false;
    disconnect_target_ssid_.clear();
    status_ = WiFiStatus::kDisconnected;
    connect_command_pending_ = false;
    connect_callback_notified_ = false;
    sta_connected_generation_ = 0;
    target_ssid_.clear();
    connected_ssid_.clear();
    ip_address_.clear();
    connect_callback_ = nullptr;
    retry_count_ = kMaxRetries;
    disconnect_condition_.notify_all();
}

bool ESP32WiFiAdapter::Init() {
    std::unique_lock<std::mutex> operation_lock(operation_mutex_);
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (initialized_) {
            return true;
        }
    }

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ret = nvs_flash_erase();
        if (ret == ESP_OK) {
            ret = nvs_flash_init();
        }
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "NVS initialization failed: %s", esp_err_to_name(ret));
        return false;
    }

    ret = esp_netif_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Network interface initialization failed: %s", esp_err_to_name(ret));
        return false;
    }

    ret = esp_event_loop_create_default();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "Default event loop initialization failed: %s", esp_err_to_name(ret));
        return false;
    }

    esp_netif_t* sta_netif = nullptr;
    {
        std::lock_guard<std::mutex> api_lock(api_mutex_);
        sta_netif = esp_netif_create_default_wifi_sta();
    }
    if (sta_netif == nullptr) {
        ESP_LOGE(TAG, "Failed to create default WiFi STA interface");
        return false;
    }

    wifi_init_config_t wifi_init = WIFI_INIT_CONFIG_DEFAULT();
    {
        std::lock_guard<std::mutex> api_lock(api_mutex_);
        ret = esp_wifi_init(&wifi_init);
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "WiFi driver initialization failed: %s", esp_err_to_name(ret));
        {
            std::lock_guard<std::mutex> api_lock(api_mutex_);
            esp_netif_destroy_default_wifi(sta_netif);
        }
        return false;
    }

    esp_event_handler_instance_t wifi_instance = nullptr;
    esp_event_handler_instance_t ip_instance = nullptr;
    ret = esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &ESP32WiFiAdapter::WiFiEventHandler,
        this, &wifi_instance);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "WiFi event registration failed: %s", esp_err_to_name(ret));
        {
            std::lock_guard<std::mutex> api_lock(api_mutex_);
            (void)esp_wifi_deinit();
            esp_netif_destroy_default_wifi(sta_netif);
        }
        return false;
    }

    // Register all IP events so DHCP renewals and LOST_IP can be associated
    // with the same station generation.
    ret = esp_event_handler_instance_register(
        IP_EVENT, ESP_EVENT_ANY_ID, &ESP32WiFiAdapter::WiFiEventHandler,
        this, &ip_instance);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "IP event registration failed: %s", esp_err_to_name(ret));
        (void)esp_event_handler_instance_unregister(
            WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_instance);
        {
            std::lock_guard<std::mutex> api_lock(api_mutex_);
            (void)esp_wifi_deinit();
            esp_netif_destroy_default_wifi(sta_netif);
        }
        return false;
    }

    {
        std::lock_guard<std::mutex> api_lock(api_mutex_);
        ret = esp_wifi_set_mode(WIFI_MODE_STA);
        if (ret == ESP_OK) {
            ret = esp_wifi_start();
        }
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start WiFi driver: %s", esp_err_to_name(ret));
        (void)esp_event_handler_instance_unregister(IP_EVENT, ESP_EVENT_ANY_ID, ip_instance);
        (void)esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_instance);
        {
            std::lock_guard<std::mutex> api_lock(api_mutex_);
            (void)esp_wifi_deinit();
            esp_netif_destroy_default_wifi(sta_netif);
        }
        return false;
    }

    esp_event_handler_instance_t recovery_instance = nullptr;
    TimerHandle_t recovery_timer = nullptr;
    ret = esp_event_handler_instance_register(
        RODAK_WIFI_RECOVERY_EVENT, ESP_EVENT_ANY_ID, &ESP32WiFiAdapter::WiFiEventHandler,
        this, &recovery_instance);
    if (ret == ESP_OK) {
        recovery_timer = xTimerCreate("wifi_recovery", pdMS_TO_TICKS(1000), pdTRUE,
                                      this, &ESP32WiFiAdapter::RecoveryTimerCallback);
        if (recovery_timer == nullptr) ret = ESP_ERR_NO_MEM;
        else if (xTimerStart(recovery_timer, portMAX_DELAY) != pdPASS) ret = ESP_FAIL;
    }
    if (ret != ESP_OK) {
        DeleteRecoveryTimer(recovery_timer);
        if (recovery_instance != nullptr) {
            (void)esp_event_handler_instance_unregister(
                RODAK_WIFI_RECOVERY_EVENT, ESP_EVENT_ANY_ID, recovery_instance);
        }
        (void)esp_event_handler_instance_unregister(IP_EVENT, ESP_EVENT_ANY_ID, ip_instance);
        (void)esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_instance);
        std::lock_guard<std::mutex> api_lock(api_mutex_);
        (void)esp_wifi_stop();
        (void)esp_wifi_deinit();
        esp_netif_destroy_default_wifi(sta_netif);
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        sta_netif_ = sta_netif;
        wifi_event_instance_ = wifi_instance;
        ip_event_instance_ = ip_instance;
        recovery_event_instance_ = recovery_instance;
        recovery_timer_ = recovery_timer;
        CancelRecoveryLocked();
        ClearTrialStateLocked();
        WipeRollbackSecretsLocked();
        cloud_reachable_generation_ = 0;
        wifi_driver_initialized_ = true;
        wifi_driver_started_ = true;
        initialized_ = true;
        status_ = WiFiStatus::kDisconnected;
        sta_connected_generation_ = 0;
        connect_command_pending_ = false;
        connect_callback_notified_ = false;
        disconnect_pending_ = false;
        disconnect_command_pending_ = false;
        disconnect_event_seen_ = false;
        disconnect_was_associated_ = false;
        disconnect_verify_in_flight_ = false;
        target_ssid_.clear();
        disconnect_target_ssid_.clear();
        connected_ssid_.clear();
        ip_address_.clear();
        scan_pending_ = false;
        scan_command_pending_ = false;
        scan_processing_ = false;
        scan_event_seen_ = false;
        scan_callback_ = nullptr;
        connect_callback_ = nullptr;
        retry_count_ = 0;
        event_task_handle_.store(nullptr, std::memory_order_release);
    }

    AnnounceLocalHostname(sta_netif);
    ESP_LOGI(TAG, "WiFi initialized");
    return true;
}

void ESP32WiFiAdapter::AnnounceLocalHostname(esp_netif_t* sta_netif) {
    uint8_t mac[6] = {};
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK) return;
    char hostname[20] = {};
    std::snprintf(hostname, sizeof(hostname), "rodakos-%02x%02x%02x", mac[3], mac[4], mac[5]);

    // DHCP 在首次关联时携带主机名，必须在 Connect 之前设置，路由器列表里才不是 "espressif"。
    esp_err_t ret = ESP_OK;
    {
        std::lock_guard<std::mutex> api_lock(api_mutex_);
        ret = esp_netif_set_hostname(sta_netif, hostname);
    }
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Failed to set DHCP hostname: %s", esp_err_to_name(ret));
    }

    // 与服务器发现共用同一个 mDNS 实例（mdns_init 可重入）；任务栈与记录已配置在 PSRAM，
    // 常驻不占内部堆。mDNS 跟随 STA 的 GOT_IP/LOST_IP 自动上线和下线。
    ret = mdns_init();
    if (ret == ESP_OK) ret = mdns_hostname_set(hostname);
    if (ret == ESP_OK) ret = mdns_instance_name_set("RodakOS");
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "mDNS hostname registration failed: %s", esp_err_to_name(ret));
        return;
    }
    ESP_LOGI(TAG, "mDNS hostname: %s.local", hostname);
}

void ESP32WiFiAdapter::Deinit() {
    const bool called_from_event_task = IsEventTaskContext();
    std::unique_lock<std::mutex> operation_lock(operation_mutex_);
    // Reserve the driver owner before invalidating state.  An event retry
    // holding api_mutex_ must finish before Deinit publishes the new epoch.
    std::unique_lock<std::mutex> api_lock(api_mutex_);

    esp_event_handler_instance_t wifi_instance = nullptr;
    esp_event_handler_instance_t ip_instance = nullptr;
    esp_event_handler_instance_t recovery_instance = nullptr;
    TimerHandle_t recovery_timer = nullptr;
    void* sta_netif = nullptr;
    bool driver_initialized = false;
    bool driver_started = false;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!initialized_ && !wifi_driver_initialized_ &&
            wifi_event_instance_ == nullptr && ip_event_instance_ == nullptr) {
            return;
        }

        // Invalidate queued events before unregistering handlers.
        initialized_ = false;
        (void)NextConnectionGenerationLocked();
        sta_connected_generation_ = 0;
        connect_command_pending_ = false;
        disconnect_pending_ = false;
        disconnect_command_pending_ = false;
        disconnect_event_seen_ = false;
        disconnect_was_associated_ = false;
        disconnect_verify_in_flight_ = false;
        target_ssid_.clear();
        disconnect_target_ssid_.clear();
        connected_ssid_.clear();
        ip_address_.clear();
        scan_pending_ = false;
        scan_command_pending_ = false;
        scan_processing_ = false;
        scan_event_seen_ = false;
        scan_callback_ = nullptr;
        connect_callback_ = nullptr;
        status_ = WiFiStatus::kDisconnected;
        wifi_instance = wifi_event_instance_;
        ip_instance = ip_event_instance_;
        wifi_event_instance_ = nullptr;
        ip_event_instance_ = nullptr;
        recovery_instance = recovery_event_instance_;
        recovery_event_instance_ = nullptr;
        recovery_timer = recovery_timer_;
        recovery_timer_ = nullptr;
        sta_netif = sta_netif_;
        sta_netif_ = nullptr;
        driver_initialized = wifi_driver_initialized_;
        driver_started = wifi_driver_started_;
        wifi_driver_initialized_ = false;
        wifi_driver_started_ = false;
        disconnect_condition_.notify_all();
    }

    api_lock.unlock();

    DeleteRecoveryTimer(recovery_timer);
    if (recovery_instance != nullptr) {
        (void)esp_event_handler_instance_unregister(
            RODAK_WIFI_RECOVERY_EVENT, ESP_EVENT_ANY_ID, recovery_instance);
    }

    if (ip_instance != nullptr) {
        const esp_err_t err = esp_event_handler_instance_unregister(
            IP_EVENT, ESP_EVENT_ANY_ID, ip_instance);
        if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
            ESP_LOGW(TAG, "Failed to unregister IP event handler: %s", esp_err_to_name(err));
        }
    }
    if (wifi_instance != nullptr) {
        const esp_err_t err = esp_event_handler_instance_unregister(
            WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_instance);
        if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
            ESP_LOGW(TAG, "Failed to unregister WiFi event handler: %s", esp_err_to_name(err));
        }
    }

    // Handler unregistration is queued by esp_event.  Keep a heap adapter
    // alive until all callbacks already in flight have returned.
    if (!called_from_event_task) {
        std::unique_lock<std::mutex> lock(state_mutex_);
        event_idle_condition_.wait(lock, [this]() {
            return event_callbacks_in_flight_ == 0;
        });
    }

    api_lock.lock();
    {
        if (driver_started) {
            const esp_err_t err = esp_wifi_stop();
            if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_INIT) {
                ESP_LOGW(TAG, "Failed to stop WiFi: %s", esp_err_to_name(err));
            }
        }
        if (driver_initialized) {
            const esp_err_t err = esp_wifi_deinit();
            if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_INIT) {
                ESP_LOGW(TAG, "Failed to deinitialize WiFi: %s", esp_err_to_name(err));
            }
        }
    }
    if (sta_netif != nullptr) {
        esp_netif_destroy_default_wifi(sta_netif);
    }
    api_lock.unlock();
    event_task_handle_.store(nullptr, std::memory_order_release);
    ESP_LOGI(TAG, "WiFi deinitialized");
}

void ESP32WiFiAdapter::CancelPendingScan() {
    std::lock_guard<std::mutex> api_lock(api_mutex_);
    bool stop_scan = false;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!scan_pending_ && !scan_processing_) {
            return;
        }
        stop_scan = true;
        scan_pending_ = false;
        scan_command_pending_ = false;
        scan_processing_ = false;
        scan_event_seen_ = false;
        scan_callback_ = nullptr;
        (void)NextScanGenerationLocked();
    }

    if (stop_scan) {
        const esp_err_t err = esp_wifi_scan_stop();
        if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_INIT &&
            err != ESP_ERR_WIFI_NOT_STARTED) {
            ESP_LOGD(TAG, "WiFi scan stop returned: %s", esp_err_to_name(err));
        }
    }
}

bool ESP32WiFiAdapter::StartScan(
    std::function<void(const std::vector<WiFiScanResult>&)> callback) {
    bool process_deferred_event = false;
    uint32_t generation = 0;
    esp_err_t err = ESP_OK;
    {
        std::unique_lock<std::mutex> operation_lock(operation_mutex_);
        std::lock_guard<std::mutex> api_lock(api_mutex_);
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (!initialized_) {
                ESP_LOGE(TAG, "WiFi not initialized");
                return false;
            }
            if (scan_pending_ || scan_processing_) {
                ESP_LOGW(TAG, "WiFi scan already in progress");
                return false;
            }
            if (disconnect_pending_ || rollback_pending_ ||
                status_ == WiFiStatus::kConnecting ||
                connect_command_pending_) {
                ESP_LOGW(TAG, "Cannot scan while WiFi operation is in progress");
                return false;
            }
            generation = NextScanGenerationLocked();
            scan_pending_ = true;
            scan_command_pending_ = true;
            scan_event_seen_ = false;
            scan_callback_ = std::move(callback);
        }

        wifi_scan_config_t scan_config = {};
        scan_config.show_hidden = false;
        scan_config.scan_type = WIFI_SCAN_TYPE_ACTIVE;
        {
            err = esp_wifi_scan_start(&scan_config, false);
        }

        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (scan_generation_ == generation && scan_pending_) {
                scan_command_pending_ = false;
                if (err != ESP_OK) {
                    scan_pending_ = false;
                    scan_event_seen_ = false;
                    scan_callback_ = nullptr;
                } else if (scan_event_seen_) {
                    process_deferred_event = true;
                }
            }
        }
    }

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start scan: %s", esp_err_to_name(err));
        return false;
    }
    ESP_LOGI(TAG, "WiFi scan started");
    if (process_deferred_event) {
        ProcessScanDone(nullptr, generation);
    }
    return true;
}

bool ESP32WiFiAdapter::Connect(const std::string& ssid,
                               const std::string& password,
                               std::function<void(WiFiStatus)> callback) {
    wifi_config_t wifi_config = {};
    if (ssid.empty() || ssid.size() > sizeof(wifi_config.sta.ssid) ||
        password.size() >= sizeof(wifi_config.sta.password)) {
        ESP_LOGE(TAG, "WiFi credentials exceed ESP-IDF limits");
        return false;
    }

    // Preserve all 32 SSID octets.  STA events carry an explicit length, so
    // truncating to 31 bytes would reject a legal full-length network.
    memcpy(wifi_config.sta.ssid, ssid.data(), ssid.size());
    if (!password.empty()) {
        memcpy(wifi_config.sta.password, password.data(), password.size());
    }

    std::unique_lock<std::mutex> operation_lock(operation_mutex_);
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!initialized_) {
            ESP_LOGE(TAG, "WiFi not initialized");
            return false;
        }
    }

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        last_failure_auth_rejected_ = false;
        auth_rejected_ssid_.clear();
    }
    // A prior attempt (including a timed-out barrier) must settle before IDF
    // accepts a new station configuration.
    if (!DisconnectAndWaitWithOperation(kConnectDisconnectTimeoutMs)) {
        WipeWifiConfigPassword(wifi_config);
        ESP_LOGW(TAG, "Cannot start WiFi connection before prior disconnect settles");
        return false;
    }
    CancelPendingScan();

    WiFiConfig wifi_config_store;
    WiFiTrialState trial_state;
    const bool matches_trial =
        wifi_config_store.GetTrialState(trial_state) &&
        trial_state.active && trial_state.has_backup &&
        trial_state.active_ssid == ssid;
    if (matches_trial) {
        WiFiTrialEvaluationInput pre_eval;
        pre_eval.trial_active = true;
        pre_eval.has_backup = true;
        pre_eval.failed_attempts = trial_state.failed_attempts;
        if (EvaluateWiFiTrial(pre_eval) == WiFiTrialDecision::kRollback) {
            std::string restored_ssid;
            std::string restored_password;
            if (wifi_config_store.RollbackTrial(restored_ssid, restored_password, ssid)) {
                WipeWifiConfigPassword(wifi_config);
                wifi_config_t backup_config = {};
                const bool valid_backup =
                    !restored_ssid.empty() &&
                    restored_ssid.size() <= sizeof(backup_config.sta.ssid) &&
                    restored_password.size() < sizeof(backup_config.sta.password);
                if (valid_backup) {
                    std::memcpy(backup_config.sta.ssid, restored_ssid.data(), restored_ssid.size());
                    if (!restored_password.empty()) {
                        std::memcpy(backup_config.sta.password, restored_password.data(),
                                    restored_password.size());
                    }
                }
                WipePassword(restored_password);

                esp_err_t backup_err = ESP_ERR_INVALID_STATE;
                std::function<void(const std::string&, const std::string&)> rollback_cb;
                if (valid_backup) {
                    uint32_t backup_gen = 0;
                    std::lock_guard<std::mutex> api_lock(api_mutex_);
                    {
                        std::lock_guard<std::mutex> lock(state_mutex_);
                        if (!initialized_ || disconnect_pending_) {
                            WipeWifiConfigPassword(backup_config);
                            return false;
                        }
                        backup_gen = NextConnectionGenerationLocked();
                        sta_connected_generation_ = 0;
                        connect_command_pending_ = true;
                        connect_callback_notified_ = false;
                        target_ssid_ = restored_ssid;
                        connected_ssid_.clear();
                        ip_address_.clear();
                        disconnect_target_ssid_.clear();
                        connect_callback_ = [](WiFiStatus) {};
                        retry_count_ = 0;
                        status_ = WiFiStatus::kConnecting;
                        rollback_cb = trial_rollback_callback_;
                    }
                    backup_err = esp_wifi_set_config(WIFI_IF_STA, &backup_config);
                    if (backup_err == ESP_OK) {
                        backup_err = esp_wifi_connect();
                    }
                    {
                        std::lock_guard<std::mutex> lock(state_mutex_);
                        if (connection_generation_ == backup_gen) {
                            connect_command_pending_ = false;
                            if (backup_err != ESP_OK) {
                                status_ = WiFiStatus::kFailed;
                                connect_callback_ = nullptr;
                                target_ssid_.clear();
                            }
                        }
                    }
                }
                WipeWifiConfigPassword(backup_config);
                operation_lock.unlock();
                if (rollback_cb) {
                    rollback_cb(ssid, restored_ssid);
                }
                if (backup_err != ESP_OK) {
                    ESP_LOGW(TAG, "Failed to start rolled-back WiFi '%s': %s",
                             restored_ssid.c_str(), esp_err_to_name(backup_err));
                    return false;
                }
                ESP_LOGW(TAG, "WiFi trial budget exhausted for '%s'; reconnecting to '%s'",
                         ssid.c_str(), restored_ssid.c_str());
                return true;
            }
        }
    }

    bool arm_trial = false;
    bool trial_requires_cloud = false;
    int32_t trial_prior_attempts = 0;
    if (matches_trial) {
        trial_prior_attempts = trial_state.failed_attempts;
        int32_t recorded_attempts = trial_prior_attempts;
        (void)wifi_config_store.RecordTrialAttempt(recorded_attempts);
        std::function<bool()> cloud_probe;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            cloud_probe = trial_requires_cloud_probe_;
        }
        trial_requires_cloud = cloud_probe ? cloud_probe() : false;
        arm_trial = true;
    }

    uint32_t generation = 0;
    esp_err_t err = ESP_OK;
    {
        std::lock_guard<std::mutex> api_lock(api_mutex_);
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (!initialized_ || disconnect_pending_) {
                WipeWifiConfigPassword(wifi_config);
                return false;
            }
            generation = NextConnectionGenerationLocked();
            sta_connected_generation_ = 0;
            connect_command_pending_ = true;
            connect_callback_notified_ = false;
            target_ssid_ = ssid;
            connected_ssid_.clear();
            ip_address_.clear();
            disconnect_target_ssid_.clear();
            connect_callback_ = std::move(callback);
            retry_count_ = 0;
            status_ = WiFiStatus::kConnecting;
            if (arm_trial) {
                const int64_t now_us = esp_timer_get_time();
                trial_active_ = true;
                trial_has_backup_ = true;
                trial_requires_cloud_ = trial_requires_cloud;
                trial_prior_attempts_ = trial_prior_attempts;
                trial_started_us_ = now_us;
                trial_deadline_us_ = now_us + static_cast<int64_t>(kWiFiTrialTimeoutMs) * 1000;
            }
        }
        err = esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
        WipeWifiConfigPassword(wifi_config);
        if (err == ESP_OK) {
            err = esp_wifi_connect();
        }

        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (connection_generation_ == generation) {
                connect_command_pending_ = false;
                if (err != ESP_OK) {
                    ClearTrialStateLocked();
                    status_ = WiFiStatus::kFailed;
                    connect_callback_ = nullptr;
                }
            }
        }
    }

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to start WiFi connection: %s", esp_err_to_name(err));
        return false;
    }
    ESP_LOGI(TAG, "Connecting to WiFi: %s", ssid.c_str());
    return true;
}

void ESP32WiFiAdapter::Disconnect() {
    (void)DisconnectAndWait(0);
}

bool ESP32WiFiAdapter::StartDisconnectWithoutOperation() {
    CancelPendingScan();
    std::lock_guard<std::mutex> api_lock(api_mutex_);
    bool need_issue = false;
    uint32_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!initialized_) {
            return true;
        }
        if (!disconnect_pending_ && !HasActiveAttemptLocked()) {
            return true;
        }
        if (!disconnect_pending_) {
            disconnect_was_associated_ =
                status_ == WiFiStatus::kConnected ||
                sta_connected_generation_ != 0 ||
                !connected_ssid_.empty();
            generation = NextConnectionGenerationLocked();
            sta_connected_generation_ = 0;
            disconnect_target_ssid_ = connected_ssid_.empty() ? target_ssid_ : connected_ssid_;
            disconnect_pending_ = true;
            disconnect_command_pending_ = true;
            disconnect_event_seen_ = false;
            status_ = WiFiStatus::kDisconnected;
            connect_command_pending_ = false;
            connect_callback_ = nullptr;
            retry_count_ = kMaxRetries;
            target_ssid_.clear();
            connected_ssid_.clear();
            ip_address_.clear();
            need_issue = true;
        } else {
            generation = connection_generation_;
            disconnect_command_pending_ = true;
            need_issue = true;
        }
    }

    if (!need_issue) {
        return false;
    }
    const esp_err_t err = esp_wifi_disconnect();
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (disconnect_pending_ && connection_generation_ == generation) {
            disconnect_command_pending_ = false;
            if (IsExplicitlyDisconnected(err)) {
                CompleteDisconnectLocked();
            }
        }
    }
    if (err != ESP_OK && !IsExplicitlyDisconnected(err)) {
        ESP_LOGW(TAG, "Failed to disconnect WiFi: %s", esp_err_to_name(err));
    }
    return IsExplicitlyDisconnected(err);
}

void ESP32WiFiAdapter::VerifyDisconnect(uint32_t generation, uint32_t event_serial) {
    std::lock_guard<std::mutex> api_lock(api_mutex_);
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!initialized_ || !disconnect_pending_ ||
            connection_generation_ != generation ||
            disconnect_verify_in_flight_) {
            return;
        }
        disconnect_verify_in_flight_ = true;
    }

    esp_err_t ap_error = ESP_FAIL;
    esp_err_t disconnect_error = ESP_OK;
    wifi_ap_record_t ap_info = {};
    ap_error = esp_wifi_sta_get_ap_info(&ap_info);
    if (ap_error == ESP_OK) {
        // A same-SSID event may be stale while the station is still
        // associated.  Re-arm the asynchronous disconnect and keep the
        // barrier pending.
        disconnect_error = esp_wifi_disconnect();
    }
    const bool driver_disconnected = IsExplicitlyDisconnected(ap_error) ||
                                     IsExplicitlyDisconnected(disconnect_error);

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        disconnect_verify_in_flight_ = false;
        if (!initialized_ || !disconnect_pending_ ||
            connection_generation_ != generation) {
            return;
        }
        // A newer event still belongs to this barrier; a direct driver query
        // proving NOT_CONNECT is sufficient even if its serial changed.
        if (driver_disconnected) {
            CompleteDisconnectLocked();
        } else if (event_serial != disconnect_event_serial_) {
            // Leave the barrier armed.  The newer event will schedule another
            // verification, or the next explicit wait will retry it.
            disconnect_event_seen_ = true;
        }
    }
}

bool ESP32WiFiAdapter::DisconnectAndWaitWithOperation(uint32_t timeout_ms) {
    if (timeout_ms > 0 && IsEventTaskContext()) {
        ESP_LOGW(TAG, "Cannot synchronously wait for disconnect from WiFi event task");
        return false;
    }

    CancelPendingScan();

    uint32_t generation = 0;
    uint32_t event_serial = 0;
    bool issue_disconnect = false;
    bool verify_after_command = false;
    esp_err_t err = ESP_OK;
    {
        // Reserve the driver command before publishing a new generation.  A
        // retry handler holding api_mutex_ cannot then be overtaken by a new
        // Connect/Disconnect state transition.
        std::lock_guard<std::mutex> api_lock(api_mutex_);
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (!initialized_) {
                return true;
            }
            if (!disconnect_pending_ && !HasActiveAttemptLocked()) {
                return true;
            }

            if (!disconnect_pending_) {
                disconnect_was_associated_ =
                    status_ == WiFiStatus::kConnected ||
                    sta_connected_generation_ != 0 ||
                    !connected_ssid_.empty();
                generation = NextConnectionGenerationLocked();
                sta_connected_generation_ = 0;
                disconnect_target_ssid_ = connected_ssid_.empty() ? target_ssid_ : connected_ssid_;
                disconnect_pending_ = true;
                disconnect_event_seen_ = false;
                disconnect_command_pending_ = true;
                status_ = WiFiStatus::kDisconnected;
                connect_command_pending_ = false;
                connect_callback_ = nullptr;
                retry_count_ = kMaxRetries;
                target_ssid_.clear();
                connected_ssid_.clear();
                ip_address_.clear();
            } else {
                generation = connection_generation_;
                disconnect_command_pending_ = true;
            }
            event_serial = disconnect_event_serial_;
            issue_disconnect = true;
        }

        if (issue_disconnect) {
            err = esp_wifi_disconnect();
        }
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (disconnect_pending_ && connection_generation_ == generation) {
                disconnect_command_pending_ = false;
                if (IsExplicitlyDisconnected(err)) {
                    CompleteDisconnectLocked();
                } else {
                    verify_after_command = disconnect_event_seen_;
                }
            }
        }
    }
    if (issue_disconnect) {
        if (err != ESP_OK && !IsExplicitlyDisconnected(err)) {
            ESP_LOGW(TAG, "Failed to disconnect WiFi: %s", esp_err_to_name(err));
            return false;
        }
        if (IsExplicitlyDisconnected(err)) {
            return true;
        }
        if (verify_after_command) {
            VerifyDisconnect(generation, event_serial);
        }
    }

    if (timeout_ms == 0) {
        return false;
    }

    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    std::unique_lock<std::mutex> lock(state_mutex_);
    while (disconnect_pending_) {
        if (disconnect_condition_.wait_until(lock, deadline) !=
            std::cv_status::timeout) {
            continue;
        }

        const bool should_verify = disconnect_event_seen_ || disconnect_was_associated_;
        const uint32_t current_generation = connection_generation_;
        const uint32_t current_serial = disconnect_event_serial_;
        lock.unlock();
        if (should_verify) {
            VerifyDisconnect(current_generation, current_serial);
        }
        lock.lock();
        break;
    }

    if (disconnect_pending_) {
        ESP_LOGW(TAG, "Timed out waiting for WiFi disconnect");
        return false;
    }
    return true;
}

bool ESP32WiFiAdapter::DisconnectAndWait(uint32_t timeout_ms) {
    if (IsEventTaskContext()) {
        if (timeout_ms > 0) {
            return false;
        }
        std::unique_lock<std::mutex> operation_lock(operation_mutex_, std::try_to_lock);
        if (!operation_lock.owns_lock()) {
            return StartDisconnectWithoutOperation();
        }
        return DisconnectAndWaitWithOperation(0);
    }

    std::unique_lock<std::mutex> operation_lock(operation_mutex_);
    return DisconnectAndWaitWithOperation(timeout_ms);
}

WiFiStatus ESP32WiFiAdapter::GetStatus() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return status_;
}

std::string ESP32WiFiAdapter::GetConnectedSSID() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return connected_ssid_;
}

std::string ESP32WiFiAdapter::GetIPAddress() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return ip_address_;
}

WiFiLinkInfo ESP32WiFiAdapter::GetLinkInfo() const {
    WiFiLinkInfo info;
    void* netif = nullptr;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (status_ != WiFiStatus::kConnected) return info;
        netif = sta_netif_;
    }
    wifi_ap_record_t ap{};
    esp_netif_ip_info_t ip{};
    if (netif == nullptr || esp_wifi_sta_get_ap_info(&ap) != ESP_OK ||
        esp_netif_get_ip_info(static_cast<esp_netif_t*>(netif), &ip) != ESP_OK) {
        return info;
    }
    char text[16];
    std::snprintf(text, sizeof(text), IPSTR, IP2STR(&ip.gw));
    info.gateway = text;
    std::snprintf(text, sizeof(text), IPSTR, IP2STR(&ip.netmask));
    info.netmask = text;
    info.rssi = ap.rssi;
    info.valid = true;
    return info;
}

bool ESP32WiFiAdapter::LastFailureWasAuthRejected() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return last_failure_auth_rejected_;
}

std::string ESP32WiFiAdapter::AuthRejectedSSID() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return last_failure_auth_rejected_ ? auth_rejected_ssid_ : std::string();
}

void ESP32WiFiAdapter::SetTrialRequiresCloudCheck(std::function<bool()> probe) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    trial_requires_cloud_probe_ = std::move(probe);
}

void ESP32WiFiAdapter::SetTrialRollbackCallback(
    std::function<void(const std::string&, const std::string&)> callback) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    trial_rollback_callback_ = std::move(callback);
}

void ESP32WiFiAdapter::NotifyCloudReachable() {
    bool promote_trial = false;
    std::string promote_ssid;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!initialized_ || disconnect_pending_ || rollback_pending_ ||
            status_ != WiFiStatus::kConnected) {
            return;
        }
        cloud_reachable_generation_ = connection_generation_;
        if (trial_active_) {
            WiFiTrialEvaluationInput eval;
            eval.trial_active = trial_active_;
            eval.has_backup = trial_has_backup_;
            eval.requires_cloud_confirmation = trial_requires_cloud_;
            eval.has_ip = true;
            eval.cloud_confirmed = true;
            eval.failed_attempts = trial_prior_attempts_;
            eval.elapsed_ms = (esp_timer_get_time() - trial_started_us_) / 1000;
            if (EvaluateWiFiTrial(eval) == WiFiTrialDecision::kPromote) {
                promote_trial = true;
                promote_ssid = target_ssid_;
                ClearTrialStateLocked();
            }
        }
    }
    if (promote_trial) {
        WiFiConfig wifi_config_store;
        (void)wifi_config_store.ConfirmTrial(promote_ssid);
    }
}

void ESP32WiFiAdapter::SyncTrialFromStorage() {
    WiFiConfig wifi_config_store;
    WiFiTrialState trial_state;
    if (!wifi_config_store.GetTrialState(trial_state) ||
        !trial_state.active || !trial_state.has_backup ||
        trial_state.active_ssid.empty()) {
        return;
    }

    std::function<bool()> cloud_probe;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        cloud_probe = trial_requires_cloud_probe_;
    }
    const bool requires_cloud = cloud_probe ? cloud_probe() : false;

    bool promote_trial = false;
    bool record_attempt = false;
    uint32_t rollback_post_generation = 0;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!initialized_ || disconnect_pending_ || rollback_pending_ ||
            target_ssid_ != trial_state.active_ssid) {
            return;
        }
        const int64_t now_us = esp_timer_get_time();
        const bool has_ip = (status_ == WiFiStatus::kConnected);
        const bool cloud_confirmed =
            has_ip && (cloud_reachable_generation_ == connection_generation_);
        const int32_t prior_attempts =
            trial_active_ ? trial_prior_attempts_ : trial_state.failed_attempts;
        const int64_t elapsed_ms =
            trial_active_ ? (now_us - trial_started_us_) / 1000 : 0;

        WiFiTrialEvaluationInput eval;
        eval.trial_active = true;
        eval.has_backup = true;
        eval.requires_cloud_confirmation = requires_cloud;
        eval.has_ip = has_ip;
        eval.cloud_confirmed = cloud_confirmed;
        eval.failed_attempts = prior_attempts;
        eval.elapsed_ms = elapsed_ms;

        const WiFiTrialDecision decision = EvaluateWiFiTrial(eval);
        if (decision == WiFiTrialDecision::kPromote) {
            promote_trial = true;
            ClearTrialStateLocked();
        } else if (decision == WiFiTrialDecision::kRollback) {
            trial_active_ = true;
            trial_has_backup_ = true;
            trial_requires_cloud_ = requires_cloud;
            trial_prior_attempts_ = prior_attempts;
            trial_started_us_ = now_us;
            trial_deadline_us_ = now_us;
            rollback_post_generation = connection_generation_;
        } else if (!trial_active_) {
            trial_active_ = true;
            trial_has_backup_ = true;
            trial_requires_cloud_ = requires_cloud;
            trial_prior_attempts_ = prior_attempts;
            trial_started_us_ = now_us;
            trial_deadline_us_ = now_us + static_cast<int64_t>(kWiFiTrialTimeoutMs) * 1000;
            record_attempt = true;
        }
    }

    if (promote_trial) {
        (void)wifi_config_store.ConfirmTrial(trial_state.active_ssid);
    } else if (rollback_post_generation != 0) {
        (void)esp_event_post(RODAK_WIFI_RECOVERY_EVENT, kTrialEventTick,
                             &rollback_post_generation, sizeof(rollback_post_generation), 0);
    } else if (record_attempt) {
        int32_t recorded = 0;
        (void)wifi_config_store.RecordTrialAttempt(recorded);
    }
}

void ESP32WiFiAdapter::ProcessScanDone(const wifi_event_sta_scan_done_t* event,
                                       uint32_t expected_generation) {
    uint32_t generation = 0;
    std::vector<wifi_ap_record_t> records;
    std::function<void(const std::vector<WiFiScanResult>&)> callback;
    esp_err_t scan_error = ESP_OK;
    uint16_t ap_count = 0;

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!initialized_ || !scan_pending_ || scan_processing_) {
            return;
        }
        generation = scan_generation_;
        if (expected_generation != 0 && expected_generation != generation) {
            return;
        }
        if (scan_command_pending_) {
            scan_event_seen_ = true;
            return;
        }
        scan_processing_ = true;
        if (event != nullptr && event->status != 0) {
            scan_error = ESP_FAIL;
        }
    }

    if (scan_error == ESP_OK) {
        std::lock_guard<std::mutex> api_lock(api_mutex_);
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (!initialized_ || !scan_pending_ ||
                scan_generation_ != generation || !scan_processing_) {
                return;
            }
        }
        scan_error = esp_wifi_scan_get_ap_num(&ap_count);
        if (scan_error == ESP_OK && ap_count > 0) {
            records.resize(ap_count);
            scan_error = esp_wifi_scan_get_ap_records(&ap_count, records.data());
        }
        if (scan_error != ESP_OK) {
            (void)esp_wifi_clear_ap_list();
        }
    }

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!initialized_ || !scan_pending_ || scan_generation_ != generation ||
            !scan_processing_) {
            return;
        }
        scan_pending_ = false;
        scan_command_pending_ = false;
        scan_processing_ = false;
        scan_event_seen_ = false;
        callback = std::move(scan_callback_);
    }

    std::vector<WiFiScanResult> results;
    if (scan_error == ESP_OK) {
        results.reserve(records.size());
        for (const auto& ap : records) {
            WiFiScanResult result;
            const char* ssid = reinterpret_cast<const char*>(ap.ssid);
            result.ssid.assign(ssid, strnlen(ssid, sizeof(ap.ssid)));
            result.rssi = ap.rssi;
            result.auth_mode = ap.authmode;
            result.is_secured = (ap.authmode != WIFI_AUTH_OPEN);
            results.push_back(std::move(result));
        }
    }

    if (scan_error != ESP_OK) {
        ESP_LOGW(TAG, "WiFi scan failed: %s", esp_err_to_name(scan_error));
    } else {
        ESP_LOGI(TAG, "Scan complete, found %u APs",
                 static_cast<unsigned>(results.size()));
    }
    if (callback) {
        callback(results);
    }
}

void ESP32WiFiAdapter::WiFiEventHandler(void* arg, esp_event_base_t event_base,
                                         int32_t event_id, void* event_data) {
    auto* self = static_cast<ESP32WiFiAdapter*>(arg);
    if (self == nullptr) {
        return;
    }

    self->event_task_handle_.store(
        static_cast<void*>(xTaskGetCurrentTaskHandle()), std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(self->state_mutex_);
        ++self->event_callbacks_in_flight_;
    }

    const bool previous = g_in_wifi_event_handler;
    g_in_wifi_event_handler = true;
    self->HandleWiFiEvent(event_base, event_id, event_data);
    g_in_wifi_event_handler = previous;

    {
        std::lock_guard<std::mutex> lock(self->state_mutex_);
        if (self->event_callbacks_in_flight_ > 0) {
            --self->event_callbacks_in_flight_;
        }
        if (self->event_callbacks_in_flight_ == 0) {
            self->event_idle_condition_.notify_all();
        }
    }
}

void ESP32WiFiAdapter::HandleWiFiEvent(esp_event_base_t event_base,
                                       int32_t event_id, void* event_data) {
    if (event_base == RODAK_WIFI_RECOVERY_EVENT) {
        if (event_data != nullptr) {
            const uint32_t generation = *static_cast<uint32_t*>(event_data);
            if (event_id == kRecoveryEventTick) {
                HandleRecoveryTick(generation);
            } else if (event_id == kTrialEventTick) {
                HandleTrialTick(generation);
            }
        }
    } else if (event_base == WIFI_EVENT) {
        switch (event_id) {
            case WIFI_EVENT_STA_START:
                ESP_LOGI(TAG, "WiFi STA started");
                break;

            case WIFI_EVENT_STA_CONNECTED: {
                auto* event = static_cast<wifi_event_sta_connected_t*>(event_data);
                if (event == nullptr || event->ssid_len > sizeof(event->ssid)) {
                    break;
                }
                // IDF events carry no generation. Check the live station under
                // the driver owner lock before assigning one to a delayed event.
                std::lock_guard<std::mutex> api_lock(api_mutex_);
                {
                    std::lock_guard<std::mutex> lock(state_mutex_);
                    if (!initialized_ || disconnect_pending_) break;
                }
                wifi_ap_record_t current_ap = {};
                if (esp_wifi_sta_get_ap_info(&current_ap) != ESP_OK ||
                    !APMatchesSSID(current_ap, event->ssid, event->ssid_len)) break;
                std::string connected_ssid;
                {
                    std::lock_guard<std::mutex> lock(state_mutex_);
                    if (initialized_ && !disconnect_pending_ && !rollback_pending_ &&
                        !connect_command_pending_ && status_ == WiFiStatus::kConnecting &&
                        recovery_phase_ != RecoveryPhase::kBackoff &&
                        recovery_phase_ != RecoveryPhase::kStopping &&
                        WiFiEventMatchesTargetSSID(
                            target_ssid_, event->ssid, event->ssid_len)) {
                        sta_connected_generation_ = connection_generation_;
                        connected_ssid_.assign(
                            reinterpret_cast<const char*>(event->ssid), event->ssid_len);
                        connected_ssid = connected_ssid_;
                    }
                }
                if (!connected_ssid.empty()) {
                    ESP_LOGI(TAG, "Connected to WiFi: %s", connected_ssid.c_str());
                }
                break;
            }

            case WIFI_EVENT_STA_DISCONNECTED: {
                auto* event = static_cast<wifi_event_sta_disconnected_t*>(event_data);
                if (event == nullptr || event->ssid_len > sizeof(event->ssid)) {
                    break;
                }
                if (HandleRecoveryDisconnect(*event)) break;

                bool verify_disconnect = false;
                uint32_t verify_generation = 0;
                uint32_t verify_serial = 0;
                bool complete_rollback = false;
                uint32_t pending_rollback_generation = 0;
                bool trigger_trial_rollback = false;
                uint32_t rollback_source_generation = 0;
                std::string rollback_failed_ssid;
                bool retry = false;
                int retry_count = 0;
                uint32_t retry_generation = 0;
                std::function<void(WiFiStatus)> callback;
                {
                    std::lock_guard<std::mutex> lock(state_mutex_);
                    if (!initialized_) {
                        break;
                    }

                    if (disconnect_pending_) {
                        const bool matches =
                            disconnect_target_ssid_.empty() ||
                            EventSSIDMatchesOrUnknown(
                                disconnect_target_ssid_, event->ssid, event->ssid_len);
                        if (!matches) {
                            break;
                        }
                        disconnect_event_seen_ = true;
                        ++disconnect_event_serial_;
                        if (disconnect_event_serial_ == 0) {
                            ++disconnect_event_serial_;
                        }
                        if (!disconnect_command_pending_ &&
                            !disconnect_verify_in_flight_) {
                            verify_disconnect = true;
                            verify_generation = connection_generation_;
                            verify_serial = disconnect_event_serial_;
                        }
                    } else if (rollback_pending_) {
                        const bool matches =
                            rollback_failed_ssid_.empty() ||
                            EventSSIDMatchesOrUnknown(
                                rollback_failed_ssid_, event->ssid, event->ssid_len);
                        if (matches) {
                            complete_rollback = true;
                            pending_rollback_generation = rollback_generation_;
                        }
                    } else {
                        if (connect_command_pending_ ||
                            !EventSSIDMatchesOrUnknown(
                                target_ssid_, event->ssid, event->ssid_len) ||
                            (status_ != WiFiStatus::kConnecting &&
                             status_ != WiFiStatus::kConnected)) {
                            break;
                        }

                        sta_connected_generation_ = 0;
                        connected_ssid_.clear();
                        ip_address_.clear();
                        const bool auth_rejected =
                            ClassifyWiFiDisconnectReason(event->reason) == WiFiFailureKind::kAuthRejected;
                        // Retrying a rejected password only delays the prompt to re-enter it.
                        if (!auth_rejected && ShouldRetryWiFiConnection(
                                retry_count_, kMaxRetries,
                                status_ == WiFiStatus::kConnecting ||
                                    status_ == WiFiStatus::kConnected,
                                connect_callback_ != nullptr)) {
                            retry = true;
                            retry_count = ++retry_count_;
                            retry_generation = connection_generation_;
                            status_ = WiFiStatus::kConnecting;
                            connect_command_pending_ = true;
                            connect_callback_notified_ = false;
                        } else {
                            last_failure_auth_rejected_ = auth_rejected;
                            auth_rejected_ssid_ = auth_rejected ? target_ssid_ : std::string();
                            callback = !connect_callback_notified_
                                           ? std::move(connect_callback_)
                                           : std::function<void(WiFiStatus)>{};
                            connect_callback_ = nullptr;
                            connect_callback_notified_ = false;

                            WiFiTrialEvaluationInput trial_eval;
                            trial_eval.trial_active = trial_active_;
                            trial_eval.has_backup = trial_has_backup_;
                            trial_eval.requires_cloud_confirmation = trial_requires_cloud_;
                            trial_eval.auth_rejected = auth_rejected;
                            trial_eval.connect_exhausted = !auth_rejected;
                            trial_eval.failed_attempts = trial_prior_attempts_;
                            trial_eval.elapsed_ms =
                                trial_active_ ? (esp_timer_get_time() - trial_started_us_) / 1000 : 0;

                            if (EvaluateWiFiTrial(trial_eval) == WiFiTrialDecision::kRollback) {
                                trigger_trial_rollback = true;
                                rollback_source_generation = connection_generation_;
                                rollback_failed_ssid = target_ssid_;
                                ClearTrialStateLocked();
                                connect_command_pending_ = false;
                            } else {
                                ClearTrialStateLocked();
                                status_ = WiFiStatus::kFailed;
                                // This disconnect event ends the attempt: the station is no longer
                                // associated and the driver posts no further event. Clearing the
                                // target lets the next Connect or scan start at once, instead of
                                // waiting 2 s on a disconnect barrier that can never complete.
                                target_ssid_.clear();
                                connect_command_pending_ = false;
                            }
                        }
                    }
                }

                if (verify_disconnect) {
                    VerifyDisconnect(verify_generation, verify_serial);
                    break;
                }
                if (complete_rollback) {
                    TryCompletePendingRollback(pending_rollback_generation, false);
                    break;
                }
                if (trigger_trial_rollback) {
                    (void)BeginTrialRollback(rollback_source_generation,
                                             rollback_failed_ssid,
                                             false);
                    if (callback) {
                        callback(WiFiStatus::kFailed);
                    }
                    break;
                }
                if (retry) {
                    ESP_LOGI(TAG, "Retrying connection (%d/%d)", retry_count, kMaxRetries);
                    esp_err_t connect_error = ESP_OK;
                    {
                        std::lock_guard<std::mutex> api_lock(api_mutex_);
                        {
                            std::lock_guard<std::mutex> lock(state_mutex_);
                            if (!initialized_ || disconnect_pending_ ||
                                connection_generation_ != retry_generation ||
                                status_ != WiFiStatus::kConnecting ||
                                connect_callback_ == nullptr) {
                                connect_error = ESP_ERR_WIFI_STATE;
                            }
                        }
                        if (connect_error == ESP_OK) {
                            connect_error = esp_wifi_connect();
                        }
                    }
                    {
                        std::lock_guard<std::mutex> lock(state_mutex_);
                        if (connection_generation_ == retry_generation &&
                            connect_command_pending_) {
                            connect_command_pending_ = false;
                            if (connect_error != ESP_OK) {
                                status_ = WiFiStatus::kFailed;
                                callback = std::move(connect_callback_);
                            }
                        }
                    }
                    if (connect_error != ESP_OK) {
                        ESP_LOGW(TAG, "WiFi retry failed: %s",
                                 esp_err_to_name(connect_error));
                    }
                } else if (callback) {
                    ESP_LOGI(TAG, "WiFi disconnected");
                }
                if (callback) {
                    callback(WiFiStatus::kFailed);
                }
                break;
            }

            case WIFI_EVENT_SCAN_DONE:
                ProcessScanDone(static_cast<wifi_event_sta_scan_done_t*>(event_data));
                break;

            default:
                break;
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        auto* event = static_cast<ip_event_got_ip_t*>(event_data);
        if (event == nullptr) {
            return;
        }

        char ip_str[16] = {};
        snprintf(ip_str, sizeof(ip_str), IPSTR, IP2STR(&event->ip_info.ip));
        std::function<void(WiFiStatus)> callback;
        bool promote_trial = false;
        std::string promote_ssid;
        {
            std::lock_guard<std::mutex> api_lock(api_mutex_);
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                if (!initialized_ || disconnect_pending_ || rollback_pending_ ||
                    event->esp_netif != sta_netif_) return;
            }
            wifi_ap_record_t current_ap = {};
            esp_netif_ip_info_t current_ip = {};
            if (event->esp_netif == nullptr ||
                esp_wifi_sta_get_ap_info(&current_ap) != ESP_OK ||
                esp_netif_get_ip_info(event->esp_netif, &current_ip) != ESP_OK ||
                current_ip.ip.addr == 0 || current_ip.ip.addr != event->ip_info.ip.addr) return;
            std::lock_guard<std::mutex> lock(state_mutex_);
            const bool active_status = status_ == WiFiStatus::kConnecting ||
                                       status_ == WiFiStatus::kConnected;
            if (!initialized_ || disconnect_pending_ || rollback_pending_ || !active_status ||
                recovery_phase_ == RecoveryPhase::kBackoff ||
                recovery_phase_ == RecoveryPhase::kStopping ||
                (event->esp_netif != nullptr && event->esp_netif != sta_netif_) ||
                !APMatchesSSID(current_ap, reinterpret_cast<const uint8_t*>(target_ssid_.data()),
                               target_ssid_.size()) ||
                !ShouldAcceptWiFiGotIP(
                    connection_generation_, sta_connected_generation_, true)) {
                return;
            }
            ip_address_ = ip_str;
            status_ = WiFiStatus::kConnected;
            retry_count_ = 0;
            connection_established_ = true;
            recovery_phase_ = RecoveryPhase::kIdle;
            recovery_retry_count_ = 0;
            recovery_due_us_ = 0;
            if (trial_active_) {
                WiFiTrialEvaluationInput eval;
                eval.trial_active = trial_active_;
                eval.has_backup = trial_has_backup_;
                eval.requires_cloud_confirmation = trial_requires_cloud_;
                eval.has_ip = true;
                eval.cloud_confirmed = (cloud_reachable_generation_ == connection_generation_);
                eval.failed_attempts = trial_prior_attempts_;
                eval.elapsed_ms = (esp_timer_get_time() - trial_started_us_) / 1000;
                if (EvaluateWiFiTrial(eval) == WiFiTrialDecision::kPromote) {
                    promote_trial = true;
                    promote_ssid = target_ssid_;
                    ClearTrialStateLocked();
                }
            }
            if (connect_callback_ != nullptr && !connect_callback_notified_) {
                connect_callback_notified_ = true;
                callback = connect_callback_;
            }
        }

        if (promote_trial) {
            WiFiConfig wifi_config_store;
            (void)wifi_config_store.ConfirmTrial(promote_ssid);
        }

        ESP_LOGI(TAG, "Got IP address: %s", ip_str);
        if (callback) {
            callback(WiFiStatus::kConnected);
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_LOST_IP) {
        auto* event = static_cast<ip_event_got_ip_t*>(event_data);
        if (event == nullptr || event->esp_netif == nullptr) return;
        std::lock_guard<std::mutex> api_lock(api_mutex_);
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (!initialized_ || disconnect_pending_ || event->esp_netif != sta_netif_ ||
                sta_connected_generation_ != connection_generation_ ||
                status_ != WiFiStatus::kConnected) return;
        }
        // LOST_IP is queued and carries no generation. A later DHCP renewal
        // or another netif's event must not arm a watchdog against a live link.
        esp_netif_ip_info_t current_ip = {};
        if (esp_netif_get_ip_info(event->esp_netif, &current_ip) != ESP_OK ||
            current_ip.ip.addr != 0) return;
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (initialized_ && !disconnect_pending_ &&
            event->esp_netif == sta_netif_ &&
            sta_connected_generation_ == connection_generation_ &&
            status_ == WiFiStatus::kConnected) {
            ip_address_.clear();
            status_ = WiFiStatus::kConnecting;
            // DHCP loss can occur without a DISCONNECTED event. Allow renewal,
            // then use the same bounded stop barrier if it never arrives.
            recovery_phase_ = RecoveryPhase::kConnecting;
            recovery_due_us_ = esp_timer_get_time() + kRecoveryAttemptTimeoutUs;
        }
    }
}

// 工厂函数
WiFiAdapter* CreateWiFiAdapter() {
    return new ESP32WiFiAdapter();
}
