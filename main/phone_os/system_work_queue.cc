#include "phone_os/system_work_queue.h"

#include <cstdlib>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <freertos/idf_additions.h>
#include <freertos/portmacro.h>
#include <lwip/api.h>

namespace rodakos {
namespace {

constexpr const char* TAG = "SystemWorkQueue";

// The queue object may live in PSRAM, but a spinlock word must stay in internal RAM.
// One lock serves every queue; each critical section only scans kCapacity slots.
portMUX_TYPE queue_lock = portMUX_INITIALIZER_UNLOCKED;

class QueueLock {
public:
    QueueLock() { portENTER_CRITICAL(&queue_lock); }
    ~QueueLock() { portEXIT_CRITICAL(&queue_lock); }
    QueueLock(const QueueLock&) = delete;
    QueueLock& operator=(const QueueLock&) = delete;
};

void Require(bool condition) {
    if (!condition) std::abort();
}

// Wrap-safe for any interval shorter than 2^31 ticks.
bool IsBefore(uint32_t lhs, uint32_t rhs) {
    return static_cast<int32_t>(lhs - rhs) < 0;
}

size_t LaneIndex(WorkLane lane) { return static_cast<size_t>(lane); }

}  // namespace

SystemWorkQueue::~SystemWorkQueue() {
    {
        QueueLock lock;
        // A lane cannot join itself; destroying the queue there would free its stack.
        Require(!IsLaneTaskLocked(xTaskGetCurrentTaskHandle()));
    }
    Stop(WorkStopMode::kCancel);
}

bool SystemWorkQueue::Start(const SystemWorkQueueConfig& config) {
    if (config.internal_stack_bytes < kMinStackBytes ||
        (config.ordinary_stack_bytes != 0 && config.ordinary_stack_bytes < kMinStackBytes)) {
        return false;
    }
    {
        QueueLock lock;
        if (state_ != State::kIdle) return false;
        state_ = State::kStarting;
        config_ = config;
        ordinary_lane_ = false;
    }
    const bool started =
        StartLane(WorkLane::kInternal, config.internal_stack_bytes,
                  MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, "sys_work") &&
        (config.ordinary_stack_bytes == 0 ||
         StartLane(WorkLane::kOrdinary, config.ordinary_stack_bytes,
                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, "sys_work_io"));
    if (!started) {
        {
            QueueLock lock;
            state_ = State::kStopping;
        }
        StopLanes();
        {
            QueueLock lock;
            state_ = State::kIdle;
        }
        ESP_LOGE(TAG, "Start failed; every lane was reclaimed");
        return false;
    }
    {
        QueueLock lock;
        ordinary_lane_ = config.ordinary_stack_bytes != 0;
        state_ = State::kRunning;
    }
    ESP_LOGI(TAG, "Started: internal_stack=%u ordinary_stack=%u",
             static_cast<unsigned>(config.internal_stack_bytes),
             static_cast<unsigned>(config.ordinary_stack_bytes));
    return true;
}

bool SystemWorkQueue::StartLane(WorkLane id, uint32_t stack_bytes, uint32_t caps,
                                const char* name) {
    Lane& lane = lanes_[LaneIndex(id)];
    {
        QueueLock lock;
        lane.queue = this;
        lane.id = id;
        lane.handle = nullptr;
        lane.running = false;
        lane.running_tag = nullptr;
        lane.ready = false;
        lane.failed = false;
        lane.stack_min_free = UINT32_MAX;
    }
    lane.ticket = ReserveTaskRetirement(retirement_, LaneEntry, &lane);
    if (!lane.ticket) return false;
    TaskHandle_t handle = nullptr;
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        TaskRetirementEntry, name, stack_bytes, TaskRetirementContext(lane.ticket),
        config_.priority, &handle, config_.core, caps);
    if (created != pdPASS) {
        CancelTaskRetirement(lane.ticket);
        lane.ticket.Reset();
        return false;
    }
    {
        QueueLock lock;
        // A lane that already failed cleared its handle; the pump may free it now.
        if (!lane.failed) lane.handle = handle;
    }
    PublishTaskRetirement(lane.ticket, handle);
    // The lane reports after taking its LwIP semaphore, so Start can fail closed on
    // OOM instead of leaving a lane that would allocate on its first socket.
    for (;;) {
        {
            QueueLock lock;
            if (lane.ready) return true;
            if (lane.failed) {
            lane.handle = nullptr;
            break;
        }
        }
        vTaskDelay(1);
    }
    lane.ticket.Join();
    lane.ticket.Reset();
    return false;
}

void SystemWorkQueue::LaneEntry(void* context) {
    auto* lane = static_cast<Lane*>(context);
    lane->queue->RunLane(*lane);
}

