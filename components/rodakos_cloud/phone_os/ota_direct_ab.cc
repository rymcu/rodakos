#include "phone_os/ota_direct_ab.h"

#include "phone_os/device_cloud_config.h"
#include "phone_os/resource_failure_injection.h"
#include "phone_os/rodakos_platform.h"
#include "phone_os/server_trust_transport.h"
#include "rodak_ota_signature.h"
#include "rodak_sha256.h"

#include <cJSON.h>
#include <esp_app_desc.h>
#include <esp_err.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string_view>

namespace rodakos {
namespace {

[[maybe_unused]] constexpr const char* TAG = "OtaUpdate";
constexpr const char* kSlotAKey = "ab_slot_a";
constexpr const char* kSlotBKey = "ab_slot_b";
constexpr uint32_t kDirectAbMagic = 0x52414231U;
constexpr uint16_t kDirectAbSchemaVersion = 1;
constexpr int kDirectAbHttpTimeoutMs = 20 * 1000;

struct PersistedDirectAbRecord {
    uint32_t magic = kDirectAbMagic;
    uint16_t schema_version = kDirectAbSchemaVersion;
    uint8_t phase = 0;
    uint8_t reserved = 0;
    uint32_t generation = 0;
    int32_t target_subtype = -1;
    uint32_t target_address = 0;
    char task_no[kOtaTaskNoMaxBytes + 1] = {};
    char target_version[kOtaVersionMaxBytes + 1] = {};
    char detail[kOtaDetailMaxBytes + 1] = {};
    char error_code[kOtaErrorCodeMaxBytes + 1] = {};
    uint32_t crc32 = 0;
};

static_assert(sizeof(PersistedDirectAbRecord) == 568,
              "Direct A/B persisted NVS record size must remain compact and fixed");

enum class AbSlotStatus {
    kMissing,
    kValid,
    kCorrupt,
    kError,
};

struct AbSlotRead {
    AbSlotStatus status = AbSlotStatus::kMissing;
    uint32_t generation = 0;
    DirectAbOtaRecord record;
};

uint32_t CalculateCrc32(const void* data, size_t size) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    uint32_t crc = 0xffffffffU;
    for (size_t i = 0; i < size; ++i) {
        crc ^= bytes[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
        }
    }
    return ~crc;
}

bool IsNewerGeneration(uint32_t candidate, uint32_t baseline) {
    return static_cast<int32_t>(candidate - baseline) > 0;
}

template <size_t N>
bool EncodeFixedString(const std::string& value, char (&destination)[N]) {
    if (value.size() >= N) {
        return false;
    }
    std::memcpy(destination, value.data(), value.size());
    destination[value.size()] = '\0';
    return true;
}

template <size_t N>
bool DecodeFixedString(const char (&source)[N], std::string& destination) {
    const void* nul = std::memchr(source, '\0', N);
    if (nul == nullptr) {
        return false;
    }
    destination.assign(source, static_cast<const char*>(nul) - source);
    return true;
}

bool ValidateDirectAbRecord(const DirectAbOtaRecord& record) {
    switch (record.phase) {
        case DirectAbOtaPhase::kIdle:
            return true;
        case DirectAbOtaPhase::kBootingNew:
            return !record.task_no.empty() && record.target_subtype >= 0;
        case DirectAbOtaPhase::kConfirmed:
        case DirectAbOtaPhase::kReportAcknowledged:
            return !record.task_no.empty();
        case DirectAbOtaPhase::kRollbackFailed:
        case DirectAbOtaPhase::kFailed:
            return !record.task_no.empty() && !record.error_code.empty();
    }
    return false;
}

bool DecodeDirectAbPhase(uint8_t raw, DirectAbOtaPhase& out) {
    switch (static_cast<DirectAbOtaPhase>(raw)) {
        case DirectAbOtaPhase::kIdle:
        case DirectAbOtaPhase::kBootingNew:
        case DirectAbOtaPhase::kConfirmed:
        case DirectAbOtaPhase::kRollbackFailed:
        case DirectAbOtaPhase::kFailed:
        case DirectAbOtaPhase::kReportAcknowledged:
            out = static_cast<DirectAbOtaPhase>(raw);
            return true;
    }
    return false;
}

bool EncodeDirectAbBlob(const DirectAbOtaRecord& source, uint32_t generation,
                        PersistedDirectAbRecord& destination) {
    if (!ValidateDirectAbRecord(source)) {
        return false;
    }
    destination = {};
    destination.magic = kDirectAbMagic;
    destination.schema_version = kDirectAbSchemaVersion;
    destination.phase = static_cast<uint8_t>(source.phase);
    destination.generation = generation;
    destination.target_subtype = source.target_subtype;
    destination.target_address = source.target_address;
    if (!EncodeFixedString(source.task_no, destination.task_no) ||
        !EncodeFixedString(source.target_version, destination.target_version) ||
        !EncodeFixedString(source.detail, destination.detail) ||
        !EncodeFixedString(source.error_code, destination.error_code)) {
        return false;
    }
    destination.crc32 = 0;
    destination.crc32 = CalculateCrc32(&destination, sizeof(destination));
    return true;
}

bool DecodeDirectAbBlob(const PersistedDirectAbRecord& source, DirectAbOtaRecord& destination) {
    destination = {};
    if (!DecodeDirectAbPhase(source.phase, destination.phase)) {
        return false;
    }
    destination.target_subtype = source.target_subtype;
    destination.target_address = source.target_address;
    if (!DecodeFixedString(source.task_no, destination.task_no) ||
        !DecodeFixedString(source.target_version, destination.target_version) ||
        !DecodeFixedString(source.detail, destination.detail) ||
        !DecodeFixedString(source.error_code, destination.error_code)) {
        return false;
    }
    return ValidateDirectAbRecord(destination);
}

AbSlotRead ReadAbSlot(nvs_handle_t handle, const char* key) {
    AbSlotRead result;
    size_t size = 0;
    esp_err_t err = nvs_get_blob(handle, key, nullptr, &size);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return result;
    }
    if (err != ESP_OK) {
        result.status = AbSlotStatus::kError;
        return result;
    }
    if (size != sizeof(PersistedDirectAbRecord)) {
        result.status = AbSlotStatus::kCorrupt;
        return result;
    }

