#include "phone_os/ota_update_service.h"

#include "phone_os/board_identity.h"
#include "phone_os/device_cloud_config.h"
#include "phone_os/ota_direct_ab.h"
#include "phone_os/resource_failure_injection.h"
#include "phone_os/rodakos_platform.h"
#include "phone_os/server_trust_transport.h"
#include "rodak_ota_signature.h"
#include "rodak_release_fault.h"
#include "rodak_sha256.h"
#include "rodakos_adapters/file_service.h"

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
constexpr size_t kIoBufferSize = 32 * 1024;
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

bool IsHttpUrl(const std::string& value) {
    return value.rfind("http://", 0) == 0 || value.rfind("https://", 0) == 0;
}

bool HasSameOrigin(const std::string& url, const std::string& base_url) {
    const std::string base = TrimTrailingSlash(base_url);
    return url == base || (url.size() > base.size() && url.rfind(base + "/", 0) == 0);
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

constexpr bool kDefaultUseDirectAbBackend =
#if defined(RODAKOS_OTA_DIRECT_AB) && RODAKOS_OTA_DIRECT_AB
    true;
#else
    false;
#endif

}  // namespace

void SdRecoveryOtaStagingBackend::RunWithDownloadLock(const std::function<void()>& download_fn) {
    if (file_service_ != nullptr) {
        file_service_->WithIoLock([&download_fn]() {
            download_fn();
            return true;
        });
    } else {
        download_fn();
    }
}

OtaUpdateLoadResult SdRecoveryOtaStagingBackend::LoadRecord(OtaCoreHost& host,
                                                            OtaUpdateRecord& record) {
    OtaUpdateLoadResult result = OtaUpdateLoadResult::kError;
    host.InternalWork().RunWithInternalStack([&]() { result = LoadOtaUpdateRecordStatus(record); });
    return result;
}

bool SdRecoveryOtaStagingBackend::SaveRecord(OtaCoreHost& host, const OtaUpdateRecord& record) {
    bool saved = false;
    host.InternalWork().RunWithInternalStack([&]() { saved = SaveOtaUpdateRecord(record); });
    // Targets the kPending save in CompleteStagedHandoff; other phases leave the slot armed.
    if (saved && record.phase == OtaUpdatePhase::kPending &&
        FailResource(ResourceFailure::kOtaJournalSave)) {
        ESP_LOGW(TAG, "Release test: journal phase %d written but reported as failed",
                 static_cast<int>(record.phase));
        return false;
    }
    return saved;
}

void SdRecoveryOtaStagingBackend::FaultPoint(OtaCoreHost& host, const char* phase) {
    host.InternalWork().RunWithInternalStack([phase]() { rodakos::OtaFaultPoint(phase); });
}

bool SdRecoveryOtaStagingBackend::SelectRecoveryPartition(OtaCoreHost& host) {
    esp_err_t err = ESP_ERR_NOT_FOUND;
    host.InternalWork().RunWithInternalStack([&]() {
        const esp_partition_t* recovery = esp_partition_find_first(
            ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, nullptr);
        if (recovery != nullptr) err = esp_ota_set_boot_partition(recovery);
    });
    return err == ESP_OK;
}

bool SdRecoveryOtaStagingBackend::SelectRecoveryAndRestart(OtaCoreHost& host,
                                                           const std::string& task_no) {
    if (!SelectRecoveryPartition(host)) {
        FailStaging(host, task_no, "RECOVERY_SELECT_FAILED", "无法切换到 Recovery 分区");
        return true;
    }
    host.StopRetryTimer();
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
    return true;
}

