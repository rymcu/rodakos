#include "phone_os/ota_update_service.h"

#include "phone_os/board_identity.h"
#include "phone_os/device_cloud_config.h"
#include "phone_os/ota_direct_ab.h"
#include "phone_os/rodakos_platform.h"
#include "phone_os/server_trust_transport.h"

#include <cJSON.h>
#include <esp_app_desc.h>
#include <esp_err.h>
#include <esp_heap_caps.h>
#include <esp_http_client.h>
#include <esp_image_format.h>
#include <esp_log.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <unistd.h>
#include <vector>

namespace rodakos {
namespace {
[[maybe_unused]] constexpr const char* TAG = "OtaUpdate";
constexpr size_t kMaxJsonResponseBytes = 16 * 1024;
constexpr int kHttpTimeoutMs = 20 * 1000;
constexpr int kReportRetryInitialMs = 2 * 1000;
constexpr int kReportRetryMaxMs = 30 * 1000;
// The non-persisted report loop holds the SD I/O lock; keep it short and let the server's
// task state and the next notification recover a lost result.
constexpr int kNonPersistedReportBudgetMs = 2 * 60 * 1000;
constexpr int kReportTaskCreationRetryMs = 5 * 1000;

std::string JsonString(cJSON* object, const char* key) {
    cJSON* item = cJSON_GetObjectItemCaseSensitive(object, key);
    return cJSON_IsString(item) && item->valuestring != nullptr ? item->valuestring : "";
}

uint64_t JsonUint64(cJSON* object, const char* key) {
    cJSON* item = cJSON_GetObjectItemCaseSensitive(object, key);
    return cJSON_IsNumber(item) && std::isfinite(item->valuedouble) &&
                   item->valuedouble > 0 && item->valuedouble <= 0xd50000 &&
                   std::floor(item->valuedouble) == item->valuedouble
               ? static_cast<uint64_t>(item->valuedouble)
               : 0;
}

std::string EncodeJson(cJSON* root) {
    char* text = cJSON_PrintUnformatted(root);
    if (text == nullptr) {
        return "{}";
    }
    std::string result(text);
    cJSON_free(text);
    return result;
}

std::string UrlEncode(const std::string& value) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string encoded;
    encoded.reserve(value.size());
    for (const unsigned char ch : value) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
            encoded.push_back(static_cast<char>(ch));
        } else {
            encoded.push_back('%');
            encoded.push_back(kHex[ch >> 4]);
            encoded.push_back(kHex[ch & 0x0f]);
        }
    }
    return encoded;
}

std::string TrimTrailingSlash(std::string value) {
    while (!value.empty() && value.back() == '/') {
        value.pop_back();
    }
    return value;
}

std::string RedactUrlQuery(const std::string& url) {
    const size_t query = url.find('?');
    return query == std::string::npos ? url : url.substr(0, query) + "?<redacted>";
}

bool IsTerminalResultCode(int code) {
    return code >= 400 && code < 500 && code != 401 && code != 403 &&
           code != 408 && code != 425 && code != 429;
}

bool ReadJsonResponse(esp_http_client_handle_t client, std::string& response) {
    std::vector<char> buffer(kMaxJsonResponseBytes + 1, '\0');
    const int read = esp_http_client_read_response(client, buffer.data(), kMaxJsonResponseBytes);
    if (read <= 0) {
        return false;
    }
    response.assign(buffer.data(), static_cast<size_t>(read));
    return true;
}