    PersistedDirectAbRecord persisted = {};
    err = nvs_get_blob(handle, key, &persisted, &size);
    if (err != ESP_OK) {
        result.status = AbSlotStatus::kError;
        return result;
    }
    const uint32_t expected_crc = persisted.crc32;
    persisted.crc32 = 0;
    if (persisted.magic != kDirectAbMagic ||
        persisted.schema_version != kDirectAbSchemaVersion ||
        CalculateCrc32(&persisted, sizeof(persisted)) != expected_crc ||
        !DecodeDirectAbBlob(persisted, result.record)) {
        result.status = AbSlotStatus::kCorrupt;
        return result;
    }
    result.status = AbSlotStatus::kValid;
    result.generation = persisted.generation;
    return result;
}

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

struct RodakChunkDeleter {
    void operator()(unsigned char* ptr) const { RodakFree(ptr); }
};

bool StreamAndFlashPassivePartition(const DirectAbOtaManifest& manifest,
                                    const DeviceCloudConfig& cloud,
                                    const esp_partition_t* passive_partition,
                                    DirectAbOtaContext& context,
                                    std::string& error_code,
                                    std::string& error_detail) {
    if (!IsHttpUrl(manifest.url) || !context.config_service.IsVoiceConfigCurrent(cloud)) {
        error_code = "DOWNLOAD_URL_INVALID";
        error_detail = "OTA 固件下载地址无效";
        return false;
    }

    esp_http_client_config_t http_config = {};
    http_config.url = manifest.url.c_str();
    http_config.method = HTTP_METHOD_GET;
    http_config.timeout_ms = kDirectAbHttpTimeoutMs;
    http_config.buffer_size = static_cast<int>(kDirectAbOtaChunkBytes);
    http_config.user_agent = "RodakOS/ota-ab-v2";
    std::string connect_url;
    if (!ConfigureServerTrustHttp(cloud, manifest.url, http_config, &connect_url)) {
        error_code = "DOWNLOAD_TRUST_REJECTED";
        error_detail = "OTA 下载地址与受信服务器不匹配";
        return false;
    }

    std::unique_ptr<unsigned char, RodakChunkDeleter> chunk_buffer(
        static_cast<unsigned char*>(RodakMallocPreferPsram(kDirectAbOtaChunkBytes)));
    if (!chunk_buffer) {
        error_code = "OUT_OF_MEMORY";
        error_detail = "无法分配 4 KB OTA 流式缓冲";
        return false;
    }

    esp_http_client_handle_t client = esp_http_client_init(&http_config);
    if (client == nullptr) {
        error_code = "DOWNLOAD_FAILED";
        error_detail = "无法初始化 OTA HTTP 客户端";
        return false;
    }
    if (!ConfigureServerTrustHttpHost(cloud, manifest.url, client)) {
        esp_http_client_cleanup(client);
        error_code = "DOWNLOAD_TRUST_REJECTED";
        error_detail = "无法设置受信 OTA Host 请求头";
        return false;
    }
    std::string authorization;
    if (HasSameOrigin(manifest.url, cloud.mqtt_http_base_url)) {
        authorization = "Bearer " + cloud.mqtt_password;
        esp_http_client_set_header(client, "Authorization", authorization.c_str());
    }

    const esp_err_t open_err = context.config_service.IsVoiceConfigCurrent(cloud)
                                   ? esp_http_client_open(client, 0)
                                   : ESP_FAIL;
    const int64_t content_length =
        open_err == ESP_OK ? esp_http_client_fetch_headers(client) : -1;
    const int status = open_err == ESP_OK ? esp_http_client_get_status_code(client) : 0;
    if (open_err != ESP_OK || status < 200 || status >= 300 ||
        (content_length > 0 && static_cast<uint64_t>(content_length) != manifest.file_size)) {
        ESP_LOGW(TAG, "Direct A/B artifact open rejected before flash erase: err=%s status=%d len=%lld",
                 esp_err_to_name(open_err), status, static_cast<long long>(content_length));
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        error_code = "DOWNLOAD_FAILED";
        error_detail = "固件下载连接或 HTTP 状态异常";
        return false;
    }

    esp_ota_handle_t ota_handle = 0;
    esp_err_t begin_err = ESP_FAIL;
    const bool ran_begin = context.internal_work.RunWithInternalStack([&]() {
        begin_err = esp_ota_begin(passive_partition, OTA_WITH_SEQUENTIAL_WRITES, &ota_handle);
    });
    if (!ran_begin || begin_err != ESP_OK) {
        ESP_LOGE(TAG, "Direct A/B esp_ota_begin failed: %s", esp_err_to_name(begin_err));
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        error_code = "FLASH_BEGIN_FAILED";
        error_detail = "无法准备被动 OTA 分区写入";
        return false;
    }

    const auto abort_ota = [&]() {
        context.internal_work.RunWithInternalStack([&]() {
            (void)esp_ota_abort(ota_handle);
        });
    };

    Sha256 sha;
    bool ok = sha.Start();
    uint64_t total = 0;
    int last_progress_bucket = -1;
    context.publish_progress(manifest.task_no, 0, "downloading", "正在流式下载并写入被动分区", false);

    while (ok && total < manifest.file_size) {
        if (!context.config_service.IsVoiceConfigCurrent(cloud)) {
            ok = false;
            break;
        }
        const int to_read = static_cast<int>(
            std::min<uint64_t>(kDirectAbOtaChunkBytes, manifest.file_size - total));
        const int read = (total > 0 && FailResource(ResourceFailure::kOtaDownloadRead))
                             ? -1
                             : esp_http_client_read(client,
                                                    reinterpret_cast<char*>(chunk_buffer.get()),
                                                    to_read);
        if (read <= 0) {
            ok = false;
            break;
        }
        if (!sha.Update(chunk_buffer.get(), static_cast<size_t>(read))) {
            ok = false;
            break;
        }
        esp_err_t write_err = ESP_FAIL;
        const bool ran_write = context.internal_work.RunWithInternalStack([&]() {
            write_err = esp_ota_write(ota_handle, chunk_buffer.get(), static_cast<size_t>(read));
        });
        if (!ran_write || write_err != ESP_OK) {
            ESP_LOGE(TAG, "Direct A/B esp_ota_write failed at offset %llu: %s",
                     static_cast<unsigned long long>(total), esp_err_to_name(write_err));
            ok = false;
            break;
        }
        total += static_cast<uint64_t>(read);
        const int progress = static_cast<int>((total * 90) / manifest.file_size);
        if (progress / 5 != last_progress_bucket) {
            last_progress_bucket = progress / 5;
            context.publish_progress(manifest.task_no, progress, "downloading",
                                     "正在流式下载并写入被动分区", false);
        }
    }

    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    if (!ok || !context.config_service.IsVoiceConfigCurrent(cloud) || total != manifest.file_size) {
        abort_ota();
        error_code = "DOWNLOAD_FAILED";
        error_detail = "固件流式下载或 Flash 写入中断";
        return false;
    }

    context.publish_progress(manifest.task_no, 95, "verifying", "正在校验 SHA-256 摘要与镜像格式", false);
    std::array<unsigned char, 32> digest = {};
    if (!sha.Finish(digest) || Sha256ToHex(digest) != manifest.checksum_value) {
        ESP_LOGE(TAG, "Direct A/B SHA-256 mismatch before esp_ota_end for task %s",
                 manifest.task_no.c_str());
        abort_ota();
        error_code = "CHECKSUM_MISMATCH";
        error_detail = "固件大小或 SHA-256 校验失败";
        return false;
    }

    esp_err_t end_err = ESP_FAIL;
    const bool ran_end = context.internal_work.RunWithInternalStack([&]() {
        end_err = esp_ota_end(ota_handle);
    });
    if (!ran_end || end_err != ESP_OK) {
        ESP_LOGE(TAG, "Direct A/B esp_ota_end failed: %s", esp_err_to_name(end_err));
        error_code = "IMAGE_VALIDATE_FAILED";
        error_detail = "ESP 固件镜像校验失败";
        return false;
    }

    DirectAbOtaRecord booting;
    booting.phase = DirectAbOtaPhase::kBootingNew;
    booting.task_no = manifest.task_no;
    booting.target_version = manifest.version;
    booting.target_subtype = passive_partition->subtype;
    booting.target_address = passive_partition->address;
    booting.detail = "新固件已写入被动分区，等待重启验证";

    bool state_saved = false;
    context.internal_work.RunWithInternalStack([&]() {
        state_saved = SaveDirectAbOtaRecord(booting);
    });
    if (!state_saved) {
        error_code = "STATE_SAVE_FAILED";
        error_detail = "无法保存 Direct A/B OTA 切换状态";
        return false;
    }

    esp_err_t boot_err = ESP_FAIL;
    const bool ran_boot = context.internal_work.RunWithInternalStack([&]() {
        boot_err = esp_ota_set_boot_partition(passive_partition);
    });
    if (!ran_boot || boot_err != ESP_OK) {
        ESP_LOGE(TAG, "Direct A/B esp_ota_set_boot_partition failed: %s", esp_err_to_name(boot_err));
        error_code = "BOOT_SELECT_FAILED";
        error_detail = "无法切换启动分区";
        return false;
    }

    return true;
}

}  // namespace