void SdRecoveryOtaStagingBackend::StageAndApply(const std::string& notification_payload,
                                                OtaCoreHost& host) {
    cJSON* notification = cJSON_Parse(notification_payload.c_str());
    if (!cJSON_IsObject(notification)) {
        cJSON_Delete(notification);
        ESP_LOGW(TAG, "OTA notification is not valid JSON");
        return;
    }
    const std::string task_no = JsonString(notification, "taskNo");
    const std::string notification_from_version = JsonString(notification, "fromVersion");
    const std::string target_version = JsonString(notification, "toVersion");
    cJSON_Delete(notification);
    if (task_no.empty()) {
        ESP_LOGW(TAG, "OTA notification does not contain taskNo");
        return;
    }

    OtaUpdateRecord existing;
    const OtaUpdateLoadResult existing_state = LoadRecord(host, existing);
    if (existing_state == OtaUpdateLoadResult::kCorrupt ||
        existing_state == OtaUpdateLoadResult::kError) {
        ESP_LOGE(TAG, "Refusing OTA because the recovery journal is unavailable");
        OtaUpdateRecord failed;
        failed.task_no = task_no;
        failed.detail = "设备 OTA 恢复状态不可用";
        failed.error_code = "STATE_CORRUPT";
        host.PublishProgress(task_no, 0, "failed", failed.detail);
        host.ReportResultUntilSuccess(failed, false);
        return;
    }
    if (existing.phase == OtaUpdatePhase::kReportAcknowledged) {
        if (!ClearCompletedRecord(host, existing)) {
            ESP_LOGE(TAG, "Refusing OTA because the acknowledged result cannot be cleared");
            return;
        }
        host.StopRetryTimer();
    }
    if (!existing.task_no.empty() && existing.phase != OtaUpdatePhase::kIdle) {
        if (existing.task_no == task_no &&
            existing.phase == OtaUpdatePhase::kAwaitingStagedAck) {
            if (!CompleteStagedHandoff(host)) {
                host.ScheduleStateRetry("duplicate staged notification acknowledgement failure");
            }
            return;
        }
        if (existing.task_no == task_no &&
            (existing.phase == OtaUpdatePhase::kPending ||
             existing.phase == OtaUpdatePhase::kApplying ||
             existing.phase == OtaUpdatePhase::kRestoring)) {
            if (SelectRecoveryPartition(host)) {
                ESP_LOGI(TAG, "Resuming staged OTA task %s in Recovery", task_no.c_str());
                vTaskDelay(pdMS_TO_TICKS(200));
                esp_restart();
            }
        }
        ESP_LOGW(TAG, "Rejecting OTA task %s while task %s is awaiting completion",
                 task_no.c_str(), existing.task_no.c_str());
        return;
    }

    DeviceCloudConfig config;
    host.InternalWork().RunWithInternalStack([&]() { host.CloudConfig().Load(config); });
    if (!config.has_mqtt_config || config.mqtt_http_base_url.empty() ||
        config.mqtt_password.empty()) {
        FailStaging(host, task_no, "CONFIG_MISSING", "缺少 Rodak OTA HTTP 配置");
        return;
    }

    const esp_app_desc_t* app_desc = esp_app_get_description();
    const std::string running_version = app_desc != nullptr ? app_desc->version : "";
    ESP_LOGI(TAG, "Checking OTA task %s before requesting a download ticket",
             task_no.c_str());

    bool upgrade_available = false;
    std::string check_task_no;
    std::string check_from_version;
    std::string check_to_version;
    if (!host.PrepareHttpCredentials(config) ||
        !host.RequestUpgradeCheck(config, upgrade_available, check_task_no, check_from_version,
                                  check_to_version)) {
        ESP_LOGE(TAG, "OTA check request failed for task %s", task_no.c_str());
        FailStaging(host, task_no, "CHECK_FAILED", "无法完成 OTA 升级检查");
        return;
    }
    if (!upgrade_available || check_task_no != task_no ||
        running_version.empty() || notification_from_version.empty() ||
        target_version.empty() || check_from_version.empty() || check_to_version.empty() ||
        check_from_version != running_version ||
        check_from_version != notification_from_version ||
        check_to_version != target_version || check_from_version == check_to_version) {
        ESP_LOGE(TAG,
                 "OTA check invalid: available=%d task=%s expected_task=%s "
                 "from=%s running=%s notified_from=%s to=%s notified_to=%s",
                 upgrade_available, check_task_no.c_str(), task_no.c_str(),
                 check_from_version.c_str(), running_version.c_str(),
                 notification_from_version.c_str(), check_to_version.c_str(),
                 target_version.c_str());
        FailStaging(host, task_no, "OTA_CHECK_INVALID",
                    "OTA 检查结果与通知或当前固件不一致");
        return;
    }
    ESP_LOGI(TAG, "OTA check accepted: task=%s from=%s to=%s", task_no.c_str(),
             check_from_version.c_str(), check_to_version.c_str());
    host.PublishProgress(task_no, 0, "check", "OTA 升级检查通过");

    if (file_service_ == nullptr || (!file_service_->IsMounted() && !file_service_->Init())) {
        FailStaging(host, task_no, "SD_MOUNT_FAILED", "无法挂载 SD 卡");
        return;
    }
    if (!file_service_->CreateDirectory(kOtaDirectory)) {
        FailStaging(host, task_no, "SD_DIRECTORY_FAILED", "无法创建 OTA 暂存目录");
        return;
    }

    host.PublishProgress(task_no, 0, "prepare", "正在申请下载凭证");
    std::string ticket_id;
    if (!host.PrepareHttpCredentials(config) || !host.RequestTicket(config, task_no, ticket_id)) {
        FailStaging(host, task_no, "TICKET_FAILED", "无法获取 OTA 下载凭证");
        return;
    }
    ESP_LOGI(TAG, "OTA download ticket accepted: task=%s", task_no.c_str());

    OtaManifest manifest;
    if (!host.PrepareHttpCredentials(config) ||
        !host.RequestManifest(config, task_no, ticket_id, manifest)) {
        FailStaging(host, task_no, "MANIFEST_FAILED", "无法获取 OTA manifest");
        return;
    }
    if (manifest.manifest_version != kOtaManifestVersion ||
        manifest.task_no != task_no || manifest.version.empty() ||
        manifest.version != target_version || manifest.url.empty() ||
        manifest.file_size == 0 || manifest.checksum_type != "sha256" ||
        manifest.checksum_value.size() != 64 ||
        manifest.signature_type != kOtaSignatureAlgorithm ||
        !IsValidOtaSignatureHex(manifest.signature_value)) {
        FailStaging(host, task_no, "MANIFEST_INVALID",
                    "OTA manifest 字段不完整或校验算法不受支持");
        return;
    }
    if (task_no.size() > kOtaTaskNoMaxBytes ||
        manifest.version.size() > kOtaVersionMaxBytes ||
        target_version.size() > kOtaVersionMaxBytes) {
        FailStaging(host, task_no, "MANIFEST_TOO_LONG",
                    "OTA 任务号或版本字符串超过设备上限");
        return;
    }
    OtaUpdateRecord signed_record;
    signed_record.task_no = task_no;
    signed_record.target_version = manifest.version;
    signed_record.pending_size = manifest.file_size;
    signed_record.pending_sha256 = manifest.checksum_value;
    ESP_LOGI(TAG, "%s", OtaTrustMarker());
    if (!VerifyOtaSignature(signed_record, manifest.signature_value)) {
        FailStaging(host, task_no, "SIGNATURE_INVALID", "OTA signature verification failed");
        return;
    }
    ESP_LOGI(TAG, "OTA manifest accepted: task=%s version=%s size=%llu",
             task_no.c_str(), manifest.version.c_str(),
             static_cast<unsigned long long>(manifest.file_size));

    const esp_partition_t* main_partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, nullptr);
    if (main_partition == nullptr || manifest.file_size > main_partition->size) {
        FailStaging(host, task_no, "IMAGE_TOO_LARGE", "固件超过主应用分区容量");
        return;
    }

    FileService::Capacity capacity;
    if (!file_service_->GetCapacity(capacity) ||
        capacity.free_bytes < manifest.file_size + main_partition->size) {
        FailStaging(host, task_no, "SD_SPACE_LOW",
                    "SD 卡空间不足，无法保留新固件和回滚备份");
        return;
    }

    OtaUpdateRecord record = existing;
    record.task_no = task_no;
    record.target_version = manifest.version;
    if (!BackupRunningImage(host, record)) {
        FailStaging(host, task_no, "BACKUP_FAILED", "无法备份当前固件到 SD 卡");
        return;
    }
    // The backup above copies the whole running image to SD, which can outlast the token.
    if (!host.PrepareHttpCredentials(config) || !DownloadToSd(host, manifest, config)) {
        FailStaging(host, task_no, "DOWNLOAD_FAILED", "固件下载、SHA-256 或签名暂存失败");
        return;
    }

    record.phase = OtaUpdatePhase::kAwaitingStagedAck;
    record.pending_size = manifest.file_size;
    record.pending_sha256 = manifest.checksum_value;
    record.detail = "固件已暂存到 SD 卡，等待 Recovery 应用";
    record.error_code.clear();
    if (!SaveRecord(host, record)) {
        FailStaging(host, task_no, "STATE_SAVE_FAILED", "无法保存 OTA 恢复状态");
        return;
    }
    FaultPoint(host, "after_pending_journal");
    if (!CompleteStagedHandoff(host)) {
        host.ScheduleStateRetry("staged progress acknowledgement failure");
    }
}

