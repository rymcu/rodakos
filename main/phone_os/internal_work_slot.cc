#include "phone_os/internal_work_slot.h"

#include <esp_cpu.h>
#include <esp_log.h>
#include <esp_memory_utils.h>

namespace rodakos {
namespace {
constexpr const char* TAG = "InternalWork";
}  // namespace

bool InternalWorkSlot::RunWithInternalStack(Work work, void* context) {
    if (esp_ptr_internal(esp_cpu_get_sp())) {
        work(context);
        return true;
    }
    return Submit(work, context);
}

bool InternalWorkSlot::RunOnTargetTask(Work work, void* context) {
    TaskHandle_t target = target_.load();
    if (target != nullptr && xTaskGetCurrentTaskHandle() == target) {
        work(context);
        return true;
    }
    return Submit(work, context);
}

bool InternalWorkSlot::Submit(Work work, void* context) {
    TaskHandle_t target = target_.load();
    if (target == nullptr) {
        ESP_LOGE(TAG, "No internal work task is bound; refusing hand-over");
        return false;
    }
    std::lock_guard<std::mutex> submit_lock(submit_mutex_);
    uint32_t ticket = 0;
    {
        std::lock_guard<std::mutex> lock(slot_mutex_);
        ticket = ++next_ticket_;
        work_ = work;
        context_ = context;
        waiter_ = xTaskGetCurrentTaskHandle();
        pending_ticket_ = ticket;
        state_ = State::kPending;
    }
    xTaskNotifyGive(target);
    // Index 0 is the only notification slot (CONFIG_FREERTOS_TASK_NOTIFICATION_ARRAY_ENTRIES=1)
    // and no submitting task waits on it for anything else, so a stray or stale wake-up only
    // costs one more check of the ticket.
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        std::lock_guard<std::mutex> lock(slot_mutex_);
        if (completed_ticket_ == ticket) return true;
    }
}

bool InternalWorkSlot::Pump() {
    Work work = nullptr;
    void* context = nullptr;
    {
        std::lock_guard<std::mutex> lock(slot_mutex_);
        if (state_ != State::kPending) return false;
        state_ = State::kRunning;
        work = work_;
        context = context_;
    }
    work(context);
    std::lock_guard<std::mutex> lock(slot_mutex_);
    work_ = nullptr;
    context_ = nullptr;
    completed_ticket_ = pending_ticket_;
    state_ = State::kIdle;
    // The waiter can return, and its task can delete itself, as soon as it sees this ticket
    // under slot_mutex_. Notify while still holding the lock and never touch it afterwards.
    xTaskNotifyGive(waiter_);
    waiter_ = nullptr;
    return true;
}

}  // namespace rodakos
