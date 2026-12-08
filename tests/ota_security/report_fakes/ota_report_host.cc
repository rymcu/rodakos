#include "ota_report_host.h"

#include "phone_os/device_cloud_config.h"
#include "phone_os/ota_update_service.h"
#include "phone_os/server_trust_transport.h"
#include "phone_os/task-retirement.h"

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <thread>

struct HostTaskControlBlock {
    std::string name;
    bool internal_stack = true;
    std::mutex notify_mutex;
    std::condition_variable notify_cv;
    uint32_t notify_count = 0;
};

struct HostTimerControlBlock {
    std::string name;
    void* timer_id = nullptr;
    TimerCallbackFunction_t callback = nullptr;
    uint32_t period_ms = 0;
    bool armed = false;
};

struct HostHttpClient {
    std::string url;
    esp_http_client_method_t method = HTTP_METHOD_GET;
    ota_report_host::ScriptedHttpResponse scripted;
    size_t read_offset = 0;
};

namespace {

struct RestartSignal {};

struct HostState {
    std::mutex mutex;
    std::condition_variable idle_cv;

    // NVS state
    std::map<std::string, std::vector<uint8_t>> nvs_blobs;
    bool nvs_read_error = false;
    bool nvs_commit_error = false;
    bool nvs_commit_error_once = false;
    bool nvs_write_then_fail_once = false;

    // OTA/Partition state
    esp_partition_t app_part{0x2a0000, 0xd50000, ESP_PARTITION_SUBTYPE_APP_OTA_0, "ota_0"};
    esp_partition_t ota1_part{0x1f0000, 0x1d0000, ESP_PARTITION_SUBTYPE_APP_OTA_1, "ota_1"};
    esp_partition_t recovery_part{0x20000, 0x280000, ESP_PARTITION_SUBTYPE_APP_FACTORY, "recovery"};
    int running_subtype = ESP_PARTITION_SUBTYPE_APP_OTA_0;
    esp_ota_img_states_t running_ota_state = ESP_OTA_IMG_VALID;
    bool fail_ota_end = false;
    int selected_boot_subtype = -1;
    int restart_count = 0;
    int mark_valid_count = 0;
    int ota_begin_count = 0;
    int ota_write_count = 0;
    int ota_end_count = 0;
    int ota_abort_count = 0;
    bool ota_session_open = false;
    std::string flashed_bytes;
    std::vector<std::string> http_post_bodies;
    std::vector<std::string> http_urls;

    // Cloud/HTTP state
    bool cloud_ready = true;
    std::deque<ota_report_host::ScriptedHttpResponse> http_responses;
    int http_post_count = 0;
    int cloud_refresh_count = 0;
    std::vector<TaskHandle_t> cloud_refresh_tasks;
    std::vector<TaskHandle_t> credential_prepare_tasks;

    // Task & Timer state
    bool fail_next_task_create = false;
    int active_internal_tasks = 0;
    std::vector<std::string> tasks_created;
    std::map<std::string, int> delay_calls_by_task;
    std::vector<std::thread> spawned_threads;
    std::vector<std::unique_ptr<HostTaskControlBlock>> task_blocks;
    std::unique_ptr<HostTimerControlBlock> timer_block;
    std::vector<uint32_t> timer_periods_ms;
    std::atomic<uint32_t> ticks{1000};

    // Optional app_main pump thread
    std::atomic<bool> pump_stop{false};
    std::thread pump_thread;
    std::unique_ptr<HostTaskControlBlock> pump_tcb;
};

HostState& State() {
    static HostState state;
    return state;
}

HostTaskControlBlock& DefaultMainTcb() {
    static HostTaskControlBlock main_tcb{"test_main", true, {}, {}, 0};
    return main_tcb;
}

thread_local HostTaskControlBlock* tls_current_task = nullptr;

std::mutex notify_hook_mutex;
std::function<void(TaskHandle_t)> notify_hook;

HostTaskControlBlock* CurrentTcb() {
    return tls_current_task != nullptr ? tls_current_task : &DefaultMainTcb();
}

}  // namespace

const char* esp_err_to_name(esp_err_t err) {
    return err == ESP_OK ? "ESP_OK" : "ESP_FAIL";
}