const char* DirectAbOtaPhaseName(DirectAbOtaPhase phase) {
    switch (phase) {
        case DirectAbOtaPhase::kIdle:
            return "idle";
        case DirectAbOtaPhase::kBootingNew:
            return "booting_new";
        case DirectAbOtaPhase::kConfirmed:
            return "confirmed";
        case DirectAbOtaPhase::kRollbackFailed:
            return "rollback_failed";
        case DirectAbOtaPhase::kFailed:
            return "failed";
        case DirectAbOtaPhase::kReportAcknowledged:
            return "report_acknowledged";
    }
    return "idle";
}

OtaUpdateLoadResult LoadDirectAbOtaRecordStatus(DirectAbOtaRecord& record) {
    nvs_handle_t handle = 0;
    const esp_err_t open_err = nvs_open(kDirectAbOtaNvsNamespace, NVS_READONLY, &handle);
    if (open_err == ESP_ERR_NVS_NOT_FOUND) {
        record = {};
        return OtaUpdateLoadResult::kEmpty;
    }
    if (open_err != ESP_OK) {
        record = {};
        return OtaUpdateLoadResult::kError;
    }

    const AbSlotRead slot_a = ReadAbSlot(handle, kSlotAKey);
    const AbSlotRead slot_b = ReadAbSlot(handle, kSlotBKey);
    nvs_close(handle);

    if (slot_a.status == AbSlotStatus::kError || slot_b.status == AbSlotStatus::kError) {
        record = {};
        return OtaUpdateLoadResult::kError;
    }

    const AbSlotRead* selected = nullptr;
    if (slot_a.status == AbSlotStatus::kValid) {
        selected = &slot_a;
    }
    if (slot_b.status == AbSlotStatus::kValid &&
        (selected == nullptr || IsNewerGeneration(slot_b.generation, selected->generation))) {
        selected = &slot_b;
    }
    if (selected != nullptr) {
        record = selected->record;
        return record.phase == DirectAbOtaPhase::kIdle ? OtaUpdateLoadResult::kEmpty
                                                       : OtaUpdateLoadResult::kValid;
    }

    record = {};
    if (slot_a.status == AbSlotStatus::kCorrupt || slot_b.status == AbSlotStatus::kCorrupt) {
        return OtaUpdateLoadResult::kCorrupt;
    }
    return OtaUpdateLoadResult::kEmpty;
}

