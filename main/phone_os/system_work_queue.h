#pragma once

#include <cstddef>
#include <cstdint>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "phone_os/task-retirement.h"

namespace rodakos {

// kInternal work may write NVS, erase or read flash, use esp_partition, or open LwIP
// sockets. Flash operations switch off the external RAM cache, so this lane's stack
// lives in internal SRAM. kOrdinary work must not do any of that. It runs on a
// PSRAM-stack lane when one is configured, and on the internal lane otherwise. That
// lane adds an internal TCB but no internal stack.
//
// The queue does not prepare LwIP. A lane's first netconn or socket call allocates
// its LwIP per-thread semaphore from internal RAM, and that call can fail on OOM.
// ESP-IDF 6.0.2 sys_thread_sem_init() also ignores a pthread_setspecific() failure,
// which leaves that semaphore unregistered and leaked by LwIP. Each lane frees a
// registered semaphore on its own task when it exits, without allocating.
enum class WorkLane : uint8_t { kInternal = 0, kOrdinary = 1 };

using WorkFunction = void (*)(void* context) noexcept;

// The queue never owns |context|. After an accepted Post, exactly one of |run| or
// |discard| is called once, and then the queue no longer refers to the item. |run|
// is called on the lane task. |discard| is called on the task that called Stop or
// Cancel, without any queue lock held. A rejected Post calls neither, so the caller
// still owns |context|. |discard| may be null when dropping the item needs no cleanup.
// While |discard| runs, the item keeps its slot, so Cancel for its tag and Stop wait
// for it. A |run| or |discard| callback must not wait for a task that calls Stop, or
// Cancel with the callback's tag; that task waits for the callback to return.
struct WorkItem {
    WorkFunction run = nullptr;
    WorkFunction discard = nullptr;
    void* context = nullptr;
};

enum class PostResult : uint8_t { kQueued, kFull, kNotRunning, kInvalid };
enum class WorkStopMode : uint8_t {
    // Runs every pending item that is due when Stop starts. Delayed items that are
    // not yet due are discarded.
    kDrain,
    // Discards every pending item. Items that are running finish.
    kCancel,
};

struct SystemWorkQueueConfig {
    // configSTACK_DEPTH_TYPE is in bytes on ESP-IDF.
    uint32_t internal_stack_bytes = 6144;
    // 0 does not create the ordinary lane.
    uint32_t ordinary_stack_bytes = 0;
    UBaseType_t priority = 4;
    BaseType_t core = tskNO_AFFINITY;
};

struct SystemWorkQueueStats {
    uint32_t pending = 0;
    uint32_t pending_high_water = 0;
    uint32_t rejected_full = 0;
    uint32_t executed = 0;
    uint32_t discarded = 0;
    // UINT32_MAX until the lane has run an item.
    uint32_t internal_stack_min_free = UINT32_MAX;
    uint32_t ordinary_stack_min_free = UINT32_MAX;
    bool ordinary_lane = false;
};

// Fixed capacity, no allocation after Start: Post copies the item into a slot of the
// object, and the lane tasks are WithCaps tasks retired via TaskRetirementOwner.
// The bookkeeping lock is a file-scope spinlock in internal RAM, so the object itself
// can live in PSRAM (EXT_RAM_BSS_ATTR). Post and Stats never block and may be called
// from any task, including a lane worker; nothing here is ISR-safe. Cancel and Stop
// wait for running items and discards in flight, so their callers must not hold a
// lock that an item callback takes.
class SystemWorkQueue {
public:
    static constexpr size_t kCapacity = 16;
    static constexpr uint32_t kMinStackBytes = 2048;
    static constexpr TickType_t kMaxDelayTicks = pdMS_TO_TICKS(60 * 1000);

    SystemWorkQueue() = default;
    // Must not run on a lane worker, in a discard callback or during another Stop.
    // Stops with kCancel when still running.
    ~SystemWorkQueue();
    SystemWorkQueue(const SystemWorkQueue&) = delete;
    SystemWorkQueue& operator=(const SystemWorkQueue&) = delete;