bool SdRecoveryOtaStagingBackend::CompleteStagedHandoff(OtaCoreHost& host) {
    OtaUpdateRecord record;
    const OtaUpdateLoadResult load_result = LoadRecord(host, record);
    if (load_result != OtaUpdateLoadResult::kValid) {
        ESP_LOGE(TAG, "Cannot complete staged handoff because the OTA journal is unavailable");
        return false;
    }
    if (record.phase == OtaUpdatePhase::kPending && !record.task_no.empty()) {
        // The kPending save can report failure after NVS already wrote it. The retry must
        // finish the handoff instead of waiting for the next reboot.
        ESP_LOGW(TAG, "Resuming Recovery handoff for persisted staged task: task=%s",
                 record.task_no.c_str());
        return SelectRecoveryAndRestart(host, record.task_no);
    }
    if (record.phase != OtaUpdatePhase::kAwaitingStagedAck) {
        return true;
    }
    if (file_service_ == nullptr || (!file_service_->IsMounted() && !file_service_->Init())) {
        ESP_LOGW(TAG, "OTA staged handoff is waiting for the SD card: task=%s",
                 record.task_no.c_str());
        return false;
    }
    if (!VerifySdImage(kOtaPendingImagePath, record.pending_size, record.pending_sha256) ||
        !VerifyPendingSignature(record) ||
        !VerifySdImage(kOtaInstalledImagePath, record.installed_size, record.installed_sha256)) {
        FailStaging(host, record.task_no, "STAGED_IMAGE_INVALID",
                    "SD 卡中的升级固件或回滚备份校验失败");
        return true;
    }
    if (record.task_no.empty() ||
        !host.PublishProgress(record.task_no, 100, "staged", record.detail, true)) {
        ESP_LOGW(TAG, "OTA staged progress is still awaiting acknowledgement: task=%s",
                 record.task_no.c_str());
        return false;
    }

    OtaUpdateRecord current;
    if (LoadRecord(host, current) != OtaUpdateLoadResult::kValid) {
        ESP_LOGE(TAG, "Cannot persist staged acknowledgement because the OTA journal changed");
        return false;
    }
    if (current.phase != OtaUpdatePhase::kAwaitingStagedAck ||
        current.task_no != record.task_no) {
        return true;
    }
    current.phase = OtaUpdatePhase::kPending;
    if (!SaveRecord(host, current)) {
        ESP_LOGE(TAG, "Failed to persist acknowledged staged state: task=%s",
                 current.task_no.c_str());
        return false;
    }
    ESP_LOGI(TAG, "OTA staged progress acknowledged: task=%s", current.task_no.c_str());
    return SelectRecoveryAndRestart(host, current.task_no);
}

