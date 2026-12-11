#include "test_framework.h"
#include "ota_report_host.h"

#include "phone_os/device_cloud_config.h"
#include "phone_os/ota_sd_recovery.h"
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

// Stops the pump before the service it borrows goes out of scope.
struct AppMainPumpGuard {
    explicit AppMainPumpGuard(rodakos::OtaUpdateService& service) {
        ota_report_host::StartAppMainPump(service);
    }
    ~AppMainPumpGuard() { ota_report_host::StopAppMainPump(); }
};

}  // namespace

RODAK_TEST("OTA boot confirmation transitions kReadyToBoot to kConfirmed and is idempotent") {
    ota_report_host::Reset();
    rodakos::DeviceCloudConfigService cloud;
    rodakos::SdRecoveryOtaStagingBackend sd_backend(nullptr);
    rodakos::OtaUpdateService service(cloud, sd_backend);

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
    rodakos::SdRecoveryOtaStagingBackend sd_backend(nullptr);
    rodakos::OtaUpdateService service(cloud, sd_backend);
    // Credential preparation can renew over TLS and write NVS, so it needs the app_main task.
    AppMainPumpGuard pump(service);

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

    // First attempt exited after arming the backoff timer; no 6 KiB task sleeps in backoff.
    auto mid = ota_report_host::GetSnapshot();
    RODAK_CHECK(mid.timer_armed);
    RODAK_CHECK_EQ(mid.timer_period_ms, 2000U);
    RODAK_CHECK_EQ(mid.active_internal_tasks, 0);
    RODAK_CHECK_EQ(mid.http_post_count, 1);

    // Second attempt runs inline on ota_state_retry, skips duplicate HTTP POST, and clears journal.
    RODAK_CHECK(ota_report_host::FireRetryTimer());
    RODAK_CHECK(ota_report_host::WaitForNoActiveTasks());
    ota_report_host::DrainAllTasks();

    rodakos::OtaUpdateRecord after;
    RODAK_CHECK_EQ(rodakos::LoadOtaUpdateRecordStatus(after), rodakos::OtaUpdateLoadResult::kEmpty);
    auto done = ota_report_host::GetSnapshot();
    RODAK_CHECK_EQ(done.http_post_count, 1);
    RODAK_CHECK_EQ(published.size(), 1U);
    RODAK_CHECK_FALSE(done.timer_armed);
}

RODAK_TEST("OTA report treats terminal 400 rejection as finished and clears local journal") {
    ota_report_host::Reset();
    rodakos::DeviceCloudConfigService cloud;
    rodakos::SdRecoveryOtaStagingBackend sd_backend(nullptr);
    rodakos::OtaUpdateService service(cloud, sd_backend);
    // Credential preparation can renew over TLS and write NVS, so it needs the app_main task.
    AppMainPumpGuard pump(service);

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
    rodakos::SdRecoveryOtaStagingBackend sd_backend(nullptr);
    rodakos::OtaUpdateService service(cloud, sd_backend);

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
    rodakos::SdRecoveryOtaStagingBackend sd_backend(nullptr);
    rodakos::OtaUpdateService service(cloud, sd_backend);

    rodakos::OtaUpdateRecord record = MakeConfirmedRecord("task-powerloss-ack");
    record.phase = rodakos::OtaUpdatePhase::kReportAcknowledged;
    RODAK_CHECK(rodakos::SaveOtaUpdateRecord(record));

    service.OnNetworkReady();
    rodakos::OtaUpdateRecord after;
    RODAK_CHECK_EQ(rodakos::LoadOtaUpdateRecordStatus(after), rodakos::OtaUpdateLoadResult::kEmpty);
    RODAK_CHECK_EQ(ota_report_host::GetSnapshot().http_post_count, 0);
}

