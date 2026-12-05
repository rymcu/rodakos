#pragma once

// Host model for the LAN onboarding and setup-QR internal work hand-over. CMake generates the
// ESP-IDF headers those services include (esp_cpu.h, esp_log.h, freertos/semphr.h, ...) as
// one-line shims to this file. FreeRTOS tasks and notifications come from tests/task_retirement.
// The C part is also seen by esp_srp.c.

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define ESP_LOG_DEBUG 4
#define ESP_LOGE(tag, ...) ((void)(tag))
#define ESP_LOGW(tag, ...) ((void)(tag))
#define ESP_LOGI(tag, ...) ((void)(tag))
#define ESP_LOGD(tag, ...) ((void)(tag))
#define ESP_LOG_BUFFER_HEX_LEVEL(tag, buffer, length, level) \
    ((void)(tag), (void)(buffer), (void)(length), (void)(level))

#define MALLOC_CAP_INTERNAL 1U
#define MALLOC_CAP_8BIT 2U
#define MALLOC_CAP_SPIRAM 4U

typedef void* SemaphoreHandle_t;

typedef enum { ESP_MAC_WIFI_STA = 0 } esp_mac_type_t;

typedef struct {
    char version[32];
} esp_app_desc_t;

#ifdef __cplusplus
extern "C" {
#endif
void* esp_cpu_get_sp(void);
int64_t esp_timer_get_time(void);
esp_err_t esp_read_mac(uint8_t* mac, esp_mac_type_t type);
const esp_app_desc_t* esp_app_get_description(void);
#ifdef __cplusplus
}

#include <string>
#include <vector>

bool esp_ptr_internal(const void* pointer);

namespace retirement_host {
class Gate;
}

namespace work_host {

// The task that ran a faked storage call, and whether its stack counted as internal.
struct StorageCall {
    std::string name;
    TaskHandle_t task = nullptr;
    bool internal_stack = false;
};

void Reset();
// Marks a task name as running on a PSRAM stack. WithCaps tasks created with
// MALLOC_CAP_SPIRAM are marked automatically.
void MarkPsramTask(const char* name);
// Caps passed to xTaskCreatePinnedToCoreWithCaps for `name`, 0 when never created.
unsigned CreatedCaps(const char* name);
std::vector<StorageCall> StorageCalls();
// Names of the faked calls in the order they ran.
std::vector<std::string> CallOrder();
// Notifications given to `task` since Reset.
int NotificationsTo(TaskHandle_t task);
// Called for every xTaskNotifyGive before it is delivered; returning false drops it. RawNotify
// delivers a notification without the filter or the count.
void SetNotifyFilter(bool (*filter)(TaskHandle_t task));
void RawNotify(TaskHandle_t task);
// The next faked call named `name` enters `gate` before it does anything.
void HoldNextCall(const char* name, retirement_host::Gate* gate);
void RecordCall(const char* name);

// DeviceCloudConfigService fake.
// The next PrepareTrustSetupIdentity fails with `error`; later calls succeed again.
void FailNextIdentity(const std::string& error);
void SetCurrentProvisioningUrl(const std::string& url);
int SaveTrustSetupCount();

// TrustSetupHttpRequest fake: a scripted Rodak server that accepts the first setup.
int HttpRequestCount();
// The next request enters `gate` before it answers.
void HoldNextHttp(retirement_host::Gate* gate);

// Setup-QR camera, decoder and provisioning store fakes.
void SetQrText(const std::string& text);
void SetStoreSaveWifiFails(bool fail);
int StoreWriteCount();

}  // namespace work_host
#endif