bool SaveDirectAbOtaRecord(const DirectAbOtaRecord& record) {
    nvs_handle_t handle = 0;
    if (nvs_open(kDirectAbOtaNvsNamespace, NVS_READWRITE, &handle) != ESP_OK) {
        return false;
    }

    const AbSlotRead slot_a = ReadAbSlot(handle, kSlotAKey);
    const AbSlotRead slot_b = ReadAbSlot(handle, kSlotBKey);
    if (slot_a.status == AbSlotStatus::kError || slot_b.status == AbSlotStatus::kError ||
        ((slot_a.status == AbSlotStatus::kCorrupt || slot_b.status == AbSlotStatus::kCorrupt) &&
         slot_a.status != AbSlotStatus::kValid && slot_b.status != AbSlotStatus::kValid)) {
        nvs_close(handle);
        return false;
    }

    uint32_t latest_generation = 0;
    bool has_generation = false;
    if (slot_a.status == AbSlotStatus::kValid) {
        latest_generation = slot_a.generation;
        has_generation = true;
    }
    if (slot_b.status == AbSlotStatus::kValid &&
        (!has_generation || IsNewerGeneration(slot_b.generation, latest_generation))) {
        latest_generation = slot_b.generation;
        has_generation = true;
    }

    const char* target_key = kSlotAKey;
    if (slot_a.status == AbSlotStatus::kValid && slot_b.status != AbSlotStatus::kValid) {
        target_key = kSlotBKey;
    } else if (slot_a.status == AbSlotStatus::kValid && slot_b.status == AbSlotStatus::kValid) {
        target_key = IsNewerGeneration(slot_a.generation, slot_b.generation) ? kSlotBKey
                                                                             : kSlotAKey;
    }

    PersistedDirectAbRecord persisted = {};
    const uint32_t next_generation = has_generation ? latest_generation + 1 : 1;
    const bool encoded = EncodeDirectAbBlob(record, next_generation, persisted);
    bool saved = encoded &&
                 nvs_set_blob(handle, target_key, &persisted, sizeof(persisted)) == ESP_OK;
    if (saved) {
        saved = nvs_commit(handle) == ESP_OK;
    }
    nvs_close(handle);
    return saved;
}