RODAK_TEST("OTA report releases 6 KiB internal stack between exponential timer-driven backoff retries") {
    ota_report_host::Reset();
    rodakos::DeviceCloudConfigService cloud;
    rodakos::SdRecoveryOtaStagingBackend sd_backend(nullptr);
    rodakos::OtaUpdateService service(cloud, sd_backend);
    // Credential preparation can renew over TLS and write NVS, so it needs the app_main task.
    AppMainPumpGuard pump(service);

    RODAK_CHECK(rodakos::SaveOtaUpdateRecord(MakeConfirmedRecord("task-backoff-1")));
    for (int i = 0; i < 6; ++i) {
        ota_report_host::EnqueueHttpResponse({503, R"({"code":503})", ESP_OK});
    }
    ota_report_host::EnqueueHttpResponse({200, R"({"code":200})", ESP_OK});

    // Attempt 1 on ota_report -> fails 503, exits immediately, arms 2000ms timer.
    service.OnNetworkReady();
    RODAK_CHECK(ota_report_host::WaitForNoActiveTasks());
    ota_report_host::DrainAllTasks();

    const std::vector<uint32_t> expected_periods = {2000, 4000, 8000, 16000, 30000, 30000};
    for (size_t i = 0; i < expected_periods.size(); ++i) {
        auto snap = ota_report_host::GetSnapshot();
        RODAK_CHECK_EQ(snap.active_internal_tasks, 0);
        RODAK_CHECK(snap.timer_armed);
        RODAK_CHECK_EQ(snap.timer_period_ms, expected_periods[i]);
        RODAK_CHECK(ota_report_host::FireRetryTimer());
        RODAK_CHECK(ota_report_host::WaitForNoActiveTasks());
        ota_report_host::DrainAllTasks();
    }

    auto final_snap = ota_report_host::GetSnapshot();
    RODAK_CHECK_FALSE(final_snap.timer_armed);
    RODAK_CHECK_EQ(final_snap.http_post_count, 7);
    RODAK_CHECK_EQ(final_snap.timer_periods_ms.size(), expected_periods.size());
    for (size_t i = 0; i < expected_periods.size(); ++i) {
        RODAK_CHECK_EQ(final_snap.timer_periods_ms[i], expected_periods[i]);
    }
    // Neither ota_report nor ota_state_retry ever slept with vTaskDelay, and retries never nested ota_report.
    RODAK_CHECK_EQ(final_snap.delay_calls_by_task["ota_report"], 0);
    RODAK_CHECK_EQ(final_snap.delay_calls_by_task["ota_state_retry"], 0);
    RODAK_CHECK_EQ(final_snap.tasks_created.size(), 7U);
    RODAK_CHECK_EQ(final_snap.tasks_created[0], std::string("ota_report"));
    for (size_t i = 1; i < final_snap.tasks_created.size(); ++i) {
        RODAK_CHECK_EQ(final_snap.tasks_created[i], std::string("ota_state_retry"));
    }

    // Backoff resets to 2000ms after completion.
    RODAK_CHECK(rodakos::SaveOtaUpdateRecord(MakeConfirmedRecord("task-backoff-2")));
    ota_report_host::EnqueueHttpResponse({503, R"({"code":503})", ESP_OK});
    service.OnNetworkReady();
    RODAK_CHECK(ota_report_host::WaitForNoActiveTasks());
    ota_report_host::DrainAllTasks();
    auto reset_snap = ota_report_host::GetSnapshot();
    RODAK_CHECK(reset_snap.timer_armed);
    RODAK_CHECK_EQ(reset_snap.timer_period_ms, 2000U);
}

