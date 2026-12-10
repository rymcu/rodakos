#pragma once

#include "phone_os/board_identity.h"
#include "phone_os/internal_work_slot.h"
#include "phone_os/ota_staging_backend.h"
#include "rodak_ota_state.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace rodakos {

class DeviceCloudConfigService;
struct DeviceCloudConfig;

inline constexpr const char* kDirectAbOtaNvsNamespace = "ota_ab";
inline constexpr size_t kDirectAbOtaChunkBytes = 4096;

enum class DirectAbOtaPhase : uint8_t {
    kIdle = 0,
    kBootingNew = 1,
    kConfirmed = 2,
    kRollbackFailed = 3,
    kFailed = 4,
    kReportAcknowledged = 5,
};

const char* DirectAbOtaPhaseName(DirectAbOtaPhase phase);

struct DirectAbOtaRecord {
    DirectAbOtaPhase phase = DirectAbOtaPhase::kIdle;
    std::string task_no;
    std::string target_version;
    int32_t target_subtype = -1;
    uint32_t target_address = 0;
    std::string detail;
    std::string error_code;
};

OtaUpdateLoadResult LoadDirectAbOtaRecordStatus(DirectAbOtaRecord& record);
bool SaveDirectAbOtaRecord(const DirectAbOtaRecord& record);
bool ClearDirectAbOtaRecord();

bool VerifyDirectAbOtaSignature(const OtaUpdateRecord& signed_record,
                                const std::string& signature_hex,
                                const BoardIdentity& identity,
                                bool allow_default_slot_fallback = true);

using DirectAbBootConfirmOutcome = OtaBootConfirmOutcome;
using DirectAbOtaManifest = OtaManifest;

struct DirectAbOtaContext {
    DeviceCloudConfigService& config_service;
    InternalWorkSlot& internal_work;
    std::function<bool(DeviceCloudConfig&)> prepare_credentials;
    std::function<bool(const DeviceCloudConfig&, const std::string&, std::string&)> request_ticket;
    std::function<bool(const DeviceCloudConfig&, const std::string&, const std::string&,
                       DirectAbOtaManifest&)>
        request_manifest;
    std::function<bool(const std::string& task_no, int progress_percent,
                       const std::string& step_code, const std::string& detail,
                       bool wait_for_ack)>
        publish_progress;
    std::function<void(const OtaUpdateRecord& record, bool success)>
        report_unpersisted_until_success;
    std::function<void()> on_network_ready;
    std::function<void()> stop_retry_timer;
    bool allow_default_slot_signature = true;
};

class DirectAbFlashOtaBackend {
public:
    static void RunDownloadAndFlash(const std::string& notification_payload,
                                    DirectAbOtaContext& context);
    static DirectAbBootConfirmOutcome ConfirmRunningImage(InternalWorkSlot& internal_work);
    static void FailTask(const std::string& task_no, const std::string& target_version,
                         const std::string& error_code, const std::string& detail,
                         DirectAbOtaContext& context);
};

class DirectAbOtaStagingBackend final : public OtaStagingBackend {
public:
    explicit DirectAbOtaStagingBackend(bool allow_default_slot_signature = true)
        : allow_default_slot_signature_(allow_default_slot_signature) {}

    void StageAndApply(const std::string& notification_payload, OtaCoreHost& host) override;
    OtaBootConfirmOutcome ConfirmRunningImage(OtaCoreHost& host) override;
    OtaNetworkReadyAction InspectPendingNetworkWork(OtaCoreHost& host,
                                                    const char*& retry_reason) override;
    bool ReportPendingResult(OtaCoreHost& host) override;

private:
    bool allow_default_slot_signature_ = true;
};

}  // namespace rodakos