bool PerformJsonRequest(const DeviceCloudConfig& cloud, const std::string& url,
                        esp_http_client_method_t method, const std::string& body,
                        std::string& response, int* response_status = nullptr) {
    if (response_status != nullptr) {
        *response_status = 0;
    }
    esp_http_client_config_t config = {};
    config.url = url.c_str();
    config.method = method;
    config.timeout_ms = kHttpTimeoutMs;
    config.buffer_size = 2048;
    config.buffer_size_tx = 2048;
    config.user_agent = "RodakOS/ota-v2";
    std::string connect_url;
    if (!ConfigureServerTrustHttp(cloud, url, config, &connect_url)) {
        return false;
    }

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == nullptr) {
        return false;
    }

    if (!ConfigureServerTrustHttpHost(cloud, url, client)) {
        esp_http_client_cleanup(client);
        return false;
    }
    const std::string authorization = "Bearer " + cloud.mqtt_password;
    esp_http_client_set_header(client, "Authorization", authorization.c_str());
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_err_t err = esp_http_client_open(client, body.size());
    if (err == ESP_OK && !body.empty()) {
        const int written = esp_http_client_write(client, body.c_str(), body.size());
        if (written != static_cast<int>(body.size())) {
            err = ESP_FAIL;
        }
    }
    if (err == ESP_OK && esp_http_client_fetch_headers(client) < 0) {
        err = ESP_FAIL;
    }
    const int status = esp_http_client_get_status_code(client);
    if (response_status != nullptr) {
        *response_status = status;
    }
    const bool ok = err == ESP_OK && status >= 200 && status < 300 &&
                    ReadJsonResponse(client, response);
    if (!ok) {
        const std::string safe_url = RedactUrlQuery(url);
        ESP_LOGW(TAG, "HTTP request failed: %s status=%d url=%s",
                 esp_err_to_name(err), status, safe_url.c_str());
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return ok;
}

bool ParseApiData(const std::string& response, cJSON*& root, cJSON*& data) {
    root = cJSON_Parse(response.c_str());
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        root = nullptr;
        return false;
    }
    cJSON* code = cJSON_GetObjectItemCaseSensitive(root, "code");
    data = cJSON_GetObjectItemCaseSensitive(root, "data");
    if (!cJSON_IsNumber(code) || code->valueint != 200 || !cJSON_IsObject(data)) {
        ESP_LOGW(TAG, "Rodak OTA API rejected request: code=%d message=%s",
                 cJSON_IsNumber(code) ? code->valueint : 0,
                 JsonString(root, "message").c_str());
        cJSON_Delete(root);
        root = nullptr;
        data = nullptr;
        return false;
    }
    return true;
}

}  // namespace

OtaUpdateService::OtaUpdateService(DeviceCloudConfigService& config_service,
                                   OtaStagingBackend& staging_backend)
    : config_service_(config_service),
      staging_backend_(&staging_backend) {
    report_retry_timer_ = xTimerCreateStatic(
        "ota_report_retry", pdMS_TO_TICKS(kReportTaskCreationRetryMs), pdFALSE,
        this, ReportRetryTimerCallback, &report_retry_timer_storage_);
}

OtaUpdateService::OtaUpdateService(DeviceCloudConfigService& config_service)
    : config_service_(config_service) {
    static DirectAbOtaStagingBackend default_direct_ab_backend;
    staging_backend_ = &default_direct_ab_backend;
    report_retry_timer_ = xTimerCreateStatic(
        "ota_report_retry", pdMS_TO_TICKS(kReportTaskCreationRetryMs), pdFALSE,
        this, ReportRetryTimerCallback, &report_retry_timer_storage_);
}

void OtaUpdateService::SetProgressPublisher(ProgressPublisher publisher) {
    std::lock_guard<std::mutex> lock(progress_publisher_mutex_);
    progress_publisher_ = std::move(publisher);
}

