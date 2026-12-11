#pragma once

#include "phone_os/ota_staging_backend.h"
#include "rodak_ota_state.h"

#include <cstdint>
#include <functional>
#include <string>

namespace rodakos {

struct DeviceCloudConfig;
class FileService;

// SD-card + Recovery factory-partition OTA staging backend.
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

}  // namespace rodakos