bool ClearDirectAbOtaRecord() {
    return SaveDirectAbOtaRecord({});
}

bool VerifyDirectAbOtaSignature(const OtaUpdateRecord& signed_record,
                                const std::string& signature_hex,
                                const BoardIdentity& identity,
                                bool allow_default_slot_fallback) {
    const std::string product_key =
        (identity.product_key != nullptr && identity.product_key[0] != '\0')
            ? identity.product_key
            : kOtaDefaultProductKey;
    const std::string target_slot =
        (identity.ota_target_slot != nullptr && identity.ota_target_slot[0] != '\0')
            ? identity.ota_target_slot
            : kOtaDirectAbTargetSlot;
    if (VerifyOtaSignature(signed_record, signature_hex, product_key, target_slot)) {
        return true;
    }
    if (allow_default_slot_fallback && target_slot != kOtaDefaultTargetSlot) {
        return VerifyOtaSignature(signed_record, signature_hex, product_key, kOtaDefaultTargetSlot);
    }
    return false;
}

void DirectAbFlashOtaBackend::FailTask(const std::string& task_no,
                                       const std::string& target_version,
                                       const std::string& error_code,
                                       const std::string& detail,
                                       DirectAbOtaContext& context) {
    ESP_LOGE(TAG, "Direct A/B OTA failed: %s (%s)", detail.c_str(), error_code.c_str());
    context.publish_progress(task_no, 0, "failed", detail, false);

    DirectAbOtaRecord existing;
    OtaUpdateLoadResult load_result = OtaUpdateLoadResult::kError;
    context.internal_work.RunWithInternalStack([&]() {
        load_result = LoadDirectAbOtaRecordStatus(existing);
    });
    const bool can_persist = load_result == OtaUpdateLoadResult::kEmpty ||
                             load_result == OtaUpdateLoadResult::kValid;

    DirectAbOtaRecord failed;
    failed.phase = DirectAbOtaPhase::kFailed;
    failed.task_no = task_no;
    failed.target_version = target_version;
    failed.detail = detail;
    failed.error_code = error_code;

    bool saved = false;
    if (can_persist) {
        context.internal_work.RunWithInternalStack([&]() {
            saved = SaveDirectAbOtaRecord(failed);
        });
    }
    if (saved) {
        context.on_network_ready();
    } else {
        OtaUpdateRecord fallback;
        fallback.task_no = task_no;
        fallback.target_version = target_version;
        fallback.detail = detail;
        fallback.error_code = error_code;
        context.report_unpersisted_until_success(fallback, false);
    }
}

