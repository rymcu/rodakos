#include "phone_os/internal_work_slot.h"

#include <esp_cpu.h>
#include <esp_log.h>
#include <esp_memory_utils.h>

namespace rodakos {
namespace {
constexpr const char* TAG = "InternalWork";
}  // namespace

bool InternalWorkSlot::RunWithInternalStack(Work work, void* context) {
    if (work == nullptr) return false;
    if (esp_ptr_internal(esp_cpu_get_sp())) {
        work(context);
        return true;
    }
    return Submit(work, context);
}

bool InternalWorkSlot::RunOnTargetTask(Work work, void* context) {
    if (work == nullptr) return false;
    TaskHandle_t target = target_.load();
    if (target != nullptr && xTaskGetCurrentTaskHandle() == target) {
        work(context);
        return true;
    }
    return Submit(work, context);
}

bool InternalWorkSlot::Submit(Work work, void* context) {
    if (work == nullptr) return false;
    TaskHandle_t target = target_.load();
    if (target == nullptr) {
        ESP_LOGE(TAG, "No internal work task is bound; refusing hand-over");
        return false;
    }
    std::lock_guard<std::mutex> submit_lock(submit_mutex_);
    Request request{work, context};
    {
        std::lock_guard<std::mutex> lock(slot_mutex_);
        request_ = &request;
        waiter_ = xTaskGetCurrentTaskHandle();
    }
    xTaskNotifyGive(target);
    // Index 0 is the only notification slot (CONFIG_FREERTOS_TASK_NOTIFICATION_ARRAY_ENTRIES=1)
    // and no submitting task waits on it for anything else, so a stray or stale wake-up only
    // costs one more check. Only Pump clears waiter_, and submit_mutex_ keeps any other
    // submitter out, so both pointers null means this request has completed.
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        std::lock_guard<std::mutex> lock(slot_mutex_);
        if (request_ == nullptr && waiter_ == nullptr) return true;
    }
}

bool InternalWorkSlot::Pump() {
    Request request{};
    {
        std::lock_guard<std::mutex> lock(slot_mutex_);
        if (request_ == nullptr) return false;
        request = *request_;
        request_ = nullptr;
    }
    request.work(request.context);
    std::lock_guard<std::mutex> lock(slot_mutex_);
    TaskHandle_t waiter = waiter_;
    waiter_ = nullptr;
    // The waiter can return, and its task can delete itself, as soon as it sees completion
    // under slot_mutex_. Notify while still holding the lock and never touch it afterwards.
    xTaskNotifyGive(waiter);
    return true;
}

}  // namespace rodakos
