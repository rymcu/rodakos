#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

// Core ESP-IDF / FreeRTOS types required by ota_update_service.cc and rodak_ota_state.cc
using esp_err_t = int;
using nvs_handle_t = uint32_t;
using BaseType_t = int;
using UBaseType_t = unsigned int;
using TickType_t = uint32_t;

struct HostTaskControlBlock;
using TaskHandle_t = HostTaskControlBlock*;
struct HostTimerControlBlock;
using TimerHandle_t = HostTimerControlBlock*;
using StaticTimer_t = int;
using TaskFunction_t = void (*)(void*);
using TimerCallbackFunction_t = void (*)(TimerHandle_t);

inline constexpr esp_err_t ESP_OK = 0;
inline constexpr esp_err_t ESP_FAIL = -1;
inline constexpr esp_err_t ESP_ERR_NOT_FOUND = 0x105;
inline constexpr esp_err_t ESP_ERR_NVS_NOT_FOUND = 0x1102;
inline constexpr int NVS_READONLY = 0;
inline constexpr int NVS_READWRITE = 1;
inline constexpr BaseType_t pdFALSE = 0;
inline constexpr BaseType_t pdTRUE = 1;
inline constexpr BaseType_t pdFAIL = 0;
inline constexpr BaseType_t pdPASS = 1;
inline constexpr TickType_t portMAX_DELAY = 0xffffffffu;
inline constexpr uint32_t MALLOC_CAP_SPIRAM = 1u << 0;
inline constexpr uint32_t MALLOC_CAP_8BIT = 1u << 1;

inline constexpr TickType_t pdMS_TO_TICKS(uint32_t ms) { return ms; }

#define ESP_LOGI(tag, ...) ((void)0)
#define ESP_LOGW(tag, ...) ((void)0)
#define ESP_LOGE(tag, ...) ((void)0)

inline constexpr int ESP_PARTITION_TYPE_APP = 0;
inline constexpr int ESP_PARTITION_SUBTYPE_APP_FACTORY = 0;
inline constexpr int ESP_PARTITION_SUBTYPE_APP_OTA_0 = 16;
inline constexpr int ESP_PARTITION_SUBTYPE_APP_OTA_1 = 17;

using esp_ota_handle_t = uint32_t;
inline constexpr size_t OTA_SIZE_UNKNOWN = 0xffffffffU;
inline constexpr size_t OTA_WITH_SEQUENTIAL_WRITES = 0xfffffffeU;

enum esp_ota_img_states_t : uint32_t {
    ESP_OTA_IMG_NEW = 0x0U,
    ESP_OTA_IMG_PENDING_VERIFY = 0x1U,
    ESP_OTA_IMG_VALID = 0x2U,
    ESP_OTA_IMG_INVALID = 0x3U,
    ESP_OTA_IMG_ABORTED = 0x4U,
    ESP_OTA_IMG_UNDEFINED = 0xffffffffU,
};

struct esp_partition_t {
    uint32_t address = 0;
    uint32_t size = 0;
    int subtype = 0;
    const char* label = "";
};

struct esp_partition_pos_t {
    uint32_t offset = 0;
    uint32_t size = 0;
};

struct esp_image_metadata_t {
    uint32_t image_len = 0;
};

struct esp_app_desc_t {
    char version[32] = "1.0.0-host";
};

enum esp_http_client_method_t {
    HTTP_METHOD_GET = 0,
    HTTP_METHOD_POST = 1,
};

struct esp_http_client_config_t {
    const char* url = nullptr;
    esp_http_client_method_t method = HTTP_METHOD_GET;
    int timeout_ms = 0;
    int buffer_size = 0;
    int buffer_size_tx = 0;
    const char* user_agent = nullptr;
};

struct HostHttpClient;
using esp_http_client_handle_t = HostHttpClient*;

const char* esp_err_to_name(esp_err_t err);
const esp_app_desc_t* esp_app_get_description();
void* esp_cpu_get_sp();
bool esp_ptr_internal(const void* ptr);
size_t heap_caps_get_largest_free_block(uint32_t caps);
const esp_partition_t* esp_partition_find_first(int type, int subtype, const char* label);
esp_err_t esp_partition_read(const esp_partition_t* part, size_t offset, void* dst, size_t size);
esp_err_t esp_image_get_metadata(const esp_partition_pos_t* pos, esp_image_metadata_t* out);
const esp_partition_t* esp_ota_get_running_partition();
const esp_partition_t* esp_ota_get_next_update_partition(const esp_partition_t* start_from);
esp_err_t esp_ota_begin(const esp_partition_t* partition, size_t image_size, esp_ota_handle_t* out_handle);
esp_err_t esp_ota_write(esp_ota_handle_t handle, const void* data, size_t size);
esp_err_t esp_ota_end(esp_ota_handle_t handle);
esp_err_t esp_ota_abort(esp_ota_handle_t handle);
esp_err_t esp_ota_get_state_partition(const esp_partition_t* partition, esp_ota_img_states_t* ota_state);
esp_err_t esp_ota_set_boot_partition(const esp_partition_t* part);
esp_err_t esp_ota_mark_app_valid_cancel_rollback();
void esp_restart();