bool SdRecoveryOtaStagingBackend::DownloadToSd(OtaCoreHost& host, const OtaManifest& manifest,
                                               const DeviceCloudConfig& cloud) {
    if (!IsHttpUrl(manifest.url) || !host.CloudConfig().IsVoiceConfigCurrent(cloud)) {
        return false;
    }
    esp_http_client_config_t config = {};
    config.url = manifest.url.c_str();
    config.method = HTTP_METHOD_GET;
    config.timeout_ms = kHttpTimeoutMs;
    config.buffer_size = 4096;
    config.user_agent = "RodakOS/ota-v2";
    std::string connect_url;
    if (!ConfigureServerTrustHttp(cloud, manifest.url, config, &connect_url)) {
        return false;
    }
    if (file_service_->Exists(kOtaPendingPartPath)) {
        file_service_->DeleteFile(kOtaPendingPartPath);
    }
    if (file_service_->Exists(kOtaPendingSignaturePartPath)) {
        file_service_->DeleteFile(kOtaPendingSignaturePartPath);
    }
    if (file_service_->Exists(kOtaPendingSignaturePath)) {
        file_service_->DeleteFile(kOtaPendingSignaturePath);
    }

    const std::string output_path = SdPath(kOtaPendingPartPath);
    FILE* output = std::fopen(output_path.c_str(), "wb");
    if (output == nullptr) {
        return false;
    }

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == nullptr) {
        std::fclose(output);
        return false;
    }
    if (!ConfigureServerTrustHttpHost(cloud, manifest.url, client)) {
        esp_http_client_cleanup(client);
        std::fclose(output);
        return false;
    }
    std::string authorization;
    if (HasSameOrigin(manifest.url, cloud.mqtt_http_base_url)) {
        authorization = "Bearer " + cloud.mqtt_password;
        esp_http_client_set_header(client, "Authorization", authorization.c_str());
    }

    esp_err_t err = host.CloudConfig().IsVoiceConfigCurrent(cloud)
                        ? esp_http_client_open(client, 0) : ESP_FAIL;
    const int64_t content_length = err == ESP_OK ? esp_http_client_fetch_headers(client) : -1;
    const int status = esp_http_client_get_status_code(client);
    bool ok = err == ESP_OK && status >= 200 && status < 300 &&
              (content_length <= 0 || static_cast<uint64_t>(content_length) == manifest.file_size);

    Sha256 sha;
    ok = ok && sha.Start();
    std::unique_ptr<unsigned char[]> buffer(
        new (std::nothrow) unsigned char[kIoBufferSize]);
    if (buffer == nullptr) {
        std::fclose(output);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return false;
    }
    uint64_t total = 0;
    int last_progress = -1;
    while (ok && total < manifest.file_size) {
        if (!host.CloudConfig().IsVoiceConfigCurrent(cloud)) { ok = false; break; }
        // total > 0 first: FailResource consumes the one-shot slot, so test it only mid-image.
        const int read = total > 0 && FailResource(ResourceFailure::kOtaDownloadRead) ? -1 :
            esp_http_client_read(client, reinterpret_cast<char*>(buffer.get()),
                                 static_cast<int>(std::min<uint64_t>(
                                     kIoBufferSize, manifest.file_size - total)));
        if (read <= 0) {
            ok = false;
            break;
        }
        ok = std::fwrite(buffer.get(), 1, static_cast<size_t>(read), output) ==
                 static_cast<size_t>(read) &&
             sha.Update(buffer.get(), static_cast<size_t>(read));
        total += static_cast<uint64_t>(read);
        const int progress = static_cast<int>((total * 90) / manifest.file_size);
        if (progress / 5 != last_progress / 5) {
            last_progress = progress;
            host.PublishProgress(manifest.task_no, progress, "download", "正在下载固件到 SD 卡");
        }
    }

    std::array<unsigned char, 32> digest = {};
    ok = ok && host.CloudConfig().IsVoiceConfigCurrent(cloud) &&
         total == manifest.file_size && sha.Finish(digest);
    if (ok) {
        ok = std::fflush(output) == 0;
    }
    if (ok) {
        ok = fsync(fileno(output)) == 0;
    }
    std::fclose(output);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    FaultPoint(host, "after_download_fsync");

    ok = ok && Sha256ToHex(digest) == manifest.checksum_value;
    if (!ok) {
        file_service_->DeleteFile(kOtaPendingPartPath);
        return false;
    }
    if (file_service_->Exists(kOtaPendingImagePath)) {
        file_service_->DeleteFile(kOtaPendingImagePath);
    }
    if (!file_service_->Rename(kOtaPendingPartPath, kOtaPendingImagePath) ||
        !WritePendingSignature(manifest)) {
        file_service_->DeleteFile(kOtaPendingPartPath);
        file_service_->DeleteFile(kOtaPendingImagePath);
        file_service_->DeleteFile(kOtaPendingSignaturePartPath);
        file_service_->DeleteFile(kOtaPendingSignaturePath);
        return false;
    }
    FaultPoint(host, "after_pending_sidecar");
    return true;
}