RODAK_TEST("OTA report routes RefreshCloudConfig to registered app_main internal stack on HTTP 401") {
    ota_report_host::Reset();
    rodakos::DeviceCloudConfigService cloud;
    rodakos::SdRecoveryOtaStagingBackend sd_backend(nullptr);
    rodakos::OtaUpdateService service(cloud, sd_backend);
    TaskHandle_t app_main_handle = ota_report_host::StartAppMainPump(service);

    RODAK_CHECK(rodakos::SaveOtaUpdateRecord(MakeConfirmedRecord("task-401-refresh")));
    ota_report_host::EnqueueHttpResponse({401, R"({"code":401})", ESP_OK});
    ota_report_host::EnqueueHttpResponse({200, R"({"code":200})", ESP_OK});

    service.OnNetworkReady();
    RODAK_CHECK(ota_report_host::WaitForNoActiveTasks());
    ota_report_host::DrainAllTasks();

    auto after_401 = ota_report_host::GetSnapshot();
    RODAK_CHECK_EQ(after_401.cloud_refresh_count, 1);
    RODAK_CHECK_EQ(after_401.cloud_refresh_tasks.size(), 1U);
    RODAK_CHECK_EQ(after_401.cloud_refresh_tasks[0], app_main_handle);
    RODAK_CHECK(after_401.timer_armed);
    RODAK_CHECK_EQ(after_401.timer_period_ms, 2000U);

    RODAK_CHECK(ota_report_host::FireRetryTimer());
    RODAK_CHECK(ota_report_host::WaitForNoActiveTasks());
    ota_report_host::DrainAllTasks();
    ota_report_host::StopAppMainPump();

    rodakos::OtaUpdateRecord loaded;
    RODAK_CHECK_EQ(rodakos::LoadOtaUpdateRecordStatus(loaded), rodakos::OtaUpdateLoadResult::kEmpty);
}

RODAK_TEST("OTA report prepares HTTP credentials only on the bound app_main task") {
    ota_report_host::Reset();
    rodakos::DeviceCloudConfigService cloud;
    rodakos::SdRecoveryOtaStagingBackend sd_backend(nullptr);
    rodakos::OtaUpdateService service(cloud, sd_backend);
    TaskHandle_t app_main_handle = ota_report_host::StartAppMainPump(service);

    RODAK_CHECK(rodakos::SaveOtaUpdateRecord(MakeConfirmedRecord("task-prepare-target")));
    ota_report_host::EnqueueHttpResponse({200, R"({"code":200})", ESP_OK});

    // ota_report has a 6 KiB internal stack, so an internal-stack check alone would run the
    // renewal there. It must go to app_main all the same.
    service.OnNetworkReady();
    RODAK_CHECK(ota_report_host::WaitForNoActiveTasks());
    ota_report_host::DrainAllTasks();
    ota_report_host::StopAppMainPump();

    auto snap = ota_report_host::GetSnapshot();
    RODAK_CHECK_EQ(snap.tasks_created.size(), 1U);
    RODAK_CHECK_EQ(snap.tasks_created[0], std::string("ota_report"));
    RODAK_CHECK_EQ(snap.credential_prepare_tasks.size(), 1U);
    RODAK_CHECK_EQ(snap.credential_prepare_tasks[0], app_main_handle);
    RODAK_CHECK_EQ(snap.http_post_count, 1);
    rodakos::OtaUpdateRecord loaded;
    RODAK_CHECK_EQ(rodakos::LoadOtaUpdateRecordStatus(loaded), rodakos::OtaUpdateLoadResult::kEmpty);
}

RODAK_TEST("OTA report without a bound task fails retryably instead of renewing on ota_report") {
    ota_report_host::Reset();
    rodakos::DeviceCloudConfigService cloud;
    rodakos::SdRecoveryOtaStagingBackend sd_backend(nullptr);
    rodakos::OtaUpdateService service(cloud, sd_backend);

    RODAK_CHECK(rodakos::SaveOtaUpdateRecord(MakeConfirmedRecord("task-unbound")));
    ota_report_host::EnqueueHttpResponse({200, R"({"code":200})", ESP_OK});

    service.OnNetworkReady();
    RODAK_CHECK(ota_report_host::WaitForNoActiveTasks());
    ota_report_host::DrainAllTasks();

    auto snap = ota_report_host::GetSnapshot();
    RODAK_CHECK(snap.credential_prepare_tasks.empty());
    RODAK_CHECK(snap.cloud_refresh_tasks.empty());
    RODAK_CHECK_EQ(snap.http_post_count, 0);
    RODAK_CHECK(snap.timer_armed);
    RODAK_CHECK_EQ(snap.timer_period_ms, 2000U);
    rodakos::OtaUpdateRecord loaded;
    RODAK_CHECK_EQ(rodakos::LoadOtaUpdateRecordStatus(loaded), rodakos::OtaUpdateLoadResult::kValid);
    RODAK_CHECK_EQ(loaded.phase, rodakos::OtaUpdatePhase::kConfirmed);
}