void SystemWorkQueue::RunLane(Lane& lane) {
    bool usable = true;
#if LWIP_NETCONN_SEM_PER_THREAD
    // netconn_thread_init() asserts on OOM; the getter reports it instead. Taking the
    // semaphore now keeps a later socket from splitting fragmented internal RAM.
    if (lane.id == WorkLane::kInternal) usable = LWIP_NETCONN_THREAD_SEM_GET() != nullptr;
    if (!usable) ESP_LOGE(TAG, "LwIP thread semaphore unavailable for the internal lane");
#endif
    {
        QueueLock lock;
        lane.ready = usable;
        lane.failed = !usable;
        if (!usable) lane.handle = nullptr;
    }
    while (usable) {
        WorkItem item;
        bool have_item = false;
        TickType_t wait = portMAX_DELAY;
        const TickType_t now = xTaskGetTickCount();
        {
            QueueLock lock;
            const int index = PickLocked(lane.id, now, wait);
            if (index >= 0) {
                Slot& slot = slots_[index];
                item = slot.item;
                lane.running = true;
                lane.running_tag = slot.tag;
                ++lane.run_serial;
                slot = {};
                --pending_;
                have_item = true;
            } else if (state_ == State::kStopping) {
                // A notifier holds a bare handle until it leaves posters_in_flight_.
                // Exiting earlier would let the permanent pump free this TCB first.
                if (!HasLiveLocked(lane.id) && posters_in_flight_ == 0) {
                    // The pump may free this TCB as soon as the body returns; a reused
                    // address must not be mistaken for a lane by Stop or Cancel.
                    lane.handle = nullptr;
                    break;
                }
                // A notifier may leave after this lane consumed its notification,
                // so a stopping lane polls rather than waiting for another one.
                wait = 1;
            }
        }
        if (!have_item) {
            ulTaskNotifyTake(pdTRUE, wait);
            continue;
        }
        item.run(item.context);
        const uint32_t stack_free = static_cast<uint32_t>(
            uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t));
        QueueLock lock;
        lane.running = false;
        lane.running_tag = nullptr;
        ++executed_;
        if (stack_free < lane.stack_min_free) lane.stack_min_free = stack_free;
    }
#if LWIP_NETCONN_SEM_PER_THREAD
    // The semaphore is per-thread TLS, so only this task can free it. Cleanup without
    // one would call the allocating getter again and then compare a null semaphore.
    if (usable && lane.id == WorkLane::kInternal) netconn_thread_cleanup();
#endif
}

PostResult SystemWorkQueue::Post(WorkLane lane, const WorkItem& item, const void* tag) {
    return Enqueue(lane, item, 0, tag);
}

PostResult SystemWorkQueue::PostDelayed(WorkLane lane, const WorkItem& item, TickType_t delay,
                                        const void* tag) {
    if (delay == 0 || delay > kMaxDelayTicks) return PostResult::kInvalid;
    return Enqueue(lane, item, delay, tag);
}

PostResult SystemWorkQueue::Enqueue(WorkLane lane, const WorkItem& item, TickType_t delay,
                                    const void* tag) {
    if (item.run == nullptr ||
        (lane != WorkLane::kInternal && lane != WorkLane::kOrdinary)) {
        return PostResult::kInvalid;
    }
    const TickType_t now = xTaskGetTickCount();
    TaskHandle_t worker = nullptr;
    {
        QueueLock lock;
        if (state_ != State::kRunning) return PostResult::kNotRunning;
        const WorkLane target =
            lane == WorkLane::kOrdinary && !ordinary_lane_ ? WorkLane::kInternal : lane;
        Slot* free_slot = nullptr;
        for (auto& slot : slots_) {
            if (!slot.used) {
                free_slot = &slot;
                break;
            }
        }
        if (free_slot == nullptr) {
            ++rejected_full_;
            return PostResult::kFull;
        }
        *free_slot = {item, tag, now + delay, next_sequence_++, target, true, delay != 0, false};
        if (++pending_ > pending_high_water_) pending_high_water_ = pending_;
        // The lane cannot return while this count is nonzero, so the handle stays
        // valid for the notification below even though it is sent without the lock.
        ++posters_in_flight_;
        worker = lanes_[LaneIndex(target)].handle;
    }
    xTaskNotifyGive(worker);
    QueueLock lock;
    --posters_in_flight_;
    return PostResult::kQueued;
}

int SystemWorkQueue::PickLocked(WorkLane lane, TickType_t now, TickType_t& wait) const {
    int best = -1;
    for (size_t index = 0; index < kCapacity; ++index) {
        const Slot& slot = slots_[index];
        if (!slot.used || slot.doomed || slot.lane != lane) continue;
        if (slot.delayed && IsBefore(now, slot.due)) {
            const TickType_t remaining = slot.due - now;
            if (remaining < wait) wait = remaining;
            continue;
        }
        if (best < 0 || IsBefore(slot.sequence, slots_[best].sequence)) {
            best = static_cast<int>(index);
        }
    }
    return best;
}

bool SystemWorkQueue::HasLiveLocked(WorkLane lane) const {
    for (const auto& slot : slots_) {
        if (slot.used && !slot.doomed && slot.lane == lane) return true;
    }
    return false;
}