bool OtaUpdateService::HandleNotification(const std::string& payload) {
    bool expected = false;
    if (!busy_.compare_exchange_strong(expected, true)) {
        ESP_LOGW(TAG, "Ignoring OTA notification while another task is active");
        return false;
    }

    // Join waits for the previous body to return and its PSRAM stack to be reclaimed, so its
    // ticket and payload can be replaced. busy_ admits only one download at a time.
    download_retirement_.Join();
    download_payload_ = payload;
#if RODAK_HAS_SPIRAM
    if (RodakHasPsram()) {
        download_retirement_ = ReserveTaskRetirement(download_retirement_owner_, DownloadTask, this);
        TaskHandle_t created_task = nullptr;
        // Internal RAM is often fragmented below the 10 KiB that this task needs, and a failed
        // internal allocation lost the notification. The stack is in PSRAM, so each flash or NVS
        // step goes through internal_work_.
        const BaseType_t created = !download_retirement_ ? pdFAIL
            : xTaskCreateWithCaps(TaskRetirementEntry, "ota_download", 10 * 1024,
                                  TaskRetirementContext(download_retirement_), 4, &created_task,
                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (created != pdPASS) {
            if (download_retirement_) CancelTaskRetirement(download_retirement_);
            download_retirement_.Reset();
            ESP_LOGE(TAG, "Cannot start the OTA download task: psram_largest=%u",
                     static_cast<unsigned>(
                         heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
            busy_.store(false);
            return false;
        }
        PublishTaskRetirement(download_retirement_, created_task);
        return true;
    }
#endif
    TaskHandle_t created_task = nullptr;
    if (xTaskCreate(InternalDownloadTask, "ota_download", 8192, this, 4, &created_task) != pdPASS) {
        ESP_LOGE(TAG, "Cannot start the internal OTA download task");
        busy_.store(false);
        return false;
    }
    return true;
}

void OtaUpdateService::InternalDownloadTask(void* arg) {
    DownloadTask(arg);
    vTaskDelete(nullptr);
}

void OtaUpdateService::DownloadTask(void* arg) {
    auto* service = static_cast<OtaUpdateService*>(arg);
    service->active_backend().RunWithDownloadLock(
        [service]() { service->RunDownload(service->download_payload_); });
    // TaskRetirementEntry ends the task and reclaims its PSRAM stack after this returns.
    service->busy_.store(false);
}

bool OtaUpdateService::PrepareHttpCredentials(DeviceCloudConfig& cloud) {
    // PrepareVoiceConfig renews the token only near expiry. A same-authority renewal keeps the
    // config generation, so the caller's snapshot stays current. Reload to get the new bearer.
    bool prepared = false;
    internal_work_.RunOnTargetTask([&]() {
        DeviceCloudConfig refreshed;
        prepared = config_service_.PrepareVoiceConfig(refreshed);
        if (prepared) config_service_.Load(cloud);
    });
    return prepared;
}

void OtaUpdateService::RefreshCloudConfig() {
    // A refresh runs a TLS bootstrap and persists new credentials to NVS. Hand it off to the
    // 8 KiB app_main internal stack even when called from a 6 KiB ota_report/ota_state_retry task.
    internal_work_.RunOnTargetTask([this]() {
        DeviceCloudConfig current;
        config_service_.Load(current);
        // A 401 means Rodak rejected this token, so the next preparation must not trust it.
        config_service_.InvalidateAccessTokenFreshness(current.aiot_access_token);
        DeviceCloudConfig refreshed;
        config_service_.Refresh(refreshed);
    });
}

void OtaUpdateService::RunDownload(const std::string& notification_payload) {
    active_backend().StageAndApply(notification_payload, *this);
}

bool OtaUpdateService::RequestUpgradeCheck(const DeviceCloudConfig& cloud, bool& upgrade_available,
                                           std::string& task_no, std::string& from_version,
                                           std::string& to_version) {
    UpgradeCheck check;
    if (!RequestUpgradeCheckImpl(cloud, check)) {
        return false;
    }
    upgrade_available = check.upgrade_available;
    task_no = std::move(check.task_no);
    from_version = std::move(check.from_version);
    to_version = std::move(check.to_version);
    return true;
}

bool OtaUpdateService::RequestUpgradeCheckImpl(const DeviceCloudConfig& cloud,
                                               UpgradeCheck& check) {
    if (!config_service_.IsVoiceConfigCurrent(cloud)) return false;
    const std::string base_url = TrimTrailingSlash(cloud.mqtt_http_base_url);
    std::string response;
    if (!PerformJsonRequest(cloud, base_url + "/api/v1/ota/check", HTTP_METHOD_GET,
                            {}, response) || !config_service_.IsVoiceConfigCurrent(cloud)) {
        return false;
    }
    cJSON* root = nullptr;
    cJSON* data = nullptr;
    if (!ParseApiData(response, root, data)) {
        return false;
    }
    cJSON* upgrade_available =
        cJSON_GetObjectItemCaseSensitive(data, "upgradeAvailable");
    check.upgrade_available = cJSON_IsTrue(upgrade_available);
    check.task_no = JsonString(data, "taskNo");
    check.from_version = JsonString(data, "fromVersion");
    check.to_version = JsonString(data, "toVersion");
    cJSON_Delete(root);
    return true;
}

bool OtaUpdateService::RequestTicket(const DeviceCloudConfig& cloud,
                                     const std::string& task_no, std::string& ticket_id) {
    if (!config_service_.IsVoiceConfigCurrent(cloud)) return false;
    const std::string base_url = TrimTrailingSlash(cloud.mqtt_http_base_url);
    cJSON* body = cJSON_CreateObject();
    cJSON_AddStringToObject(body, "taskNo", task_no.c_str());
    const std::string body_text = EncodeJson(body);
    cJSON_Delete(body);

    std::string response;
    if (!PerformJsonRequest(cloud, base_url + "/api/v1/ota/download-ticket", HTTP_METHOD_POST,
                            body_text, response) || !config_service_.IsVoiceConfigCurrent(cloud)) {
        return false;
    }
    cJSON* root = nullptr;
    cJSON* data = nullptr;
    if (!ParseApiData(response, root, data)) {
        return false;
    }
    ticket_id = JsonString(data, "ticketId");
    cJSON_Delete(root);
    return !ticket_id.empty();
}

bool OtaUpdateService::RequestManifest(const DeviceCloudConfig& cloud,
                                       const std::string& task_no,
                                       const std::string& ticket_id, OtaManifest& manifest) {
    if (!config_service_.IsVoiceConfigCurrent(cloud)) return false;
    const std::string base_url = TrimTrailingSlash(cloud.mqtt_http_base_url);
    const std::string url = base_url + "/api/v1/ota/manifest/" + UrlEncode(task_no) +
                            "?ticketId=" + UrlEncode(ticket_id);
    std::string response;
    if (!PerformJsonRequest(cloud, url, HTTP_METHOD_GET, {}, response) ||
        !config_service_.IsVoiceConfigCurrent(cloud)) {
        return false;
    }
    cJSON* root = nullptr;
    cJSON* data = nullptr;
    if (!ParseApiData(response, root, data)) {
        return false;
    }
    manifest.task_no = JsonString(data, "taskNo");
    manifest.version = JsonString(data, "version");
    manifest.url = JsonString(data, "url");
    manifest.manifest_version = static_cast<uint32_t>(JsonUint64(data, "manifestVersion"));
    manifest.file_size = JsonUint64(data, "fileSize");
    manifest.checksum_type = JsonString(data, "checksumType");
    manifest.checksum_value = JsonString(data, "checksumValue");
    manifest.signature_type = JsonString(data, "signatureType");
    manifest.signature_value = JsonString(data, "signatureValue");
    std::transform(manifest.checksum_type.begin(), manifest.checksum_type.end(),
                   manifest.checksum_type.begin(), [](unsigned char value) {
                       return static_cast<char>(std::tolower(value));
                   });
    std::transform(manifest.checksum_value.begin(), manifest.checksum_value.end(),
                   manifest.checksum_value.begin(), [](unsigned char value) {
                       return static_cast<char>(std::tolower(value));
                   });
    cJSON_Delete(root);
    return true;
}

bool OtaUpdateService::ConfirmRunningImage() {
    local_health_confirmed_.store(true);
    if (local_boot_confirmed_.load()) {
        return true;
    }

    bool expected = false;
    if (!confirming_.compare_exchange_strong(expected, true)) {
        ScheduleStateRetry("confirmation already in progress");
        return false;
    }

    const OtaBootConfirmOutcome result = ConfirmRunningImageImpl();
    const bool confirmed = result == OtaBootConfirmOutcome::kSuccess;
    if (confirmed) {
        local_boot_confirmed_.store(true);
        ESP_LOGI(TAG, "Local boot confirmation complete");
    }
    confirming_.store(false);
    if (result == OtaBootConfirmOutcome::kRetryableFailure) {
        ScheduleStateRetry("local boot confirmation failure");
    }
    return confirmed;
}

OtaBootConfirmOutcome OtaUpdateService::ConfirmRunningImageImpl() {
    return active_backend().ConfirmRunningImage(*this);
}

void OtaUpdateService::OnNetworkReady() {
    OnNetworkReady(false);
}

void OtaUpdateService::OnNetworkReady(bool on_worker_task) {
    if (local_health_confirmed_.load() && !local_boot_confirmed_.load() &&
        !ConfirmRunningImage()) {
        return;
    }

    const char* retry_reason = "OTA state inspection failure";
    const OtaNetworkReadyAction action =
        active_backend().InspectPendingNetworkWork(*this, retry_reason);
    if (action == OtaNetworkReadyAction::kIdle) {
        return;
    }
    if (action == OtaNetworkReadyAction::kRetryLater) {
        ScheduleStateRetry(retry_reason);
        return;
    }
    if (action == OtaNetworkReadyAction::kNeedsStagedHandoff) {
        bool expected = false;
        if (!staged_handoff_running_.compare_exchange_strong(expected, true)) {
            return;
        }
        if (on_worker_task) {
            // The retry worker already owns a 6 KiB internal stack. Creating a second one
            // failed whenever internal RAM was fragmented, so the handoff never resumed.
            StopRetryTimer();
            const bool completed = active_backend().CompleteStagedHandoff(*this);
            staged_handoff_running_.store(false);
            if (!completed) {
                ScheduleStateRetry("staged progress acknowledgement failure");
            }
            return;
        }
        if (xTaskCreate(StagedHandoffTask, "ota_staged_ack", 6144, this, 3, nullptr) !=
            pdPASS) {
            staged_handoff_running_.store(false);
            ScheduleStateRetry("staged acknowledgement task creation failure");
        } else {
            StopRetryTimer();
        }
        return;
    }

    bool expected = false;
    if (!reporting_.compare_exchange_strong(expected, true)) {
        return;
    }
    if (on_worker_task) {
        // The retry worker already owns a 6 KiB internal stack. Run one report attempt
        // inline so fragmented internal RAM cannot block retries on a nested task create.
        StopRetryTimer();
        RunSingleReportAttempt();
        return;
    }
    if (xTaskCreate(ReportTask, "ota_report", 6144, this, 3, nullptr) != pdPASS) {
        reporting_.store(false);
        ScheduleStateRetry("OTA result task creation failure");
    } else {
        StopRetryTimer();
    }
}

void OtaUpdateService::StagedHandoffTask(void* arg) {
    auto* service = static_cast<OtaUpdateService*>(arg);
    if (service != nullptr) {
        const bool completed = service->active_backend().CompleteStagedHandoff(*service);
        service->staged_handoff_running_.store(false);
        if (!completed) {
            service->ScheduleStateRetry("staged progress acknowledgement failure");
        }
    }
    vTaskDelete(nullptr);
}

void OtaUpdateService::StopRetryTimer() {
    if (report_retry_timer_ != nullptr) {
        xTimerStop(report_retry_timer_, 0);
    }
}

void OtaUpdateService::ScheduleStateRetry(const char* reason) {
    (void)ScheduleStateRetryAfter(kReportTaskCreationRetryMs, reason);
}

bool OtaUpdateService::ScheduleStateRetryAfter(int delay_ms, [[maybe_unused]] const char* reason) {
    const int clamped_ms = std::max(1, delay_ms);
    if (report_retry_timer_ == nullptr ||
        xTimerChangePeriod(report_retry_timer_, pdMS_TO_TICKS(clamped_ms), 0) != pdPASS) {
        ESP_LOGE(TAG, "Failed to schedule OTA state retry after %s", reason);
        return false;
    }
    ESP_LOGW(TAG, "Scheduled OTA state retry in %d ms after %s", clamped_ms, reason);
    return true;
}

void OtaUpdateService::ReportRetryTimerCallback(TimerHandle_t timer) {
    auto* service = static_cast<OtaUpdateService*>(pvTimerGetTimerID(timer));
    if (service == nullptr) {
        return;
    }

    bool expected = false;
    if (!service->retry_worker_running_.compare_exchange_strong(expected, true)) {
        xTimerReset(timer, 0);
        return;
    }
    if (xTaskCreate(RetryTask, "ota_state_retry", 6144, service, 3, nullptr) != pdPASS) {
        service->retry_worker_running_.store(false);
        if (xTimerReset(timer, 0) != pdPASS) {
            ESP_LOGE(TAG, "Failed to reschedule OTA state retry worker");
        }
    }
}

void OtaUpdateService::RetryTask(void* arg) {
    auto* service = static_cast<OtaUpdateService*>(arg);
    if (service != nullptr) {
        service->OnNetworkReady(true);
        service->retry_worker_running_.store(false);
    }
    vTaskDelete(nullptr);
}

void OtaUpdateService::RunSingleReportAttempt() {
    const bool completed = active_backend().ReportPendingResult(*this);
    int retry_delay_ms = 0;
    {
        std::lock_guard<std::mutex> lock(report_mutex_);
        if (completed) {
            report_backoff_ms_ = kReportRetryInitialMs;
        } else {
            retry_delay_ms = report_backoff_ms_;
            report_backoff_ms_ = std::min(report_backoff_ms_ * 2, kReportRetryMaxMs);
        }
    }
    reporting_.store(false);
    if (!completed) {
        ScheduleStateRetryAfter(retry_delay_ms, "OTA result delivery failure");
    }
}

void OtaUpdateService::ReportTask(void* arg) {
    auto* service = static_cast<OtaUpdateService*>(arg);
    if (service != nullptr) {
        service->RunSingleReportAttempt();
    }
    vTaskDelete(nullptr);
}

bool OtaUpdateService::IsTaskResultAcknowledged(const std::string& task_no) {
    std::lock_guard<std::mutex> lock(report_mutex_);
    return !task_no.empty() && acknowledged_task_no_ == task_no;
}

void OtaUpdateService::MarkTaskResultAcknowledged(const std::string& task_no) {
    std::lock_guard<std::mutex> lock(report_mutex_);
    acknowledged_task_no_ = task_no;
}

void OtaUpdateService::ClearTaskResultAcknowledged() {
    std::lock_guard<std::mutex> lock(report_mutex_);
    acknowledged_task_no_.clear();
}

OtaReportHttpOutcome OtaUpdateService::ReportResultHttp(
    const OtaUpdateRecord& record, bool success) {
    DeviceCloudConfig config;
    internal_work_.RunWithInternalStack([&]() { config_service_.Load(config); });
    if (!config.has_mqtt_config || config.mqtt_http_base_url.empty() ||
        config.mqtt_password.empty()) {
        RefreshCloudConfig();
        return OtaReportHttpOutcome::kRetryableFailure;
    }
    if (!PrepareHttpCredentials(config)) {
        return OtaReportHttpOutcome::kRetryableFailure;
    }

    cJSON* body = cJSON_CreateObject();
    cJSON_AddBoolToObject(body, "success", success);
    cJSON_AddStringToObject(body, "detail", record.detail.c_str());
    if (!record.error_code.empty()) {
        cJSON_AddStringToObject(body, "errorCode", record.error_code.c_str());
        cJSON_AddStringToObject(body, "errorMessage", record.detail.c_str());
    }
    const std::string body_text = EncodeJson(body);
    cJSON_Delete(body);

    std::string response;
    int response_status = 0;
    const std::string url = TrimTrailingSlash(config.mqtt_http_base_url) +
                            "/api/v1/ota/tasks/" + UrlEncode(record.task_no) + "/result";
    if (!config_service_.IsVoiceConfigCurrent(config) ||
        !PerformJsonRequest(config, url, HTTP_METHOD_POST, body_text, response,
                            &response_status)) {
        if (response_status == 401 || response_status == 403) {
            RefreshCloudConfig();
        }
        return IsTerminalResultCode(response_status)
                   ? OtaReportHttpOutcome::kTerminalFailure
                   : OtaReportHttpOutcome::kRetryableFailure;
    }
    cJSON* root = cJSON_Parse(response.c_str());
    cJSON* code = cJSON_IsObject(root) ? cJSON_GetObjectItemCaseSensitive(root, "code") : nullptr;
    const int result_code = cJSON_IsNumber(code) ? code->valueint : 0;
    cJSON_Delete(root);
    if (result_code == 200) {
        return OtaReportHttpOutcome::kSuccess;
    }
    if (result_code == 401 || result_code == 403) {
        RefreshCloudConfig();
    }
    return IsTerminalResultCode(result_code)
               ? OtaReportHttpOutcome::kTerminalFailure
               : OtaReportHttpOutcome::kRetryableFailure;
}

void OtaUpdateService::ReportResultUntilSuccess(const OtaUpdateRecord& record, bool success) {
    int retry_delay_ms = kReportRetryInitialMs;
    const TickType_t started = xTaskGetTickCount();
    while (true) {
        const OtaReportHttpOutcome outcome = ReportResultHttp(record, success);
        if (outcome == OtaReportHttpOutcome::kSuccess) {
            return;
        }
        if (outcome == OtaReportHttpOutcome::kTerminalFailure) {
            ESP_LOGE(TAG, "Rodak rejected non-persisted OTA result for task %s",
                     record.task_no.c_str());
            return;
        }
        if (xTaskGetTickCount() - started >= pdMS_TO_TICKS(kNonPersistedReportBudgetMs)) {
            ESP_LOGE(TAG, "Giving up non-persisted OTA result for task %s after %d s; "
                     "releasing the SD lock and OTA admission",
                     record.task_no.c_str(), kNonPersistedReportBudgetMs / 1000);
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(retry_delay_ms));
        retry_delay_ms = std::min(retry_delay_ms * 2, kReportRetryMaxMs);
    }
}

bool OtaUpdateService::PublishProgress(const std::string& task_no, int progress_percent,
                                       const std::string& step_code,
                                       const std::string& detail, bool wait_for_ack) {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "protocolVersion", 2);
    cJSON_AddStringToObject(root, "taskNo", task_no.c_str());
    cJSON_AddNumberToObject(root, "progressPercent", std::clamp(progress_percent, 0, 100));
    cJSON_AddStringToObject(root, "stepCode", step_code.c_str());
    if (!detail.empty()) {
        cJSON_AddStringToObject(root, "detail", detail.c_str());
    }
    const std::string payload = EncodeJson(root);
    cJSON_Delete(root);
    std::lock_guard<std::mutex> lock(progress_publisher_mutex_);
    return progress_publisher_ && progress_publisher_(payload, wait_for_ack);
}

}  // namespace rodakos