    // Creates the lane tasks only. Success does not mean that LwIP is ready for a
    // lane; see WorkLane. On failure, every task and retirement record that Start
    // created is released before it returns, and Start may be called again. After
    // Stop, the queue stays stopped and Start returns false.
    bool Start(const SystemWorkQueueConfig& config);
    // Same-lane items that are due run in Post order. |tag| is an owner identity for
    // Cancel; usually the owning service's this pointer. nullptr is untagged.
    PostResult Post(WorkLane lane, const WorkItem& item, const void* tag = nullptr);
    // 0 < delay <= kMaxDelayTicks, otherwise kInvalid.
    PostResult PostDelayed(WorkLane lane, const WorkItem& item, TickType_t delay,
                           const void* tag = nullptr);
    // Discards pending items with |tag| on the calling task. It then waits until no
    // lane runs, and no other task discards, an item with |tag| that it saw when none
    // was left pending. After return none is pending, running or being discarded
    // unless a new Post raced Cancel. From a lane worker or inside a discard callback
    // it never waits, so callbacks that cancel each other's tags cannot deadlock.
    size_t Cancel(const void* tag);
    // Closes admission and samples the Drain tick in the same critical section.
    // Returns after both lane tasks have returned and been reclaimed and no discard
    // is in flight. Returns false without effect when called from a lane worker,
    // inside a discard callback, or while another Stop is in progress: each of those
    // could otherwise wait for its own caller's frame.
    bool Stop(WorkStopMode mode);

    bool IsRunning() const;
    SystemWorkQueueStats Stats() const;

private:
    // kAborting is a failed Start rolling back; unlike kStopping it runs no callbacks.
    enum class State : uint8_t { kIdle, kStarting, kAborting, kRunning, kStopping, kStopped };
    static constexpr size_t kLaneCount = 2;

    struct Slot {
        WorkItem item;
        const void* tag;
        TickType_t due;
        uint32_t sequence;
        // The task in |item.discard| while |discarding| is set.
        TaskHandle_t discarder;
        WorkLane lane;
        bool used;
        bool delayed;
        // Set when Stop starts. A doomed item is never run; Stop discards it.
        bool doomed;
        // Claimed by Stop or Cancel. The slot stays used until |discard| returns, so
        // a waiter still sees the context; nothing else may claim or run it.
        bool discarding;
    };

    struct Lane {
        SystemWorkQueue* queue = nullptr;
        TaskRetirementTicket ticket;
        TaskHandle_t handle = nullptr;
        const void* running_tag = nullptr;
        uint32_t run_serial = 0;
        uint32_t stack_min_free = UINT32_MAX;
        WorkLane id = WorkLane::kInternal;
        bool running = false;
    };

    static void LaneEntry(void* context);
    void RunLane(Lane& lane);
    bool StartLane(WorkLane id, uint32_t stack_bytes, uint32_t caps, const char* name);
    void StopLanes();
    PostResult Enqueue(WorkLane lane, const WorkItem& item, TickType_t delay, const void* tag);
    int PickLocked(WorkLane lane, TickType_t now, TickType_t& wait) const;
    bool HasLiveLocked(WorkLane lane) const;
    bool IsLaneTaskLocked(TaskHandle_t task) const;
    bool IsDiscarderLocked(TaskHandle_t task) const;
    bool HasDiscardLocked() const;
    bool IsClosingLocked() const;
    WorkItem ClaimLocked(Slot& slot, TaskHandle_t discarder);
    void FinishDiscard(size_t index, const WorkItem& item);
    bool DiscardOneDoomed(TaskHandle_t current);

    TaskRetirementOwner retirement_;
    Slot slots_[kCapacity] = {};
    Lane lanes_[kLaneCount];
    SystemWorkQueueConfig config_;
    uint32_t next_sequence_ = 1;
    uint32_t posters_in_flight_ = 0;
    uint32_t pending_ = 0;
    uint32_t pending_high_water_ = 0;
    uint32_t rejected_full_ = 0;
    uint32_t executed_ = 0;
    uint32_t discarded_ = 0;
    State state_ = State::kIdle;
    bool ordinary_lane_ = false;
};

}  // namespace rodakos
