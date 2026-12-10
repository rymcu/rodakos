#pragma once

#include "phone_os/internal_work_slot.h"
#include "phone_os/ota_direct_ab.h"
#include "phone_os/ota_staging_backend.h"
#include "phone_os/task-retirement.h"
#include "rodak_ota_state.h"

#include <atomic>
#include <functional>
#include <mutex>
#include <string>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/timers.h>

namespace rodakos {

class DeviceCloudConfigService;
struct DeviceCloudConfig;
class FileService;

// SD-card + Recovery factory-partition OTA staging backend (relocates to rodakos_storage in Phase 2).
class SdRecoveryOtaStagingBackend final : public OtaStagingBackend {
public:
    explicit SdRecoveryOtaStagingBackend(FileService* file_service = nullptr)
        : file_service_(file_service) {}

    void RunWithDownloadLock(const std::function<void()>& download_fn) override;
    void StageAndApply(const std::string& notification_payload, OtaCoreHost& host) override;
    OtaBootConfirmOutcome ConfirmRunningImage(OtaCoreHost& host) override;
    OtaNetworkReadyAction InspectPendingNetworkWork(OtaCoreHost& host,
                                                    const char*& retry_reason) override;
    bool CompleteStagedHandoff(OtaCoreHost& host) override;
    bool ReportPendingResult(OtaCoreHost& host) override;

private:
    OtaUpdateLoadResult LoadRecord(OtaCoreHost& host, OtaUpdateRecord& record);
    bool SaveRecord(OtaCoreHost& host, const OtaUpdateRecord& record);
    void FaultPoint(OtaCoreHost& host, const char* phase);
    bool SelectRecoveryPartition(OtaCoreHost& host);
    bool SelectRecoveryAndRestart(OtaCoreHost& host, const std::string& task_no);
    bool ClearCompletedRecord(OtaCoreHost& host, OtaUpdateRecord& record);
    bool DownloadToSd(OtaCoreHost& host, const OtaManifest& manifest,
                      const DeviceCloudConfig& cloud);
    bool BackupRunningImage(OtaCoreHost& host, OtaUpdateRecord& record);
    bool PromotePendingImage(OtaCoreHost& host, OtaUpdateRecord& record);
    bool VerifySdImage(const char* relative_path, uint64_t expected_size,
                       const std::string& expected_sha256) const;
    bool VerifyPendingSignature(const OtaUpdateRecord& record) const;
    bool WritePendingSignature(const OtaManifest& manifest);
    void FailStaging(OtaCoreHost& host, const std::string& task_no, const std::string& error_code,
                     const std::string& detail);
    std::string SdPath(const char* relative_path) const;

    FileService* file_service_ = nullptr;
};

class OtaUpdateService : private OtaCoreHost {
public:
    using ProgressPublisher =
        std::function<bool(const std::string& payload, bool wait_for_ack)>;

    OtaUpdateService(DeviceCloudConfigService& config_service, OtaStagingBackend& staging_backend);
    OtaUpdateService(DeviceCloudConfigService& config_service, FileService* file_service);

    void SetStagingBackend(OtaStagingBackend* staging_backend);
    OtaStagingBackend& active_backend() { return *staging_backend_; }

    void SetProgressPublisher(ProgressPublisher publisher);
    bool HandleNotification(const std::string& payload);
    bool ConfirmRunningImage();
    void OnNetworkReady();
    bool IsBusy() const { return busy_.load(); }
    // The permanent internal-stack task (app_main) that runs the flash, NVS and deep TLS steps
    // other OTA tasks hand over. Bind it before MQTT or the UI can reach this service: until
    // then those steps fail instead of running on a PSRAM or 6 KiB stack.
    void SetInternalWorkTask(TaskHandle_t task) { internal_work_.Bind(task); }
    // Call only on the bound task. Returns whether it ran a hand-over.
    bool PumpInternalStackWork() { return internal_work_.Pump(); }

private:
    struct UpgradeCheck {
        bool upgrade_available = false;
        std::string task_no;
        std::string from_version;
        std::string to_version;
    };