RODAK_TEST("OTA update service delegates staging, boot confirm, and reporting through injected OtaStagingBackend") {
    struct FakeStagingBackend final : rodakos::OtaStagingBackend {
        int lock_calls = 0;
        int stage_calls = 0;
        int confirm_calls = 0;
        int inspect_calls = 0;
        int report_calls = 0;
        std::string last_payload;
        rodakos::OtaNetworkReadyAction next_action = rodakos::OtaNetworkReadyAction::kNeedsReport;

        void RunWithDownloadLock(const std::function<void()>& download_fn) override {
            ++lock_calls;
            download_fn();
        }
        void StageAndApply(const std::string& notification_payload,
                           rodakos::OtaCoreHost& host) override {
            ++stage_calls;
            last_payload = notification_payload;
            (void)host.PublishProgress("task-custom-backend", 42, "custom_staged", "ok", false);
        }
        rodakos::OtaBootConfirmOutcome ConfirmRunningImage(rodakos::OtaCoreHost&) override {
            ++confirm_calls;
            return rodakos::OtaBootConfirmOutcome::kSuccess;
        }
        rodakos::OtaNetworkReadyAction InspectPendingNetworkWork(rodakos::OtaCoreHost&,
                                                                 const char*& retry_reason) override {
            ++inspect_calls;
            retry_reason = "custom_retry";
            return next_action;
        }
        bool ReportPendingResult(rodakos::OtaCoreHost& host) override {
            ++report_calls;
            rodakos::OtaUpdateRecord rec = MakeConfirmedRecord("task-custom-report");
            const auto outcome = host.ReportResultHttp(rec, true);
            if (outcome == rodakos::OtaReportHttpOutcome::kSuccess) {
                next_action = rodakos::OtaNetworkReadyAction::kIdle;
                return true;
            }
            return false;
        }
    };

    ota_report_host::Reset();
    rodakos::DeviceCloudConfigService cloud;
    FakeStagingBackend custom_backend;
    rodakos::OtaUpdateService service(cloud, custom_backend);
    AppMainPumpGuard pump(service);

    std::vector<std::string> published;
    service.SetProgressPublisher([&](const std::string& payload, bool) {
        published.push_back(payload);
        return true;
    });

    RODAK_CHECK_EQ(&service.active_backend(), static_cast<rodakos::OtaStagingBackend*>(&custom_backend));
    RODAK_CHECK(service.ConfirmRunningImage());
    RODAK_CHECK(service.ConfirmRunningImage());
    RODAK_CHECK_EQ(custom_backend.confirm_calls, 1);

    RODAK_CHECK(service.HandleNotification(R"({"taskNo":"task-custom-backend"})"));
    RODAK_CHECK(ota_report_host::WaitForNoActiveTasks());
    ota_report_host::DrainAllTasks();
    RODAK_CHECK_EQ(custom_backend.lock_calls, 1);
    RODAK_CHECK_EQ(custom_backend.stage_calls, 1);
    RODAK_CHECK_EQ(custom_backend.last_payload, std::string(R"({"taskNo":"task-custom-backend"})"));
    RODAK_CHECK_EQ(published.size(), 1U);
    RODAK_CHECK(published[0].find("custom_staged") != std::string::npos);

    ota_report_host::EnqueueHttpResponse({200, R"({"code":200})", ESP_OK});
    service.OnNetworkReady();
    RODAK_CHECK(ota_report_host::WaitForNoActiveTasks());
    ota_report_host::DrainAllTasks();
    RODAK_CHECK_EQ(custom_backend.inspect_calls, 1);
    RODAK_CHECK_EQ(custom_backend.report_calls, 1);
    RODAK_CHECK_EQ(ota_report_host::GetSnapshot().http_post_count, 1);
}