bool SdRecoveryOtaStagingBackend::WritePendingSignature(const OtaManifest& manifest) {
    if (manifest.signature_type != kOtaSignatureAlgorithm ||
        !IsValidOtaSignatureHex(manifest.signature_value)) {
        return false;
    }
    FILE* output = std::fopen(SdPath(kOtaPendingSignaturePartPath).c_str(), "wb");
    if (output == nullptr) {
        return false;
    }
    const bool written = std::fwrite(manifest.signature_value.data(), 1,
                                     manifest.signature_value.size(), output) ==
                         manifest.signature_value.size();
    const bool flushed = written && std::fflush(output) == 0 && fsync(fileno(output)) == 0;
    const bool closed = std::fclose(output) == 0;
    if (!flushed || !closed) {
        file_service_->DeleteFile(kOtaPendingSignaturePartPath);
        return false;
    }
    if (file_service_->Exists(kOtaPendingSignaturePath) &&
        !file_service_->DeleteFile(kOtaPendingSignaturePath)) {
        file_service_->DeleteFile(kOtaPendingSignaturePartPath);
        return false;
    }
    return file_service_->Rename(kOtaPendingSignaturePartPath, kOtaPendingSignaturePath);
}

bool SdRecoveryOtaStagingBackend::BackupRunningImage(OtaCoreHost& host, OtaUpdateRecord& record) {
    const esp_partition_t* running = esp_ota_get_running_partition();
    if (running == nullptr || running->subtype != ESP_PARTITION_SUBTYPE_APP_OTA_0) {
        ESP_LOGE(TAG, "OTA staging must run from the main ota_0 partition");
        return false;
    }

    const esp_partition_pos_t position = {
        .offset = running->address,
        .size = running->size,
    };
    esp_image_metadata_t metadata = {};
    esp_err_t metadata_err = ESP_FAIL;
    host.InternalWork().RunWithInternalStack([&]() {
        metadata_err = esp_image_get_metadata(&position, &metadata);
    });
    if (metadata_err != ESP_OK || metadata.image_len == 0) {
        return false;
    }

    if (file_service_->Exists(kOtaInstalledPartPath)) {
        file_service_->DeleteFile(kOtaInstalledPartPath);
    }
    FILE* output = std::fopen(SdPath(kOtaInstalledPartPath).c_str(), "wb");
    if (output == nullptr) {
        return false;
    }

    Sha256 sha;
    bool ok = sha.Start();
    std::unique_ptr<unsigned char[]> buffer(
        new (std::nothrow) unsigned char[kIoBufferSize]);
    if (buffer == nullptr) {
        std::fclose(output);
        file_service_->DeleteFile(kOtaInstalledPartPath);
        return false;
    }
    uint64_t offset = 0;
    while (ok && offset < metadata.image_len) {
        const size_t length = static_cast<size_t>(
            std::min<uint64_t>(kIoBufferSize, metadata.image_len - offset));
        esp_err_t read_err = ESP_FAIL;
        host.InternalWork().RunWithInternalStack([&]() {
            read_err = esp_partition_read(running, offset, buffer.get(), length);
        });
        ok = read_err == ESP_OK &&
             std::fwrite(buffer.get(), 1, length, output) == length &&
             sha.Update(buffer.get(), length);
        offset += length;
    }
    std::array<unsigned char, 32> digest = {};
    ok = ok && sha.Finish(digest);
    if (ok) {
        ok = std::fflush(output) == 0;
    }
    if (ok) {
        ok = fsync(fileno(output)) == 0;
    }
    std::fclose(output);
    if (!ok) {
        file_service_->DeleteFile(kOtaInstalledPartPath);
        return false;
    }

    if (file_service_->Exists(kOtaInstalledImagePath)) {
        file_service_->DeleteFile(kOtaInstalledImagePath);
    }
    if (!file_service_->Rename(kOtaInstalledPartPath, kOtaInstalledImagePath)) {
        return false;
    }
    record.installed_size = metadata.image_len;
    record.installed_sha256 = Sha256ToHex(digest);
    return true;
}

