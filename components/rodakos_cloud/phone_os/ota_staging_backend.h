#pragma once

#include "phone_os/internal_work_slot.h"
#include "rodak_ota_state.h"

#include <cstdint>
#include <functional>
#include <string>

namespace rodakos {

class DeviceCloudConfigService;
struct DeviceCloudConfig;

struct OtaManifest {
    std::string task_no;
    std::string version;
    std::string url;
    std::string checksum_type;
    std::string checksum_value;
    std::string signature_type;
    std::string signature_value;
    uint32_t manifest_version = 0;
    uint64_t file_size = 0;
};

enum class OtaBootConfirmOutcome {
    kSuccess,
    kRetryableFailure,
    kTerminalFailure,
};

enum class OtaNetworkReadyAction {
    kIdle,
    kNeedsReport,
    kNeedsStagedHandoff,
    kRetryLater,
};

enum class OtaReportHttpOutcome {
    kSuccess,
    kRetryableFailure,
    kTerminalFailure,
};

// Core cloud/HTTP/retry facilities exposed by OtaUpdateService to the active OtaStagingBackend.
class OtaCoreHost {
public:
    virtual ~OtaCoreHost() = default;
    virtual DeviceCloudConfigService& CloudConfig() = 0;
    virtual InternalWorkSlot& InternalWork() = 0;
    virtual bool PrepareHttpCredentials(DeviceCloudConfig& cloud) = 0;
    virtual bool RequestUpgradeCheck(const DeviceCloudConfig& cloud, bool& upgrade_available,
                                     std::string& task_no, std::string& from_version,
                                     std::string& to_version) = 0;
    virtual bool RequestTicket(const DeviceCloudConfig& cloud, const std::string& task_no,
                               std::string& ticket_id) = 0;
    virtual bool RequestManifest(const DeviceCloudConfig& cloud, const std::string& task_no,
                                 const std::string& ticket_id, OtaManifest& manifest) = 0;
    virtual bool PublishProgress(const std::string& task_no, int progress_percent,
                                 const std::string& step_code, const std::string& detail = {},
                                 bool wait_for_ack = false) = 0;
    virtual OtaReportHttpOutcome ReportResultHttp(const OtaUpdateRecord& record, bool success) = 0;
    virtual void ReportResultUntilSuccess(const OtaUpdateRecord& record, bool success) = 0;
    virtual bool IsTaskResultAcknowledged(const std::string& task_no) = 0;
    virtual void MarkTaskResultAcknowledged(const std::string& task_no) = 0;
    virtual void ClearTaskResultAcknowledged() = 0;
    virtual void StopRetryTimer() = 0;
    virtual void ScheduleStateRetry(const char* reason) = 0;
    virtual void NotifyNetworkReady() = 0;
    virtual bool IsDownloadBusy() const = 0;
};

// Pluggable OTA staging, boot confirmation, and persisted-outcome reporting strategy.
class OtaStagingBackend {
public:
    virtual ~OtaStagingBackend() = default;
    virtual void RunWithDownloadLock(const std::function<void()>& download_fn) { download_fn(); }
    virtual void StageAndApply(const std::string& notification_payload, OtaCoreHost& host) = 0;
    virtual OtaBootConfirmOutcome ConfirmRunningImage(OtaCoreHost& host) = 0;
    virtual OtaNetworkReadyAction InspectPendingNetworkWork(OtaCoreHost& host,
                                                            const char*& retry_reason) = 0;
    virtual bool CompleteStagedHandoff(OtaCoreHost& host) {
        (void)host;
        return true;
    }
    virtual bool ReportPendingResult(OtaCoreHost& host) = 0;
};

}  // namespace rodakos