const esp_app_desc_t* esp_app_get_description() {
    static esp_app_desc_t desc;
    return &desc;
}

void* esp_cpu_get_sp() {
    return CurrentTcb()->internal_stack ? reinterpret_cast<void*>(0x3fc90000u) : nullptr;
}

bool esp_ptr_internal(const void* ptr) {
    return ptr != nullptr;
}

size_t heap_caps_get_largest_free_block(uint32_t) {
    return 1024 * 1024;
}

const esp_partition_t* esp_partition_find_first(int, int subtype, const char*) {
    auto& s = State();
    if (subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0) return &s.app_part;
    if (subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1) return &s.ota1_part;
    if (subtype == ESP_PARTITION_SUBTYPE_APP_FACTORY) return &s.recovery_part;
    return nullptr;
}

esp_err_t esp_partition_read(const esp_partition_t*, size_t, void*, size_t) {
    return ESP_FAIL;
}

esp_err_t esp_image_get_metadata(const esp_partition_pos_t*, esp_image_metadata_t* out) {
    if (out != nullptr) out->image_len = 0;
    return ESP_FAIL;
}

const esp_partition_t* esp_ota_get_running_partition() {
    auto& s = State();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.running_subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1) return &s.ota1_part;
    if (s.running_subtype == ESP_PARTITION_SUBTYPE_APP_FACTORY) return &s.recovery_part;
    return &s.app_part;
}

const esp_partition_t* esp_ota_get_next_update_partition(const esp_partition_t*) {
    auto& s = State();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.running_subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0 ? &s.ota1_part : &s.app_part;
}

esp_err_t esp_ota_begin(const esp_partition_t* partition, size_t, esp_ota_handle_t* out_handle) {
    if (partition == nullptr || out_handle == nullptr) return ESP_FAIL;
    std::lock_guard<std::mutex> lock(State().mutex);
    ++State().ota_begin_count;
    State().flashed_bytes.clear();
    State().ota_session_open = true;
    *out_handle = 1;
    return ESP_OK;
}

esp_err_t esp_ota_write(esp_ota_handle_t handle, const void* data, size_t size) {
    if (handle != 1 || (data == nullptr && size != 0)) return ESP_FAIL;
    std::lock_guard<std::mutex> lock(State().mutex);
    if (!State().ota_session_open) return ESP_FAIL;
    ++State().ota_write_count;
    State().flashed_bytes.append(static_cast<const char*>(data), size);
    return ESP_OK;
}

esp_err_t esp_ota_end(esp_ota_handle_t handle) {
    if (handle != 1) return ESP_FAIL;
    std::lock_guard<std::mutex> lock(State().mutex);
    if (!State().ota_session_open) return ESP_FAIL;
    State().ota_session_open = false;
    ++State().ota_end_count;
    return State().fail_ota_end ? ESP_FAIL : ESP_OK;
}

esp_err_t esp_ota_abort(esp_ota_handle_t handle) {
    if (handle != 1) return ESP_FAIL;
    std::lock_guard<std::mutex> lock(State().mutex);
    State().ota_session_open = false;
    ++State().ota_abort_count;
    return ESP_OK;
}

esp_err_t esp_ota_get_state_partition(const esp_partition_t* partition, esp_ota_img_states_t* ota_state) {
    if (partition == nullptr || ota_state == nullptr) return ESP_FAIL;
    std::lock_guard<std::mutex> lock(State().mutex);
    *ota_state = State().running_ota_state;
    return ESP_OK;
}

esp_err_t esp_ota_set_boot_partition(const esp_partition_t* part) {
    if (part == nullptr) return ESP_FAIL;
    std::lock_guard<std::mutex> lock(State().mutex);
    State().selected_boot_subtype = part->subtype;
    return ESP_OK;
}

esp_err_t esp_ota_mark_app_valid_cancel_rollback() {
    std::lock_guard<std::mutex> lock(State().mutex);
    ++State().mark_valid_count;
    State().running_ota_state = ESP_OTA_IMG_VALID;
    return ESP_OK;
}

void esp_restart() {
    {
        std::lock_guard<std::mutex> lock(State().mutex);
        ++State().restart_count;
    }
    throw RestartSignal{};
}

esp_err_t nvs_open_from_partition(const char*, const char*, int, nvs_handle_t* out) {
    if (out != nullptr) *out = 1;
    return ESP_OK;
}