bool SdRecoveryOtaStagingBackend::PromotePendingImage(OtaCoreHost& host, OtaUpdateRecord& record) {
    if (file_service_ == nullptr || (!file_service_->IsMounted() && !file_service_->Init())) {
        return false;
    }
    if (!file_service_->Exists(kOtaPendingImagePath)) {
        if (file_service_->Exists(kOtaInstalledImagePath) &&
            VerifySdImage(kOtaInstalledImagePath, record.pending_size, record.pending_sha256)) {
            file_service_->DeleteFile(kOtaPendingSignaturePath);
            record.installed_size = record.pending_size;
            record.installed_sha256 = record.pending_sha256;
            return true;
        }
        return BackupRunningImage(host, record);
    }
    if (file_service_->Exists(kOtaInstalledImagePath)) {
        file_service_->DeleteFile(kOtaInstalledImagePath);
    }
    if (!file_service_->Rename(kOtaPendingImagePath, kOtaInstalledImagePath)) {
        return false;
    }
    file_service_->DeleteFile(kOtaPendingSignaturePath);
    record.installed_size = record.pending_size;
    record.installed_sha256 = record.pending_sha256;
    return true;
}

bool SdRecoveryOtaStagingBackend::VerifySdImage(const char* relative_path, uint64_t expected_size,
                                                const std::string& expected_sha256) const {
    return VerifyOtaImageFile(SdPath(relative_path), expected_size, expected_sha256);
}

bool SdRecoveryOtaStagingBackend::VerifyPendingSignature(const OtaUpdateRecord& record) const {
    std::string signature;
    return ReadOtaSignatureFile(SdPath(kOtaPendingSignaturePath), signature) &&
           VerifyOtaSignature(record, signature);
}

OtaBootConfirmOutcome SdRecoveryOtaStagingBackend::ConfirmRunningImage(OtaCoreHost& host) {
    const esp_partition_t* running = esp_ota_get_running_partition();
    if (running == nullptr || running->subtype != ESP_PARTITION_SUBTYPE_APP_OTA_0) {
        ESP_LOGE(TAG, "Cannot confirm a non-ota_0 running image");
        return OtaBootConfirmOutcome::kTerminalFailure;
    }

    OtaUpdateRecord record;
    const OtaUpdateLoadResult load_result = LoadRecord(host, record);
    if (load_result == OtaUpdateLoadResult::kCorrupt) {
        ESP_LOGE(TAG, "Cannot confirm image because the OTA journal is corrupt");
        return OtaBootConfirmOutcome::kTerminalFailure;
    }
    if (load_result == OtaUpdateLoadResult::kError) {
        ESP_LOGE(TAG, "Cannot confirm image because the OTA journal is unavailable");
        return OtaBootConfirmOutcome::kRetryableFailure;
    }
    if (record.phase == OtaUpdatePhase::kPending ||
        record.phase == OtaUpdatePhase::kApplying ||
        record.phase == OtaUpdatePhase::kRestoring) {
        if (SelectRecoveryPartition(host)) {
            ESP_LOGW(TAG, "Resuming interrupted OTA apply in Recovery");
            vTaskDelay(pdMS_TO_TICKS(200));
            esp_restart();
        }
        ESP_LOGE(TAG, "Failed to resume interrupted OTA apply in Recovery");
        return OtaBootConfirmOutcome::kRetryableFailure;
    }

    const bool new_image_handoff = record.phase == OtaUpdatePhase::kReadyToBoot;
    const bool rollback_handoff_transition =
        record.phase == OtaUpdatePhase::kRollbackReadyToBoot ||
        record.phase == OtaUpdatePhase::kRollbackBooting;
    esp_err_t err = ESP_FAIL;
    host.InternalWork().RunWithInternalStack([&]() {
        err = esp_ota_mark_app_valid_cancel_rollback();
    });
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to confirm running image: %s", esp_err_to_name(err));
        return OtaBootConfirmOutcome::kRetryableFailure;
    }
    if (!new_image_handoff && !rollback_handoff_transition) {
        return OtaBootConfirmOutcome::kSuccess;
    }
    if (new_image_handoff) {
        record.phase = OtaUpdatePhase::kConfirmed;
        record.detail = "新固件已通过本地启动确认，等待联网确认";
        record.error_code.clear();
    } else {
        record.phase = OtaUpdatePhase::kRollbackPending;
        record.detail = "新固件启动失败，上一版本已恢复";
        if (record.error_code.empty()) {
            record.error_code = "BOOT_ROLLBACK";
        }
    }
    if (!SaveRecord(host, record)) {
        ESP_LOGE(TAG, "Failed to persist OTA boot confirmation state");
        return OtaBootConfirmOutcome::kRetryableFailure;
    }
    FaultPoint(host, "after_boot_confirmation");
    return OtaBootConfirmOutcome::kSuccess;
}