bool SystemWorkQueue::IsLaneTaskLocked(TaskHandle_t task) const {
    for (const auto& lane : lanes_) {
        if (lane.handle != nullptr && lane.handle == task) return true;
    }
    return false;
}

size_t SystemWorkQueue::Cancel(const void* tag) {
    if (tag == nullptr) return 0;
    size_t cancelled = 0;
    for (;;) {
        WorkItem item;
        {
            QueueLock lock;
            Slot* found = nullptr;
            for (auto& slot : slots_) {
                if (slot.used && slot.tag == tag) {
                    found = &slot;
                    break;
                }
            }
            if (found == nullptr) break;
            item = found->item;
            *found = {};
            --pending_;
            ++discarded_;
        }
        if (item.discard != nullptr) item.discard(item.context);
        ++cancelled;
    }
    const TaskHandle_t current = xTaskGetCurrentTaskHandle();
    uint32_t serials[kLaneCount] = {};
    {
        QueueLock lock;
        if (IsLaneTaskLocked(current)) return cancelled;
        for (size_t index = 0; index < kLaneCount; ++index) serials[index] = lanes_[index].run_serial;
    }
    // Only the runs observed here are awaited; a later Post cannot extend the wait.
    for (;;) {
        bool busy = false;
        {
            QueueLock lock;
            for (size_t index = 0; index < kLaneCount; ++index) {
                const Lane& lane = lanes_[index];
                busy = busy || (lane.running && lane.running_tag == tag &&
                                lane.run_serial == serials[index]);
            }
        }
        if (!busy) return cancelled;
        vTaskDelay(1);
    }
}

bool SystemWorkQueue::Stop(WorkStopMode mode) {
    const TaskHandle_t current = xTaskGetCurrentTaskHandle();
    for (;;) {
        const TickType_t now = xTaskGetTickCount();
        {
            QueueLock lock;
            if (IsLaneTaskLocked(current)) return false;
            if (state_ == State::kStopped) return true;
            if (state_ == State::kIdle) {
                // Nothing was started, so there is no lane or item to reclaim.
                state_ = State::kStopped;
                return true;
            }
            if (state_ == State::kRunning) {
                state_ = State::kStopping;
                for (auto& slot : slots_) {
                    if (!slot.used) continue;
                    slot.doomed = mode == WorkStopMode::kCancel ||
                                  (slot.delayed && IsBefore(now, slot.due));
                }
                break;
            }
        }
        // Another Start or Stop owns the transition; Stop returns once it settles.
        vTaskDelay(1);
    }
    while (DiscardOneDoomed()) {
    }
    StopLanes();
    retirement_.Close();
    QueueLock lock;
    state_ = State::kStopped;
    return true;
}

bool SystemWorkQueue::DiscardOneDoomed() {
    WorkItem item;
    {
        QueueLock lock;
        Slot* found = nullptr;
        for (auto& slot : slots_) {
            if (slot.used && slot.doomed) {
                found = &slot;
                break;
            }
        }
        if (found == nullptr) return false;
        item = found->item;
        *found = {};
        --pending_;
        ++discarded_;
    }
    if (item.discard != nullptr) item.discard(item.context);
    return true;
}

void SystemWorkQueue::StopLanes() {
    TaskHandle_t handles[kLaneCount] = {};
    {
        QueueLock lock;
        Require(state_ == State::kStopping);
        // Stop wakes the lanes as one more poster, under the same exit rule.
        ++posters_in_flight_;
        for (size_t index = 0; index < kLaneCount; ++index) handles[index] = lanes_[index].handle;
    }
    for (auto* handle : handles) {
        if (handle != nullptr) xTaskNotifyGive(handle);
    }
    {
        QueueLock lock;
        --posters_in_flight_;
    }
    // Join is per ticket, not Drain, so a failed Start leaves the owner open for retry.
    for (auto& lane : lanes_) {
        lane.ticket.Join();
        lane.ticket.Reset();
    }
    QueueLock lock;
    for (auto& lane : lanes_) {
        lane.handle = nullptr;
        lane.ready = false;
    }
}

bool SystemWorkQueue::IsRunning() const {
    QueueLock lock;
    return state_ == State::kRunning;
}

SystemWorkQueueStats SystemWorkQueue::Stats() const {
    QueueLock lock;
    SystemWorkQueueStats stats;
    stats.pending = pending_;
    stats.pending_high_water = pending_high_water_;
    stats.rejected_full = rejected_full_;
    stats.executed = executed_;
    stats.discarded = discarded_;
    stats.internal_stack_min_free = lanes_[LaneIndex(WorkLane::kInternal)].stack_min_free;
    stats.ordinary_stack_min_free = lanes_[LaneIndex(WorkLane::kOrdinary)].stack_min_free;
    stats.ordinary_lane = ordinary_lane_;
    return stats;
}

}  // namespace rodakos