void DirectAbFlashOtaBackend::RunDownloadAndFlash(const std::string& notification_payload,
                                                  DirectAbOtaContext& context) {
    cJSON* notification = cJSON_Parse(notification_payload.c_str());
    if (!cJSON_IsObject(notification)) {
        cJSON_Delete(notification);
        ESP_LOGW(TAG, "Direct A/B OTA notification is not valid JSON");
        return;
    }
    const std::string task_no = JsonString(notification, "taskNo");
    const std::string notification_from_version = JsonString(notification, "fromVersion");
    const std::string target_version = JsonString(notification, "toVersion");
    cJSON_Delete(notification);
    if (task_no.empty()) {
        ESP_LOGW(TAG, "Direct A/B OTA notification does not contain taskNo");
        return;
    }

    DirectAbOtaRecord existing;
    OtaUpdateLoadResult existing_state = OtaUpdateLoadResult::kError;
    context.internal_work.RunWithInternalStack([&]() {
        existing_state = LoadDirectAbOtaRecordStatus(existing);
    });
    if (existing_state == OtaUpdateLoadResult::kCorrupt ||
        existing_state == OtaUpdateLoadResult::kError) {
        ESP_LOGE(TAG, "Refusing Direct A/B OTA because NVS state is unavailable");
        OtaUpdateRecord failed;
        failed.task_no = task_no;
        failed.detail = "设备 Direct A/B OTA 状态不可用";
        failed.error_code = "STATE_CORRUPT";
        context.publish_progress(task_no, 0, "failed", failed.detail, false);
        context.report_unpersisted_until_success(failed, false);
        return;
    }
    if (existing.phase == DirectAbOtaPhase::kReportAcknowledged) {
        bool cleared = false;
        context.internal_work.RunWithInternalStack([&]() {
            cleared = ClearDirectAbOtaRecord();
        });
        if (!cleared) {
            ESP_LOGE(TAG, "Refusing Direct A/B OTA because acknowledged state cannot be cleared");
            return;
        }
        context.stop_retry_timer();
        existing = {};
    }
    if (!existing.task_no.empty() && existing.phase != DirectAbOtaPhase::kIdle) {
        ESP_LOGW(TAG, "Rejecting Direct A/B OTA task %s while task %s is in phase %s",
                 task_no.c_str(), existing.task_no.c_str(),
                 DirectAbOtaPhaseName(existing.phase));
        context.on_network_ready();
        return;
    }

    DeviceCloudConfig config;
    context.internal_work.RunWithInternalStack([&]() {
        context.config_service.Load(config);
    });
    if (!config.has_mqtt_config || config.mqtt_http_base_url.empty() ||
        config.mqtt_password.empty()) {
        FailTask(task_no, target_version, "CONFIG_MISSING", "缺少 Rodak OTA HTTP 配置", context);
        return;
    }

    const esp_app_desc_t* app_desc = esp_app_get_description();
    const std::string running_version = app_desc != nullptr ? app_desc->version : "";
    if ((!notification_from_version.empty() && !running_version.empty() &&
         notification_from_version != running_version) ||
        (!target_version.empty() && !running_version.empty() &&
         target_version == running_version)) {
        FailTask(task_no, target_version, "OTA_CHECK_INVALID",
                 "OTA 通知版本与当前运行固件不匹配", context);
        return;
    }

    const esp_partition_t* running_partition = nullptr;
    const esp_partition_t* passive_partition = nullptr;
    context.internal_work.RunWithInternalStack([&]() {
        running_partition = esp_ota_get_running_partition();
        passive_partition = esp_ota_get_next_update_partition(nullptr);
    });
    if (passive_partition == nullptr || passive_partition == running_partition) {
        FailTask(task_no, target_version, "NO_PASSIVE_PARTITION",
                 "未找到可用的被动 A/B OTA 分区", context);
        return;
    }

    context.publish_progress(task_no, 0, "prepare", "正在申请下载凭证", false);
    std::string ticket_id;
    if (!context.prepare_credentials(config) ||
        !context.request_ticket(config, task_no, ticket_id)) {
        FailTask(task_no, target_version, "TICKET_FAILED", "无法获取 OTA 下载凭证", context);
        return;
    }

    DirectAbOtaManifest manifest;
    if (!context.prepare_credentials(config) ||
        !context.request_manifest(config, task_no, ticket_id, manifest)) {
        FailTask(task_no, target_version, "MANIFEST_FAILED", "无法获取 OTA manifest", context);
        return;
    }

    if (manifest.manifest_version != kOtaManifestVersion ||
        manifest.task_no != task_no || manifest.version.empty() ||
        (!target_version.empty() && manifest.version != target_version) ||
        manifest.url.empty() || manifest.file_size == 0 ||
        manifest.checksum_type != "sha256" || manifest.checksum_value.size() != 64 ||
        manifest.signature_type != kOtaSignatureAlgorithm ||
        !IsValidOtaSignatureHex(manifest.signature_value)) {
        FailTask(task_no, target_version, "MANIFEST_INVALID",
                 "OTA manifest 字段不完整或校验算法不受支持", context);
        return;
    }
    if (task_no.size() > kOtaTaskNoMaxBytes ||
        manifest.version.size() > kOtaVersionMaxBytes) {
        FailTask(task_no, manifest.version, "MANIFEST_TOO_LONG",
                 "OTA 任务号或版本字符串超过设备上限", context);
        return;
    }

    const BoardIdentity board_identity = context.config_service.EffectiveBoardIdentity();
    OtaUpdateRecord signed_record;
    signed_record.task_no = task_no;
    signed_record.target_version = manifest.version;
    signed_record.pending_size = manifest.file_size;
    signed_record.pending_sha256 = manifest.checksum_value;
    ESP_LOGI(TAG, "%s", OtaTrustMarker());
    if (!VerifyDirectAbOtaSignature(signed_record, manifest.signature_value, board_identity,
                                    context.allow_default_slot_signature)) {
        FailTask(task_no, manifest.version, "SIGNATURE_INVALID",
                 "OTA signature verification failed", context);
        return;
    }

    if (manifest.file_size > passive_partition->size) {
        FailTask(task_no, manifest.version, "IMAGE_TOO_LARGE",
                 "固件大小超过被动 A/B OTA 分区容量", context);
        return;
    }

    ESP_LOGI(TAG, "Direct A/B OTA manifest verified: task=%s version=%s size=%llu slot=%s",
             task_no.c_str(), manifest.version.c_str(),
             static_cast<unsigned long long>(manifest.file_size),
             passive_partition->label != nullptr ? passive_partition->label : "ota_x");

    std::string flash_error_code;
    std::string flash_error_detail;
    if (!context.prepare_credentials(config) ||
        !StreamAndFlashPassivePartition(manifest, config, passive_partition, context,
                                        flash_error_code, flash_error_detail)) {
        FailTask(task_no, manifest.version,
                 flash_error_code.empty() ? "DOWNLOAD_FAILED" : flash_error_code,
                 flash_error_detail.empty() ? "固件下载或写入被动分区失败" : flash_error_detail,
                 context);
        return;
    }

    (void)context.publish_progress(task_no, 100, "staged",
                                   "固件已写入被动分区并校验通过，即将重启", true);
    context.stop_retry_timer();
    vTaskDelay(pdMS_TO_TICKS(200));
    esp_restart();
}