OtaNetworkReadyAction SdRecoveryOtaStagingBackend::InspectPendingNetworkWork(
    OtaCoreHost& host, const char*& retry_reason) {
    OtaUpdateRecord record;
    const OtaUpdateLoadResult load_result = LoadRecord(host, record);
    if (load_result != OtaUpdateLoadResult::kValid) {
        if (load_result == OtaUpdateLoadResult::kError) {
            retry_reason = "OTA journal load failure";
            return OtaNetworkReadyAction::kRetryLater;
        }
        return OtaNetworkReadyAction::kIdle;
    }
    if (record.phase == OtaUpdatePhase::kReportAcknowledged) {
        if (!ClearCompletedRecord(host, record)) {
            retry_reason = "acknowledged OTA cleanup failure";
            return OtaNetworkReadyAction::kRetryLater;
        }
        return OtaNetworkReadyAction::kIdle;
    }
    if (record.phase == OtaUpdatePhase::kAwaitingStagedAck ||
        record.phase == OtaUpdatePhase::kPending) {
        if (record.task_no.empty() || host.IsDownloadBusy()) {
            return OtaNetworkReadyAction::kIdle;
        }
        return OtaNetworkReadyAction::kNeedsStagedHandoff;
    }
    if ((record.phase != OtaUpdatePhase::kConfirmed &&
         record.phase != OtaUpdatePhase::kRollbackPending &&
         record.phase != OtaUpdatePhase::kFailed) ||
        record.task_no.empty()) {
        return OtaNetworkReadyAction::kIdle;
    }
    return OtaNetworkReadyAction::kNeedsReport;
}

bool SdRecoveryOtaStagingBackend::ReportPendingResult(OtaCoreHost& host) {
    OtaUpdateRecord record;
    const OtaUpdateLoadResult load_result = LoadRecord(host, record);
    if (load_result == OtaUpdateLoadResult::kEmpty) {
        return true;
    }
    if (load_result == OtaUpdateLoadResult::kError) {
        return false;
    }
    if (load_result == OtaUpdateLoadResult::kCorrupt) {
        ESP_LOGE(TAG, "Cannot report OTA result because the recovery journal is corrupt");
        return true;
    }

    if (record.phase == OtaUpdatePhase::kReportAcknowledged) {
        FaultPoint(host, "after_report_acknowledged");
        return ClearCompletedRecord(host, record);
    }

    const bool success = record.phase == OtaUpdatePhase::kConfirmed;
    if (success) {
        const bool already_promoted = record.installed_size == record.pending_size &&
                                      record.installed_sha256 == record.pending_sha256;
        if (already_promoted || PromotePendingImage(host, record)) {
            record.detail = "新固件已通过启动与联网确认";
        } else {
            record.detail = "新固件已确认，但 SD 回滚备份更新失败";
            ESP_LOGW(TAG, "New image confirmed but SD backup promotion failed");
        }
        if (!SaveRecord(host, record)) {
            ESP_LOGW(TAG, "Failed to persist updated SD backup metadata");
        }
    }

    if (!host.IsTaskResultAcknowledged(record.task_no)) {
        const OtaReportHttpOutcome outcome = host.ReportResultHttp(record, success);
        if (outcome == OtaReportHttpOutcome::kRetryableFailure) {
            return false;
        }
        if (outcome == OtaReportHttpOutcome::kTerminalFailure) {
            ESP_LOGE(TAG, "Rodak rejected OTA result for task %s; clearing local task",
                     record.task_no.c_str());
            host.PublishProgress(record.task_no, 0, "result_rejected",
                                 "Rodak 已拒绝 OTA 结果，本地任务已结束");
        } else {
            host.PublishProgress(record.task_no, success ? 100 : 0,
                                 success ? "success" : "failed", record.detail);
        }
        host.MarkTaskResultAcknowledged(record.task_no);
    }

    FaultPoint(host, "after_result_http_ack");
    record.phase = OtaUpdatePhase::kReportAcknowledged;
    if (!SaveRecord(host, record)) {
        ESP_LOGE(TAG, "Failed to persist OTA result acknowledgement");
        return false;
    }
    FaultPoint(host, "after_report_acknowledged");
    return ClearCompletedRecord(host, record);
}