esp_err_t nvs_open_from_partition(const char* part, const char* ns, int mode, nvs_handle_t* out);
inline esp_err_t nvs_flash_init_partition(const char*) { return ESP_OK; }
inline esp_err_t nvs_flash_erase_partition(const char*) { return ESP_OK; }
esp_err_t nvs_open(const char* ns, int mode, nvs_handle_t* out);
void nvs_close(nvs_handle_t handle);
esp_err_t nvs_get_blob(nvs_handle_t handle, const char* key, void* out, size_t* size);
esp_err_t nvs_set_blob(nvs_handle_t handle, const char* key, const void* val, size_t size);
esp_err_t nvs_commit(nvs_handle_t handle);
esp_err_t nvs_get_str(nvs_handle_t handle, const char* key, char* out, size_t* size);
esp_err_t nvs_set_str(nvs_handle_t handle, const char* key, const char* val);

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t* config);
esp_err_t esp_http_client_set_header(esp_http_client_handle_t client, const char* key, const char* val);
esp_err_t esp_http_client_open(esp_http_client_handle_t client, int write_len);
int esp_http_client_write(esp_http_client_handle_t client, const char* buffer, int len);
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t client);
int esp_http_client_get_status_code(esp_http_client_handle_t client);
int esp_http_client_read(esp_http_client_handle_t client, char* buffer, int len);
int esp_http_client_read_response(esp_http_client_handle_t client, char* buffer, int len);
esp_err_t esp_http_client_close(esp_http_client_handle_t client);
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t client);

BaseType_t xTaskCreate(TaskFunction_t fn, const char* name, uint32_t stack_depth, void* arg,
                       UBaseType_t prio, TaskHandle_t* out_handle);
BaseType_t xTaskCreateWithCaps(TaskFunction_t fn, const char* name, uint32_t stack_depth, void* arg,
                               UBaseType_t prio, TaskHandle_t* out_handle, uint32_t caps);
void vTaskDelete(TaskHandle_t handle);
void vTaskDelay(TickType_t ticks);
TaskHandle_t xTaskGetCurrentTaskHandle();
BaseType_t xTaskNotifyGive(TaskHandle_t task);
uint32_t ulTaskNotifyTake(BaseType_t clear_on_exit, TickType_t ticks_to_wait);
TickType_t xTaskGetTickCount();

TimerHandle_t xTimerCreateStatic(const char* name, TickType_t period_ticks, BaseType_t auto_reload,
                                 void* timer_id, TimerCallbackFunction_t callback,
                                 StaticTimer_t* storage);
void* pvTimerGetTimerID(TimerHandle_t timer);
BaseType_t xTimerReset(TimerHandle_t timer, TickType_t block_time);
BaseType_t xTimerStop(TimerHandle_t timer, TickType_t block_time);
BaseType_t xTimerChangePeriod(TimerHandle_t timer, TickType_t new_period, TickType_t block_time);

namespace rodakos {
class OtaUpdateService;
}

namespace ota_report_host {

struct ScriptedHttpResponse {
    int status_code = 200;
    std::string body = R"({"code":200})";
    esp_err_t open_err = ESP_OK;
};

struct Snapshot {
    int http_post_count = 0;
    int cloud_refresh_count = 0;
    std::vector<TaskHandle_t> cloud_refresh_tasks;
    std::vector<TaskHandle_t> credential_prepare_tasks;
    std::vector<std::string> tasks_created;
    int active_internal_tasks = 0;
    std::map<std::string, int> delay_calls_by_task;
    bool timer_armed = false;
    uint32_t timer_period_ms = 0;
    std::vector<uint32_t> timer_periods_ms;
    int selected_boot_subtype = -1;
    int restart_count = 0;
    int mark_valid_count = 0;
    int ota_begin_count = 0;
    int ota_write_count = 0;
    int ota_end_count = 0;
    int ota_abort_count = 0;
    std::string flashed_bytes;
    std::vector<std::string> http_post_bodies;
    std::vector<std::string> http_urls;
};

void Reset();
void SetRunningPartitionSubtype(int subtype);
void SetPassivePartitionSize(uint32_t size);
void SetRunningPartitionState(esp_ota_img_states_t state);
void SetFailOtaEnd(bool fail);
void SetNvsCommitError(bool fail);
void SetNvsCommitErrorOnce(bool fail);
void SetNvsWriteThenFailOnce(bool fail);
void SetNvsReadError(bool fail);
void SetFailNextTaskCreate(bool fail);
void SetCloudConfigReady(bool ready);
void EnqueueHttpResponse(ScriptedHttpResponse response);
bool FireRetryTimer();
bool WaitForNoActiveTasks(int timeout_ms = 3000);
void DrainAllTasks();
TaskHandle_t StartAppMainPump(rodakos::OtaUpdateService& service);
void StopAppMainPump();
Snapshot GetSnapshot();

// A task identity for a plain std::thread. The handle stays valid until DestroyTask or Reset.
TaskHandle_t CreateTask(const char* name, bool internal_stack);
// Frees the identity at once, as vTaskDelete(nullptr) would, so ASan reports a later use.
void DestroyTask(TaskHandle_t task);
void SetCurrentTask(TaskHandle_t task);
uint32_t PendingNotifications(TaskHandle_t task);
// Called at the start of every xTaskNotifyGive, before the target is touched. The hook can
// wake the target early with RawNotify, which does not re-enter the hook.
void SetNotifyHook(std::function<void(TaskHandle_t)> hook);
void RawNotify(TaskHandle_t task);

}  // namespace ota_report_host
