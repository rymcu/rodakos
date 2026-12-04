#include "test_framework.h"
#include "ota_report_host.h"

#include "phone_os/device_cloud_config.h"
#include "phone_os/ota_update_service.h"
#include "rodak_ota_state.h"

#include <string>
#include <vector>

namespace {

rodakos::OtaUpdateRecord MakeConfirmedRecord(const std::string& task_no) {
    rodakos::OtaUpdateRecord record;
    record.phase = rodakos::OtaUpdatePhase::kConfirmed;
    record.task_no = task_no;
    record.target_version = "2.0.0";
    record.pending_size = 128;
    record.pending_sha256 = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    record.installed_size = 128;
    record.installed_sha256 = record.pending_sha256;
    record.detail = "ok";
    return record;
}

}  // namespace

RODAK_TEST("OTA boot confirmation transitions kReadyToBoot to kConfirmed and is idempotent") {
    ota_report_host::Reset();
    rodakos::DeviceCloudConfigService cloud;
    rodakos::OtaUpdateService service(cloud, nullptr);

    rodakos::OtaUpdateRecord record = MakeConfirmedRecord("task-boot-1");
    record.phase = rodakos::OtaUpdatePhase::kReadyToBoot;
    RODAK_CHECK(rodakos::SaveOtaUpdateRecord(record));

    RODAK_CHECK(service.ConfirmRunningImage());
    RODAK_CHECK(service.ConfirmRunningImage());

    rodakos::OtaUpdateRecord loaded;
    RODAK_CHECK_EQ(rodakos::LoadOtaUpdateRecordStatus(loaded), rodakos::OtaUpdateLoadResult::kValid);
    RODAK_CHECK_EQ(loaded.phase, rodakos::OtaUpdatePhase::kConfirmed);
    RODAK_CHECK_EQ(ota_report_host::GetSnapshot().mark_valid_count, 1);
}

RODAK_TEST("OTA report deduplicates HTTP ACK when kReportAcknowledged commit fails once") {
    ota_report_host::Reset();
    rodakos::DeviceCloudConfigService cloud;
    rodakos::OtaUpdateService service(cloud, nullptr);

    std::vector<std::string> published;
    service.SetProgressPublisher([&](const std::string& payload, bool) {
        published.push_back(payload);
        return true;
    });

    // Save a kFailed record so ReportPendingResult does not call SaveRecord for backup metadata first;
    // the very first SaveRecord is kReportAcknowledged after HTTP 200.
    rodakos::OtaUpdateRecord failed = MakeConfirmedRecord("task-dedup-1");
    failed.phase = rodakos::OtaUpdatePhase::kFailed;
    failed.error_code = "STAGE_FAIL";
    RODAK_CHECK(rodakos::SaveOtaUpdateRecord(failed));

    ota_report_host::EnqueueHttpResponse({200, R"({"code":200})", ESP_OK});
    // Fail kReportAcknowledged commit once; the retry must skip HTTP POST and clear the journal.
    ota_report_host::SetNvsCommitErrorOnce(true);

    service.OnNetworkReady();
    RODAK_CHECK(ota_report_host::WaitForNoActiveTasks());
    ota_report_host::DrainAllTasks();

    rodakos::OtaUpdateRecord after;
    RODAK_CHECK_EQ(rodakos::LoadOtaUpdateRecordStatus(after), rodakos::OtaUpdateLoadResult::kEmpty);
    RODAK_CHECK_EQ(ota_report_host::GetSnapshot().http_post_count, 1);
    RODAK_CHECK_EQ(published.size(), 1U);
}

RODAK_TEST("OTA report treats terminal 400 rejection as finished and clears local journal") {
    ota_report_host::Reset();
    rodakos::DeviceCloudConfigService cloud;
    rodakos::OtaUpdateService service(cloud, nullptr);

    std::vector<std::string> published;
    service.SetProgressPublisher([&](const std::string& payload, bool) {
        published.push_back(payload);
        return true;
    });

    RODAK_CHECK(rodakos::SaveOtaUpdateRecord(MakeConfirmedRecord("task-term-400")));
    ota_report_host::EnqueueHttpResponse({400, R"({"code":400})", ESP_OK});

    service.OnNetworkReady();
    RODAK_CHECK(ota_report_host::WaitForNoActiveTasks());
    ota_report_host::DrainAllTasks();

    rodakos::OtaUpdateRecord after;
    RODAK_CHECK_EQ(rodakos::LoadOtaUpdateRecordStatus(after), rodakos::OtaUpdateLoadResult::kEmpty);
    RODAK_CHECK_EQ(ota_report_host::GetSnapshot().http_post_count, 1);
    RODAK_CHECK_FALSE(published.empty());
    RODAK_CHECK(published.front().find("result_rejected") != std::string::npos);
}

RODAK_TEST("OTA staged handoff runs inline on ota_state_retry without nesting a second worker") {
    ota_report_host::Reset();
    rodakos::DeviceCloudConfigService cloud;
    rodakos::OtaUpdateService service(cloud, nullptr);

    // Persisted kPending simulates a journal write that succeeded before reporting failure.
    rodakos::OtaUpdateRecord record = MakeConfirmedRecord("task-pending-1");
    record.phase = rodakos::OtaUpdatePhase::kPending;
    RODAK_CHECK(rodakos::SaveOtaUpdateRecord(record));

    // Simulate initial ota_staged_ack creation failure -> falls back to static retry timer.
    ota_report_host::SetFailNextTaskCreate(true);
    service.OnNetworkReady();
    auto snap1 = ota_report_host::GetSnapshot();
    RODAK_CHECK(snap1.timer_armed);
    RODAK_CHECK_EQ(snap1.tasks_created.size(), 0U);

    // Firing timer spawns ota_state_retry which runs CompleteStagedHandoff inline -> selects Recovery.
    RODAK_CHECK(ota_report_host::FireRetryTimer());
    RODAK_CHECK(ota_report_host::WaitForNoActiveTasks());
    ota_report_host::DrainAllTasks();

    auto snap2 = ota_report_host::GetSnapshot();
    RODAK_CHECK_EQ(snap2.tasks_created.size(), 1U);
    RODAK_CHECK_EQ(snap2.tasks_created[0], std::string("ota_state_retry"));
    RODAK_CHECK_EQ(snap2.selected_boot_subtype, ESP_PARTITION_SUBTYPE_APP_FACTORY);
    RODAK_CHECK_EQ(snap2.restart_count, 1);
}

RODAK_TEST("OTA report cleans up kReportAcknowledged journal on network ready after power loss") {
    ota_report_host::Reset();
    rodakos::DeviceCloudConfigService cloud;
    rodakos::OtaUpdateService service(cloud, nullptr);

    rodakos::OtaUpdateRecord record = MakeConfirmedRecord("task-powerloss-ack");
    record.phase = rodakos::OtaUpdatePhase::kReportAcknowledged;
    RODAK_CHECK(rodakos::SaveOtaUpdateRecord(record));

    service.OnNetworkReady();
    rodakos::OtaUpdateRecord after;
    RODAK_CHECK_EQ(rodakos::LoadOtaUpdateRecordStatus(after), rodakos::OtaUpdateLoadResult::kEmpty);
    RODAK_CHECK_EQ(ota_report_host::GetSnapshot().http_post_count, 0);
}