bool SdRecoveryOtaStagingBackend::ClearCompletedRecord(OtaCoreHost& host, OtaUpdateRecord& record) {
    record.phase = OtaUpdatePhase::kIdle;
    record.task_no.clear();
    record.target_version.clear();
    record.pending_size = 0;
    record.pending_sha256.clear();
    record.detail.clear();
    record.error_code.clear();
    if (!SaveRecord(host, record)) {
        ESP_LOGE(TAG, "Failed to clear acknowledged OTA result");
        return false;
    }
    if (file_service_ != nullptr && file_service_->IsMounted()) {
        file_service_->DeleteFile(kOtaPendingSignaturePath);
        file_service_->DeleteFile(kOtaPendingSignaturePartPath);
    }
    host.ClearTaskResultAcknowledged();
    return true;
}

void SdRecoveryOtaStagingBackend::FailStaging(OtaCoreHost& host, const std::string& task_no,
                                              const std::string& error_code,
                                              const std::string& detail) {
    ESP_LOGE(TAG, "OTA staging failed: %s (%s)", detail.c_str(), error_code.c_str());
    host.PublishProgress(task_no, 0, "failed", detail);
    OtaUpdateRecord failed;
    const OtaUpdateLoadResult load_result = LoadRecord(host, failed);
    const bool can_persist = load_result == OtaUpdateLoadResult::kEmpty ||
                             load_result == OtaUpdateLoadResult::kValid;
    failed.phase = OtaUpdatePhase::kFailed;
    failed.task_no = task_no;
    failed.pending_size = 0;
    failed.pending_sha256.clear();
    failed.detail = detail;
    failed.error_code = error_code;
    const bool saved = can_persist && SaveRecord(host, failed);
    if (can_persist && !saved) {
        ESP_LOGE(TAG, "Failed to persist OTA failure result");
    }
    if (saved) {
        // Keep this on the calling task: the download task holds the SD I/O lock, and
        // OnNetworkReady can clear SD files. Its flash and NVS steps use their own wrappers.
        host.NotifyNetworkReady();
    } else {
        host.ReportResultUntilSuccess(failed, false);
    }
}

std::string SdRecoveryOtaStagingBackend::SdPath(const char* relative_path) const {
    if (file_service_ == nullptr) {
        return relative_path;
    }
    return std::string(file_service_->GetMountPoint()) + relative_path;
}

OtaUpdateService::OtaUpdateService(DeviceCloudConfigService& config_service,
                                   OtaStagingBackend& staging_backend)
    : config_service_(config_service),
      default_sd_backend_(nullptr),
      staging_backend_(&staging_backend) {
    report_retry_timer_ = xTimerCreateStatic(
        "ota_report_retry", pdMS_TO_TICKS(kReportTaskCreationRetryMs), pdFALSE,
        this, ReportRetryTimerCallback, &report_retry_timer_storage_);
}

OtaUpdateService::OtaUpdateService(DeviceCloudConfigService& config_service,
                                   FileService* file_service)
    : config_service_(config_service),
      default_sd_backend_(file_service),
      staging_backend_(kDefaultUseDirectAbBackend
                           ? static_cast<OtaStagingBackend*>(&default_direct_ab_backend_)
                           : static_cast<OtaStagingBackend*>(&default_sd_backend_)) {
    report_retry_timer_ = xTimerCreateStatic(
        "ota_report_retry", pdMS_TO_TICKS(kReportTaskCreationRetryMs), pdFALSE,
        this, ReportRetryTimerCallback, &report_retry_timer_storage_);
}

void OtaUpdateService::SetStagingBackend(OtaStagingBackend* staging_backend) {
    if (staging_backend != nullptr) {
        staging_backend_ = staging_backend;
    }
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