esp_err_t nvs_open(const char*, int, nvs_handle_t* out) {
    if (out != nullptr) *out = 1;
    return ESP_OK;
}

void nvs_close(nvs_handle_t) {}

esp_err_t nvs_get_blob(nvs_handle_t, const char* key, void* out, size_t* size) {
    std::lock_guard<std::mutex> lock(State().mutex);
    if (State().nvs_read_error) return ESP_FAIL;
    auto it = State().nvs_blobs.find(key);
    if (it == State().nvs_blobs.end()) return ESP_ERR_NVS_NOT_FOUND;
    if (out != nullptr && *size < it->second.size()) return ESP_FAIL;
    if (out != nullptr) std::memcpy(out, it->second.data(), it->second.size());
    *size = it->second.size();
    return ESP_OK;
}

esp_err_t nvs_set_blob(nvs_handle_t, const char* key, const void* val, size_t size) {
    std::lock_guard<std::mutex> lock(State().mutex);
    const auto* bytes = static_cast<const uint8_t*>(val);
    State().nvs_blobs[key].assign(bytes, bytes + size);
    if (State().nvs_write_then_fail_once) {
        State().nvs_write_then_fail_once = false;
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t) {
    std::lock_guard<std::mutex> lock(State().mutex);
    if (State().nvs_commit_error) return ESP_FAIL;
    if (State().nvs_commit_error_once) {
        State().nvs_commit_error_once = false;
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t nvs_get_str(nvs_handle_t h, const char* key, char* out, size_t* size) {
    return nvs_get_blob(h, key, out, size);
}

esp_err_t nvs_set_str(nvs_handle_t h, const char* key, const char* val) {
    return nvs_set_blob(h, key, val, std::strlen(val) + 1);
}

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t* config) {
    auto* client = new HostHttpClient();
    if (config != nullptr) {
        if (config->url != nullptr) client->url = config->url;
        client->method = config->method;
    }
    return client;
}

esp_err_t esp_http_client_set_header(esp_http_client_handle_t, const char*, const char*) {
    return ESP_OK;
}

esp_err_t esp_http_client_open(esp_http_client_handle_t client, int) {
    std::lock_guard<std::mutex> lock(State().mutex);
    State().http_urls.push_back(client->url);
    if (client->method == HTTP_METHOD_POST) {
        ++State().http_post_count;
    }
    if (!State().http_responses.empty()) {
        client->scripted = std::move(State().http_responses.front());
        State().http_responses.pop_front();
    } else {
        client->scripted = {503, R"({"code":503})", ESP_OK};
    }
    return client->scripted.open_err;
}

int esp_http_client_write(esp_http_client_handle_t, const char* buffer, int len) {
    if (buffer != nullptr && len > 0) {
        std::lock_guard<std::mutex> lock(State().mutex);
        State().http_post_bodies.emplace_back(buffer, static_cast<size_t>(len));
    }
    return len;
}

int64_t esp_http_client_fetch_headers(esp_http_client_handle_t client) {
    return static_cast<int64_t>(client->scripted.body.size());
}

int esp_http_client_get_status_code(esp_http_client_handle_t client) {
    return client->scripted.status_code;
}

int esp_http_client_read(esp_http_client_handle_t client, char* buffer, int len) {
    if (client->read_offset >= client->scripted.body.size()) return 0;
    const size_t avail = client->scripted.body.size() - client->read_offset;
    const size_t n = std::min(avail, static_cast<size_t>(len));
    std::memcpy(buffer, client->scripted.body.data() + client->read_offset, n);
    client->read_offset += n;
    return static_cast<int>(n);
}

int esp_http_client_read_response(esp_http_client_handle_t client, char* buffer, int len) {
    return esp_http_client_read(client, buffer, len);
}

esp_err_t esp_http_client_close(esp_http_client_handle_t) { return ESP_OK; }
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t client) {
    delete client;
    return ESP_OK;
}

static BaseType_t SpawnTask(TaskFunction_t fn, const char* name, void* arg,
                            TaskHandle_t* out_handle, bool internal_stack) {
    std::unique_lock<std::mutex> lock(State().mutex);
    if (State().fail_next_task_create) {
        State().fail_next_task_create = false;
        return pdFAIL;
    }
    auto tcb = std::make_unique<HostTaskControlBlock>();
    tcb->name = name != nullptr ? name : "unnamed";
    tcb->internal_stack = internal_stack;
    HostTaskControlBlock* raw_tcb = tcb.get();
    State().task_blocks.push_back(std::move(tcb));
    State().tasks_created.push_back(raw_tcb->name);
    if (internal_stack) {
        ++State().active_internal_tasks;
    }
    if (out_handle != nullptr) *out_handle = raw_tcb;

    State().spawned_threads.emplace_back([fn, arg, raw_tcb, internal_stack]() {
        tls_current_task = raw_tcb;
        try {
            fn(arg);
        } catch (const RestartSignal&) {
        }
        tls_current_task = nullptr;
        std::lock_guard<std::mutex> exit_lock(State().mutex);
        if (internal_stack) {
            --State().active_internal_tasks;
        }
        State().idle_cv.notify_all();
    });
    return pdPASS;
}

BaseType_t xTaskCreate(TaskFunction_t fn, const char* name, uint32_t, void* arg,
                       UBaseType_t, TaskHandle_t* out_handle) {
    return SpawnTask(fn, name, arg, out_handle, true);
}

BaseType_t xTaskCreateWithCaps(TaskFunction_t fn, const char* name, uint32_t, void* arg,
                               UBaseType_t, TaskHandle_t* out_handle, uint32_t caps) {
    const bool internal = (caps & MALLOC_CAP_SPIRAM) == 0;
    return SpawnTask(fn, name, arg, out_handle, internal);
}

void vTaskDelete(TaskHandle_t) {}

void vTaskDelay(TickType_t ticks) {
    {
        std::lock_guard<std::mutex> lock(State().mutex);
        ++State().delay_calls_by_task[CurrentTcb()->name];
    }
    State().ticks.fetch_add(ticks);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

TaskHandle_t xTaskGetCurrentTaskHandle() {
    return CurrentTcb();
}

BaseType_t xTaskNotifyGive(TaskHandle_t task) {
    if (task == nullptr) return pdFALSE;
    std::function<void(TaskHandle_t)> hook;
    {
        std::lock_guard<std::mutex> lock(notify_hook_mutex);
        hook = notify_hook;
    }
    if (hook) hook(task);
    {
        std::lock_guard<std::mutex> lock(task->notify_mutex);
        ++task->notify_count;
    }
    task->notify_cv.notify_one();
    return pdTRUE;
}

uint32_t ulTaskNotifyTake(BaseType_t clear_on_exit, TickType_t ticks_to_wait) {
    auto* task = CurrentTcb();
    std::unique_lock<std::mutex> lock(task->notify_mutex);
    if (ticks_to_wait == portMAX_DELAY) {
        task->notify_cv.wait(lock, [&]() { return task->notify_count > 0; });
    } else {
        task->notify_cv.wait_for(lock, std::chrono::milliseconds(ticks_to_wait),
                                 [&]() { return task->notify_count > 0; });
    }
    const uint32_t count = task->notify_count;
    if (count > 0) {
        task->notify_count = clear_on_exit ? 0 : (count - 1);
    }
    return count;
}

TickType_t xTaskGetTickCount() {
    return State().ticks.load();
}

TimerHandle_t xTimerCreateStatic(const char* name, TickType_t period_ticks, BaseType_t,
                                 void* timer_id, TimerCallbackFunction_t callback,
                                 StaticTimer_t*) {
    std::lock_guard<std::mutex> lock(State().mutex);
    auto timer = std::make_unique<HostTimerControlBlock>();
    timer->name = name != nullptr ? name : "";
    timer->timer_id = timer_id;
    timer->callback = callback;
    timer->period_ms = period_ticks;
    timer->armed = false;
    TimerHandle_t raw = timer.get();
    State().timer_block = std::move(timer);
    return raw;
}

void* pvTimerGetTimerID(TimerHandle_t timer) {
    return timer != nullptr ? timer->timer_id : nullptr;
}

BaseType_t xTimerReset(TimerHandle_t timer, TickType_t) {
    if (timer == nullptr) return pdFAIL;
    std::lock_guard<std::mutex> lock(State().mutex);
    timer->armed = true;
    State().timer_periods_ms.push_back(timer->period_ms);
    return pdPASS;
}

BaseType_t xTimerStop(TimerHandle_t timer, TickType_t) {
    if (timer == nullptr) return pdFAIL;
    std::lock_guard<std::mutex> lock(State().mutex);
    timer->armed = false;
    return pdPASS;
}

BaseType_t xTimerChangePeriod(TimerHandle_t timer, TickType_t new_period, TickType_t) {
    if (timer == nullptr || new_period == 0) return pdFAIL;
    std::lock_guard<std::mutex> lock(State().mutex);
    timer->period_ms = new_period;
    timer->armed = true;
    State().timer_periods_ms.push_back(timer->period_ms);
    return pdPASS;
}

namespace rodakos {

bool ConfigureServerTrustHttp(const DeviceCloudConfig&, const std::string&,
                              esp_http_client_config_t&, std::string*) {
    return true;
}

bool ConfigureServerTrustHttpHost(const DeviceCloudConfig&, const std::string&,
                                  esp_http_client_handle_t) {
    return true;
}

bool DeviceCloudConfigService::Load(DeviceCloudConfig& config) {
    std::lock_guard<std::mutex> lock(State().mutex);
    config = {};
    if (!State().cloud_ready) {
        return false;
    }
    config.has_mqtt_config = true;
    config.mqtt_http_base_url = "https://api.rodak.local";
    config.mqtt_password = "bearer-token";
    config.aiot_access_token = "bearer-token";
    return true;
}

bool DeviceCloudConfigService::PrepareVoiceConfig(DeviceCloudConfig& config,
                                                  const std::function<bool()>&,
                                                  CloudDiagnosticCode*) {
    {
        std::lock_guard<std::mutex> lock(State().mutex);
        State().credential_prepare_tasks.push_back(xTaskGetCurrentTaskHandle());
    }
    return Load(config);
}

void DeviceCloudConfigService::InvalidateAccessTokenFreshness(const std::string&) {}

bool DeviceCloudConfigService::Refresh(DeviceCloudConfig& config) {
    {
        std::lock_guard<std::mutex> lock(State().mutex);
        ++State().cloud_refresh_count;
        State().cloud_refresh_tasks.push_back(xTaskGetCurrentTaskHandle());
    }
    return Load(config);
}

bool DeviceCloudConfigService::IsVoiceConfigCurrent(const DeviceCloudConfig&) const {
    return true;
}

std::string DeviceCloudConfigService::GetDeviceKey() {
    return "00:11:22:33:44:55";
}

void DeviceCloudConfigService::SetBoardIdentityOverride(const BoardIdentity* identity) {
    board_identity_override_ = identity;
}

BoardIdentity DeviceCloudConfigService::EffectiveBoardIdentity() const {
    return board_identity_override_ != nullptr ? *board_identity_override_ : CurrentBoardIdentity();
}

// Minimal stubs for TaskRetirement symbols referenced by OtaUpdateService constructor/DownloadTask.
TaskRetirementOwner::TaskRetirementOwner() = default;
TaskRetirementOwner::~TaskRetirementOwner() = default;
void TaskRetirementOwner::Close() { closed_ = true; }
bool TaskRetirementOwner::IsClosed() const { return closed_; }
void TaskRetirementOwner::Drain() {}

TaskRetirementTicket::TaskRetirementTicket(const TaskRetirementTicket& other)
    : slot_(other.slot_), generation_(other.generation_) {}
TaskRetirementTicket::TaskRetirementTicket(TaskRetirementTicket&& other) noexcept
    : slot_(other.slot_), generation_(other.generation_) {
    other.slot_ = 0;
    other.generation_ = 0;
}
TaskRetirementTicket& TaskRetirementTicket::operator=(const TaskRetirementTicket& other) {
    slot_ = other.slot_;
    generation_ = other.generation_;
    return *this;
}
TaskRetirementTicket& TaskRetirementTicket::operator=(TaskRetirementTicket&& other) noexcept {
    slot_ = other.slot_;
    generation_ = other.generation_;
    other.slot_ = 0;
    other.generation_ = 0;
    return *this;
}
TaskRetirementTicket::~TaskRetirementTicket() = default;
bool TaskRetirementTicket::IsCurrentTask() const { return false; }
void TaskRetirementTicket::Join() const {}
void TaskRetirementTicket::Reset() {
    slot_ = 0;
    generation_ = 0;
}
TaskRetirementTicket ReserveTaskRetirement(TaskRetirementOwner&, TaskRetirementBody, void*) {
    return {};
}
void* TaskRetirementContext(const TaskRetirementTicket&) { return nullptr; }
void TaskRetirementEntry(void*) {}
void PublishTaskRetirement(const TaskRetirementTicket&, TaskHandle_t) {}
void CancelTaskRetirement(const TaskRetirementTicket&) {}

}  // namespace rodakos

namespace ota_report_host {

void Reset() {
    StopAppMainPump();
    DrainAllTasks();
    std::lock_guard<std::mutex> lock(State().mutex);
    State().nvs_blobs.clear();
    State().nvs_read_error = false;
    State().nvs_commit_error = false;
    State().nvs_commit_error_once = false;
    State().nvs_write_then_fail_once = false;
    State().app_part.size = 0xd50000;
    State().ota1_part.size = 0x1d0000;
    State().running_subtype = ESP_PARTITION_SUBTYPE_APP_OTA_0;
    State().running_ota_state = ESP_OTA_IMG_VALID;
    State().fail_ota_end = false;
    State().selected_boot_subtype = -1;
    State().restart_count = 0;
    State().mark_valid_count = 0;
    State().ota_begin_count = 0;
    State().ota_write_count = 0;
    State().ota_end_count = 0;
    State().ota_abort_count = 0;
    State().ota_session_open = false;
    State().flashed_bytes.clear();
    State().http_post_bodies.clear();
    State().http_urls.clear();
    State().cloud_ready = true;
    State().http_responses.clear();
    State().http_post_count = 0;
    State().cloud_refresh_count = 0;
    State().cloud_refresh_tasks.clear();
    State().credential_prepare_tasks.clear();
    State().fail_next_task_create = false;
    State().active_internal_tasks = 0;
    State().tasks_created.clear();
    State().delay_calls_by_task.clear();
    State().task_blocks.clear();
    State().timer_block.reset();
    State().timer_periods_ms.clear();
    State().ticks.store(1000);
}

void SetRunningPartitionSubtype(int subtype) {
    std::lock_guard<std::mutex> lock(State().mutex);
    State().running_subtype = subtype;
}

void SetPassivePartitionSize(uint32_t size) {
    std::lock_guard<std::mutex> lock(State().mutex);
    State().ota1_part.size = size;
}

void SetRunningPartitionState(esp_ota_img_states_t state) {
    std::lock_guard<std::mutex> lock(State().mutex);
    State().running_ota_state = state;
}

void SetFailOtaEnd(bool fail) {
    std::lock_guard<std::mutex> lock(State().mutex);
    State().fail_ota_end = fail;
}

void SetNvsCommitError(bool fail) {
    std::lock_guard<std::mutex> lock(State().mutex);
    State().nvs_commit_error = fail;
}

void SetNvsCommitErrorOnce(bool fail) {
    std::lock_guard<std::mutex> lock(State().mutex);
    State().nvs_commit_error_once = fail;
}

void SetNvsWriteThenFailOnce(bool fail) {
    std::lock_guard<std::mutex> lock(State().mutex);
    State().nvs_write_then_fail_once = fail;
}

void SetNvsReadError(bool fail) {
    std::lock_guard<std::mutex> lock(State().mutex);
    State().nvs_read_error = fail;
}

void SetFailNextTaskCreate(bool fail) {
    std::lock_guard<std::mutex> lock(State().mutex);
    State().fail_next_task_create = fail;
}

void SetCloudConfigReady(bool ready) {
    std::lock_guard<std::mutex> lock(State().mutex);
    State().cloud_ready = ready;
}

void EnqueueHttpResponse(ScriptedHttpResponse response) {
    std::lock_guard<std::mutex> lock(State().mutex);
    State().http_responses.push_back(std::move(response));
}

bool FireRetryTimer() {
    TimerHandle_t timer = nullptr;
    TimerCallbackFunction_t cb = nullptr;
    {
        std::lock_guard<std::mutex> lock(State().mutex);
        if (!State().timer_block || !State().timer_block->armed) {
            return false;
        }
        State().timer_block->armed = false;
        timer = State().timer_block.get();
        cb = timer->callback;
    }
    if (cb != nullptr) {
        cb(timer);
    }
    return true;
}

bool WaitForNoActiveTasks(int timeout_ms) {
    std::unique_lock<std::mutex> lock(State().mutex);
    return State().idle_cv.wait_for(
        lock, std::chrono::milliseconds(timeout_ms),
        [&]() { return State().active_internal_tasks == 0; });
}

void DrainAllTasks() {
    std::vector<std::thread> threads;
    {
        std::lock_guard<std::mutex> lock(State().mutex);
        threads.swap(State().spawned_threads);
    }
    for (auto& t : threads) {
        if (t.joinable()) t.join();
    }
}

TaskHandle_t StartAppMainPump(rodakos::OtaUpdateService& service) {
    StopAppMainPump();
    auto& s = State();
    s.pump_stop.store(false);
    s.pump_tcb = std::make_unique<HostTaskControlBlock>();
    s.pump_tcb->name = "app_main";
    s.pump_tcb->internal_stack = true;
    TaskHandle_t handle = s.pump_tcb.get();
    service.SetInternalWorkTask(handle);
    s.pump_thread = std::thread([&service, handle]() {
        tls_current_task = handle;
        while (!State().pump_stop.load()) {
            ulTaskNotifyTake(pdTRUE, 5);
            service.PumpInternalStackWork();
        }
        tls_current_task = nullptr;
    });
    return handle;
}

void StopAppMainPump() {
    auto& s = State();
    s.pump_stop.store(true);
    if (s.pump_tcb) {
        xTaskNotifyGive(s.pump_tcb.get());
    }
    if (s.pump_thread.joinable()) {
        s.pump_thread.join();
    }
    s.pump_tcb.reset();
}

Snapshot GetSnapshot() {
    std::lock_guard<std::mutex> lock(State().mutex);
    Snapshot snap;
    snap.http_post_count = State().http_post_count;
    snap.cloud_refresh_count = State().cloud_refresh_count;
    snap.cloud_refresh_tasks = State().cloud_refresh_tasks;
    snap.credential_prepare_tasks = State().credential_prepare_tasks;
    snap.tasks_created = State().tasks_created;
    snap.active_internal_tasks = State().active_internal_tasks;
    snap.delay_calls_by_task = State().delay_calls_by_task;
    if (State().timer_block) {
        snap.timer_armed = State().timer_block->armed;
        snap.timer_period_ms = State().timer_block->period_ms;
    }
    snap.timer_periods_ms = State().timer_periods_ms;
    snap.selected_boot_subtype = State().selected_boot_subtype;
    snap.restart_count = State().restart_count;
    snap.mark_valid_count = State().mark_valid_count;
    snap.ota_begin_count = State().ota_begin_count;
    snap.ota_write_count = State().ota_write_count;
    snap.ota_end_count = State().ota_end_count;
    snap.ota_abort_count = State().ota_abort_count;
    snap.flashed_bytes = State().flashed_bytes;
    snap.http_post_bodies = State().http_post_bodies;
    snap.http_urls = State().http_urls;
    return snap;
}

TaskHandle_t CreateTask(const char* name, bool internal_stack) {
    auto* task = new HostTaskControlBlock();
    task->name = name != nullptr ? name : "unnamed";
    task->internal_stack = internal_stack;
    return task;
}

void DestroyTask(TaskHandle_t task) {
    if (tls_current_task == task) tls_current_task = nullptr;
    delete task;
}

void SetCurrentTask(TaskHandle_t task) {
    tls_current_task = task;
}

void SetNotifyHook(std::function<void(TaskHandle_t)> hook) {
    std::lock_guard<std::mutex> lock(notify_hook_mutex);
    notify_hook = std::move(hook);
}

void RawNotify(TaskHandle_t task) {
    {
        std::lock_guard<std::mutex> lock(task->notify_mutex);
        ++task->notify_count;
    }
    task->notify_cv.notify_one();
}

uint32_t PendingNotifications(TaskHandle_t task) {
    std::lock_guard<std::mutex> lock(task->notify_mutex);
    return task->notify_count;
}

}  // namespace ota_report_host