DirectAbBootConfirmOutcome DirectAbFlashOtaBackend::ConfirmRunningImage(
    InternalWorkSlot& internal_work) {
    const esp_partition_t* running = nullptr;
    esp_ota_img_states_t partition_state = ESP_OTA_IMG_UNDEFINED;
    esp_err_t state_err = ESP_FAIL;
    DirectAbOtaRecord record;
    OtaUpdateLoadResult load_result = OtaUpdateLoadResult::kError;

    const bool ran_probe = internal_work.RunWithInternalStack([&]() {
        running = esp_ota_get_running_partition();
        if (running != nullptr) {
            state_err = esp_ota_get_state_partition(running, &partition_state);
        }
        load_result = LoadDirectAbOtaRecordStatus(record);
    });
    if (!ran_probe) {
        return DirectAbBootConfirmOutcome::kRetryableFailure;
    }
    if (running == nullptr) {
        ESP_LOGE(TAG, "Cannot confirm Direct A/B boot: running partition is null");
        return DirectAbBootConfirmOutcome::kTerminalFailure;
    }
    if (load_result == OtaUpdateLoadResult::kCorrupt) {
        ESP_LOGE(TAG, "Cannot confirm Direct A/B boot: ota_ab NVS record is corrupt");
        return DirectAbBootConfirmOutcome::kTerminalFailure;
    }
    if (load_result == OtaUpdateLoadResult::kError) {
        ESP_LOGE(TAG, "Cannot confirm Direct A/B boot: ota_ab NVS is unavailable");
        return DirectAbBootConfirmOutcome::kRetryableFailure;
    }

    if (state_err == ESP_OK && partition_state == ESP_OTA_IMG_PENDING_VERIFY) {
        ESP_LOGI(TAG, "Direct A/B running partition %s is PENDING_VERIFY; cancelling rollback",
                 running->label != nullptr ? running->label : "app");
    }

    esp_err_t mark_err = ESP_FAIL;
    const bool ran_mark = internal_work.RunWithInternalStack([&]() {
        mark_err = esp_ota_mark_app_valid_cancel_rollback();
    });
    if (!ran_mark || mark_err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to mark running Direct A/B image valid: %s",
                 esp_err_to_name(mark_err));
        return DirectAbBootConfirmOutcome::kRetryableFailure;
    }

    if (load_result == OtaUpdateLoadResult::kValid &&
        record.phase == DirectAbOtaPhase::kBootingNew) {
        const bool booted_target =
            running->subtype == record.target_subtype &&
            (record.target_address == 0 || running->address == record.target_address);
        if (booted_target) {
            record.phase = DirectAbOtaPhase::kConfirmed;
            record.detail = "新固件已通过本地启动确认，等待联网确认";
            record.error_code.clear();
        } else {
            ESP_LOGW(TAG,
                     "Bootloader rollback detected for task %s (running subtype=%d, target=%d)",
                     record.task_no.c_str(), running->subtype,
                     static_cast<int>(record.target_subtype));
            record.phase = DirectAbOtaPhase::kRollbackFailed;
            record.detail = "新固件启动失败，上一版本已恢复";
            record.error_code = "BOOT_ROLLBACK";
        }
        bool saved = false;
        internal_work.RunWithInternalStack([&]() {
            saved = SaveDirectAbOtaRecord(record);
        });
        if (!saved) {
            ESP_LOGE(TAG, "Failed to persist Direct A/B boot confirmation state");
            return DirectAbBootConfirmOutcome::kRetryableFailure;
        }
    }

    return DirectAbBootConfirmOutcome::kSuccess;
}

void DirectAbOtaStagingBackend::StageAndApply(const std::string& notification_payload,
                                              OtaCoreHost& host) {
    DirectAbOtaContext ab_context{
        host.CloudConfig(),
        host.InternalWork(),
        [&host](DeviceCloudConfig& cloud) { return host.PrepareHttpCredentials(cloud); },
        [&host](const DeviceCloudConfig& cloud, const std::string& task_no,
                std::string& ticket_id) {
            return host.RequestTicket(cloud, task_no, ticket_id);
        },
        [&host](const DeviceCloudConfig& cloud, const std::string& task_no,
                const std::string& ticket_id, DirectAbOtaManifest& out_manifest) {
            return host.RequestManifest(cloud, task_no, ticket_id, out_manifest);
        },
        [&host](const std::string& task_no, int percent, const std::string& step_code,
                const std::string& detail, bool wait_for_ack) {
            return host.PublishProgress(task_no, percent, step_code, detail, wait_for_ack);
        },
        [&host](const OtaUpdateRecord& record, bool success) {
            host.ReportResultUntilSuccess(record, success);
        },
        [&host]() { host.NotifyNetworkReady(); },
        [&host]() { host.StopRetryTimer(); },
        allow_default_slot_signature_,
    };
    DirectAbFlashOtaBackend::RunDownloadAndFlash(notification_payload, ab_context);
}

OtaBootConfirmOutcome DirectAbOtaStagingBackend::ConfirmRunningImage(OtaCoreHost& host) {
    return DirectAbFlashOtaBackend::ConfirmRunningImage(host.InternalWork());
}

