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
        // A discard callback still uses the slot that it would free.
        const TaskHandle_t current = xTaskGetCurrentTaskHandle();
        Require(!IsLaneTaskLocked(current) && !IsDiscarderLocked(current));
    }
    // False here means another Stop still uses this object.
    Require(Stop(WorkStopMode::kCancel));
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
            state_ = State::kAborting;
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
        // The lane body starts only after publication, so it cannot clear this first.
        QueueLock lock;
        lane.handle = handle;
    }
    PublishTaskRetirement(lane.ticket, handle);
    return true;
}

void SystemWorkQueue::LaneEntry(void* context) {
    auto* lane = static_cast<Lane*>(context);
    lane->queue->RunLane(*lane);
}

void SystemWorkQueue::RunLane(Lane& lane) {
    for (;;) {
        WorkItem item;
        bool have_item = false;
        TickType_t wait = portMAX_DELAY;
        {
            QueueLock lock;
            // Sampled under the lock so that preemption cannot age it before the pick.
            const int index = PickLocked(lane.id, xTaskGetTickCount(), wait);
            if (index >= 0) {
                Slot& slot = slots_[index];
                item = slot.item;
                lane.running = true;
                lane.running_tag = slot.tag;
                ++lane.run_serial;
                slot = {};
                --pending_;
                have_item = true;
            } else if (IsClosingLocked()) {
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
#ifndef LWIP_NETCONN_THREAD_SEM_FREE
#error "LWIP_NETCONN_THREAD_SEM_FREE is required to release a lane's LwIP semaphore"
#endif
    // The semaphore is per-thread TLS, so only this task can free it. On ESP-IDF
    // 6.0.2 the macro is sys_thread_sem_deinit(): it frees only a registered
    // semaphore and allocates nothing. netconn_thread_cleanup() would first call the
    // allocating getter on a lane that never used LwIP.
    LWIP_NETCONN_THREAD_SEM_FREE();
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
        Slot& slot = *free_slot;
        slot = {};
        slot.item = item;
        slot.tag = tag;
        // portTICK_TYPE_IS_ATOMIC is 1 on Xtensa, so this read takes no lock and is
        // valid here. It dates the item at its admission.
        slot.due = xTaskGetTickCount() + delay;
        slot.sequence = next_sequence_++;
        slot.lane = target;
        slot.used = true;
        slot.delayed = delay != 0;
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
        if (!slot.used || slot.doomed || slot.discarding || slot.lane != lane) continue;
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
        if (slot.used && !slot.doomed && !slot.discarding && slot.lane == lane) return true;
    }
    return false;
}

bool SystemWorkQueue::IsLaneTaskLocked(TaskHandle_t task) const {
    for (const auto& lane : lanes_) {
        if (lane.handle != nullptr && lane.handle == task) return true;
    }
    return false;
}

bool SystemWorkQueue::IsDiscarderLocked(TaskHandle_t task) const {
    for (const auto& slot : slots_) {
        if (slot.used && slot.discarding && slot.discarder == task) return true;
    }
    return false;
}

bool SystemWorkQueue::HasDiscardLocked() const {
    for (const auto& slot : slots_) {
        if (slot.used && slot.discarding) return true;
    }
    return false;
}

bool SystemWorkQueue::IsClosingLocked() const {
    return state_ == State::kStopping || state_ == State::kAborting;
}

WorkItem SystemWorkQueue::ClaimLocked(Slot& slot, TaskHandle_t discarder) {
    slot.discarding = true;
    slot.discarder = discarder;
    --pending_;
    return slot.item;
}

void SystemWorkQueue::FinishDiscard(size_t index, const WorkItem& item) {
    if (item.discard != nullptr) item.discard(item.context);
    QueueLock lock;
    slots_[index] = {};
    ++discarded_;
}

size_t SystemWorkQueue::Cancel(const void* tag) {
    if (tag == nullptr) return 0;
    const TaskHandle_t current = xTaskGetCurrentTaskHandle();
    size_t cancelled = 0;
    uint32_t limit = 0;
    {
        QueueLock lock;
        limit = next_sequence_;
    }
    uint32_t serials[kLaneCount] = {};
    // Same-tag discards that other tasks had in flight, by slot and sequence.
    bool watched[kCapacity] = {};
    uint32_t sequences[kCapacity] = {};
    for (;;) {
        WorkItem item;
        size_t claimed = kCapacity;
        {
            QueueLock lock;
            for (size_t index = 0; index < kCapacity; ++index) {
                const Slot& slot = slots_[index];
                // A discard callback that posts with |tag| again must not keep this
                // loop going, so only items posted before Cancel started qualify.
                if (slot.used && !slot.discarding && slot.tag == tag &&
                    IsBefore(slot.sequence, limit)) {
                    claimed = index;
                    break;
                }
            }
            if (claimed == kCapacity) {
                // Callbacks never wait here: the other lane may be waiting for this
                // lane, and a discarder could be waiting for its own frame.
                if (IsLaneTaskLocked(current) || IsDiscarderLocked(current)) return cancelled;
                for (size_t index = 0; index < kLaneCount; ++index) {
                    serials[index] = lanes_[index].run_serial;
                }
                for (size_t index = 0; index < kCapacity; ++index) {
                    const Slot& slot = slots_[index];
                    watched[index] = slot.used && slot.discarding && slot.tag == tag;
                    sequences[index] = slot.sequence;
                }
                break;
            }
            item = ClaimLocked(slots_[claimed], current);
        }
        FinishDiscard(claimed, item);
        ++cancelled;
    }
    // Only the runs and discards observed above are awaited; a later Post cannot
    // extend the wait.
    for (;;) {
        bool busy = false;
        {
            QueueLock lock;
            for (size_t index = 0; index < kLaneCount; ++index) {
                const Lane& lane = lanes_[index];
                busy = busy || (lane.running && lane.running_tag == tag &&
                                lane.run_serial == serials[index]);
            }
            for (size_t index = 0; index < kCapacity; ++index) {
                const Slot& slot = slots_[index];
                busy = busy || (watched[index] && slot.used && slot.discarding &&
                                slot.sequence == sequences[index]);
            }
        }
        if (!busy) return cancelled;
        vTaskDelay(1);
    }
}

bool SystemWorkQueue::Stop(WorkStopMode mode) {
    const TaskHandle_t current = xTaskGetCurrentTaskHandle();
    for (;;) {
        {
            QueueLock lock;
            // Each refusal here would otherwise wait for its caller's own frame: a
            // lane joins itself, a discarder waits for its own discard, and a second
            // Stop can come, on this task or through another one, from a callback
            // that the first Stop waits for.
            if (IsLaneTaskLocked(current) || IsDiscarderLocked(current)) return false;
            if (state_ == State::kStopping) return false;
            if (state_ == State::kStopped) return true;
            if (state_ == State::kIdle) {
                // Nothing was started, so there is no lane or item to reclaim.
                state_ = State::kStopped;
                return true;
            }
            if (state_ == State::kRunning) {
                // Admission closes in this critical section, so this is the Drain
                // tick. portTICK_TYPE_IS_ATOMIC is 1 on Xtensa, so the read takes no lock.
                const TickType_t now = xTaskGetTickCount();
                state_ = State::kStopping;
                for (auto& slot : slots_) {
                    if (!slot.used) continue;
                    slot.doomed = mode == WorkStopMode::kCancel ||
                                  (slot.delayed && IsBefore(now, slot.due));
                }
                break;
            }
        }
        // Start owns the transition and runs no callbacks; Stop waits for it.
        vTaskDelay(1);
    }
    while (DiscardOneDoomed(current)) {
    }
    StopLanes();
    // A Cancel on another task may still be in a discard that uses its slot.
    for (;;) {
        {
            QueueLock lock;
            if (!HasDiscardLocked()) break;
        }
        vTaskDelay(1);
    }
    retirement_.Close();
    QueueLock lock;
    state_ = State::kStopped;
    return true;
}

bool SystemWorkQueue::DiscardOneDoomed(TaskHandle_t current) {
    WorkItem item;
    size_t claimed = kCapacity;
    {
        QueueLock lock;
        for (size_t index = 0; index < kCapacity; ++index) {
            const Slot& slot = slots_[index];
            if (slot.used && slot.doomed && !slot.discarding) {
                claimed = index;
                break;
            }
        }
        if (claimed == kCapacity) return false;
        item = ClaimLocked(slots_[claimed], current);
    }
    FinishDiscard(claimed, item);
    return true;
}

void SystemWorkQueue::StopLanes() {
    TaskHandle_t handles[kLaneCount] = {};
    {
        QueueLock lock;
        Require(IsClosingLocked());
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
    for (auto& lane : lanes_) lane.handle = nullptr;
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
