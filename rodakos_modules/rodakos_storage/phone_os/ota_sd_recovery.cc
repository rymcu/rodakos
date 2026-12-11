#include "phone_os/ota_sd_recovery.h"

#include "phone_os/device_cloud_config.h"
#include "phone_os/internal_work_slot.h"
#include "phone_os/resource_failure_injection.h"
#include "phone_os/server_trust_transport.h"
#include "rodak_ota_signature.h"
#include "rodak_release_fault.h"
#include "rodak_sha256.h"
#include "rodakos_adapters/file_service.h"

#include <cJSON.h>
#include <esp_app_desc.h>
#include <esp_err.h>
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
#include <cstdio>
#include <memory>
#include <new>
#include <string>
#include <unistd.h>

namespace rodakos {
namespace {
constexpr const char* TAG = "OtaSdRecovery";
constexpr size_t kIoBufferSize = 32 * 1024;
constexpr int kHttpTimeoutMs = 20 * 1000;

std::string JsonString(cJSON* object, const char* key) {
    cJSON* item = cJSON_GetObjectItemCaseSensitive(object, key);
    return cJSON_IsString(item) && item->valuestring != nullptr ? item->valuestring : "";
}

std::string TrimTrailingSlash(std::string value) {
    while (!value.empty() && value.back() == '/') {
        value.pop_back();
    }
    return value;
}

bool IsHttpUrl(const std::string& value) {
    return value.rfind("http://", 0) == 0 || value.rfind("https://", 0) == 0;
}

bool HasSameOrigin(const std::string& url, const std::string& base_url) {
    const std::string base = TrimTrailingSlash(base_url);
    return url == base || (url.size() > base.size() && url.rfind(base + "/", 0) == 0);
}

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

}  // namespace rodakos