OtaNetworkReadyAction DirectAbOtaStagingBackend::InspectPendingNetworkWork(
    OtaCoreHost& host, const char*& retry_reason) {
    DirectAbOtaRecord ab_record;
    OtaUpdateLoadResult ab_load = OtaUpdateLoadResult::kError;
    host.InternalWork().RunWithInternalStack([&]() {
        ab_load = LoadDirectAbOtaRecordStatus(ab_record);
    });
    if (ab_load != OtaUpdateLoadResult::kValid) {
        if (ab_load == OtaUpdateLoadResult::kError) {
            retry_reason = "Direct A/B OTA NVS load failure";
            return OtaNetworkReadyAction::kRetryLater;
        }
        return OtaNetworkReadyAction::kIdle;
    }
    if (ab_record.phase == DirectAbOtaPhase::kReportAcknowledged) {
        bool cleared = false;
        host.InternalWork().RunWithInternalStack([&]() {
            cleared = ClearDirectAbOtaRecord();
        });
        if (cleared) {
            host.ClearTaskResultAcknowledged();
            return OtaNetworkReadyAction::kIdle;
        }
        retry_reason = "acknowledged Direct A/B OTA cleanup failure";
        return OtaNetworkReadyAction::kRetryLater;
    }
    if ((ab_record.phase != DirectAbOtaPhase::kConfirmed &&
         ab_record.phase != DirectAbOtaPhase::kRollbackFailed &&
         ab_record.phase != DirectAbOtaPhase::kFailed) ||
        ab_record.task_no.empty()) {
        return OtaNetworkReadyAction::kIdle;
    }
    return OtaNetworkReadyAction::kNeedsReport;
}

bool DirectAbOtaStagingBackend::ReportPendingResult(OtaCoreHost& host) {
    DirectAbOtaRecord ab_record;
    OtaUpdateLoadResult ab_load = OtaUpdateLoadResult::kError;
    host.InternalWork().RunWithInternalStack([&]() {
        ab_load = LoadDirectAbOtaRecordStatus(ab_record);
    });
    if (ab_load == OtaUpdateLoadResult::kEmpty) {
        return true;
    }
    if (ab_load == OtaUpdateLoadResult::kError) {
        return false;
    }
    if (ab_load == OtaUpdateLoadResult::kCorrupt) {
        ESP_LOGE(TAG, "Cannot report Direct A/B OTA result because NVS record is corrupt");
        return true;
    }

    const auto clear_ab = [&]() {
        bool cleared = false;
        host.InternalWork().RunWithInternalStack([&]() {
            cleared = ClearDirectAbOtaRecord();
        });
        if (!cleared) {
            ESP_LOGE(TAG, "Failed to clear acknowledged Direct A/B OTA result");
            return false;
        }
        host.ClearTaskResultAcknowledged();
        return true;
    };

    if (ab_record.phase == DirectAbOtaPhase::kReportAcknowledged) {
        return clear_ab();
    }
    if (ab_record.phase != DirectAbOtaPhase::kConfirmed &&
        ab_record.phase != DirectAbOtaPhase::kRollbackFailed &&
        ab_record.phase != DirectAbOtaPhase::kFailed) {
        return true;
    }

    const bool success = ab_record.phase == DirectAbOtaPhase::kConfirmed;
    if (success && ab_record.detail.empty()) {
        ab_record.detail = "新固件已通过启动与联网确认";
    }

    OtaUpdateRecord report_record;
    report_record.task_no = ab_record.task_no;
    report_record.target_version = ab_record.target_version;
    report_record.detail = ab_record.detail;
    report_record.error_code = ab_record.error_code;

    if (!host.IsTaskResultAcknowledged(ab_record.task_no)) {
        const OtaReportHttpOutcome outcome = host.ReportResultHttp(report_record, success);
        if (outcome == OtaReportHttpOutcome::kRetryableFailure) {
            return false;
        }
        if (outcome == OtaReportHttpOutcome::kTerminalFailure) {
            ESP_LOGE(TAG, "Rodak rejected Direct A/B OTA result for task %s; clearing local task",
                     ab_record.task_no.c_str());
            host.PublishProgress(ab_record.task_no, 0, "result_rejected",
                                 "Rodak 已拒绝 OTA 结果，本地任务已结束");
        } else {
            host.PublishProgress(ab_record.task_no, success ? 100 : 0,
                                 success ? "success" : "failed", ab_record.detail);
        }
        host.MarkTaskResultAcknowledged(ab_record.task_no);
    }

    ab_record.phase = DirectAbOtaPhase::kReportAcknowledged;
    bool ack_saved = false;
    host.InternalWork().RunWithInternalStack([&]() {
        ack_saved = SaveDirectAbOtaRecord(ab_record);
    });
    if (!ack_saved) {
        ESP_LOGE(TAG, "Failed to persist Direct A/B OTA result acknowledgement");
        return false;
    }
    return clear_ab();
}

}  // namespace rodakos