    static void DownloadTask(void* arg);
    static void InternalDownloadTask(void* arg);
    void RefreshCloudConfig();
    static void StagedHandoffTask(void* arg);
    static void ReportTask(void* arg);
    static void RetryTask(void* arg);
    // on_worker_task: the caller is the state-retry worker, so staged work runs on its stack.
    void OnNetworkReady(bool on_worker_task);
    static void ReportRetryTimerCallback(TimerHandle_t timer);
    OtaBootConfirmOutcome ConfirmRunningImageImpl();
    bool ScheduleStateRetryAfter(int delay_ms, const char* reason);
    void RunSingleReportAttempt();
    void RunDownload(const std::string& notification_payload);
    bool RequestUpgradeCheckImpl(const DeviceCloudConfig& cloud, UpgradeCheck& check);

    // OtaCoreHost implementation.
    DeviceCloudConfigService& CloudConfig() override { return config_service_; }
    InternalWorkSlot& InternalWork() override { return internal_work_; }
    // OTA HTTP sends the AIoT access token as its bearer. Rodak issues it for a short time
    // (10 minutes by default), and a backup plus download can take longer, so each request
    // first renews a token that is close to expiry. A renewal runs a TLS bootstrap and writes
    // NVS, so it always runs on the bound task, never on the 6 KiB ota_report stack.
    bool PrepareHttpCredentials(DeviceCloudConfig& cloud) override;
    bool RequestUpgradeCheck(const DeviceCloudConfig& cloud, bool& upgrade_available,
                             std::string& task_no, std::string& from_version,
                             std::string& to_version) override;
    bool RequestTicket(const DeviceCloudConfig& cloud, const std::string& task_no,
                       std::string& ticket_id) override;
    bool RequestManifest(const DeviceCloudConfig& cloud, const std::string& task_no,
                         const std::string& ticket_id, OtaManifest& manifest) override;
    bool PublishProgress(const std::string& task_no, int progress_percent,
                         const std::string& step_code, const std::string& detail = {},
                         bool wait_for_ack = false) override;
    OtaReportHttpOutcome ReportResultHttp(const OtaUpdateRecord& record, bool success) override;
    void ReportResultUntilSuccess(const OtaUpdateRecord& record, bool success) override;
    bool IsTaskResultAcknowledged(const std::string& task_no) override;
    void MarkTaskResultAcknowledged(const std::string& task_no) override;
    void ClearTaskResultAcknowledged() override;
    void StopRetryTimer() override;
    void ScheduleStateRetry(const char* reason) override;
    void NotifyNetworkReady() override { OnNetworkReady(); }
    bool IsDownloadBusy() const override { return busy_.load(); }

    DeviceCloudConfigService& config_service_;
    SdRecoveryOtaStagingBackend default_sd_backend_;
    DirectAbOtaStagingBackend default_direct_ab_backend_;
    OtaStagingBackend* staging_backend_ = nullptr;
    ProgressPublisher progress_publisher_;
    std::mutex progress_publisher_mutex_;
    std::atomic<bool> busy_{false};
    TaskRetirementOwner download_retirement_owner_;
    TaskRetirementTicket download_retirement_;
    std::string download_payload_;
    InternalWorkSlot internal_work_;
    std::atomic<bool> staged_handoff_running_{false};
    std::atomic<bool> reporting_{false};
    std::atomic<bool> local_health_confirmed_{false};
    std::atomic<bool> local_boot_confirmed_{false};
    std::atomic<bool> confirming_{false};
    std::atomic<bool> retry_worker_running_{false};
    StaticTimer_t report_retry_timer_storage_ = {};
    TimerHandle_t report_retry_timer_ = nullptr;
    std::mutex report_mutex_;
    std::string acknowledged_task_no_;
    int report_backoff_ms_ = 2000;
};

}  // namespace rodakos
