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
// While |discard| runs, the item keeps its slot, so Stop waits for it, and so does a
// Cancel for its tag that began before the discard ended (see Cancel). A |run| or
// |discard| callback must not wait for a task that calls Stop, or Cancel with the
// callback's tag; that task waits for the callback to return.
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
//
// Destruction requires external quiescence. Before the destructor starts, the owner
// must stop making new calls on the object from every task and wait until each call
// already in progress (Start, Post, PostDelayed, Cancel, Stop, IsRunning, Stats) has
// returned. A Stop that returns true fences the lanes and every run and discard
// callback; it does not fence other tasks' frames inside this object, such as a
// Cancel still checking its items or a Post still returning.
class SystemWorkQueue {
public:
    static constexpr size_t kCapacity = 16;
    static constexpr uint32_t kMinStackBytes = 2048;
    static constexpr TickType_t kMaxDelayTicks = pdMS_TO_TICKS(60 * 1000);

    SystemWorkQueue() = default;
    // Must not run on a lane worker, in a discard callback or during another Stop,
    // and only after external quiescence (see above). Stops with kCancel when still
    // running.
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
    // kFull when kCapacity items are pending, or when every slot is held by running
    // items, discards in flight and finished items that a Cancel still tracks.
    PostResult Post(WorkLane lane, const WorkItem& item, const void* tag = nullptr);
    // 0 < delay <= kMaxDelayTicks, otherwise kInvalid.
    PostResult PostDelayed(WorkLane lane, const WorkItem& item, TickType_t delay,
                           const void* tag = nullptr);
    // Linearizes at entry: one critical section takes the cohort of items with |tag|
    // that are pending, running or being discarded. Cancel discards, on the calling
    // task, each cohort item that is still pending, and then waits until every other
    // cohort item has finished its run or its discard by another task. It never
    // claims or waits for an item admitted after entry, including one that its own
    // discard callback posts. Returns the number of items it discarded. From a lane
    // worker or inside a discard callback it still discards but never waits, so
    // callbacks that cancel each other's tags cannot deadlock.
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
    // A running item keeps its slot, so each lane can hold one beyond kCapacity.
    static constexpr size_t kSlotCount = kCapacity + kLaneCount;

    // An item moves kPending -> kRunning or kDiscarding -> kDone and never back, and
    // the slot returns to kFree only when no Cancel watches it. A watching Cancel can
    // therefore name the item by its slot index alone; no counter can wrap under it.
    enum class Phase : uint8_t { kFree = 0, kPending, kRunning, kDiscarding, kDone };

    struct Slot {
        WorkItem item;
        const void* tag;
        TickType_t due;
        // The task in |item.discard| while the phase is kDiscarding.
        TaskHandle_t discarder;
        // Cancels holding this item in their entry cohort. Bounded by the tasks that
        // can be inside Cancel at once, and checked before each increment.
        uint32_t watchers;
        WorkLane lane;
        Phase phase;
        // Admission rank among the lane's pending items, always below kCapacity. It
        // replaces a global sequence, whose wrap would misorder long-lived items.
        uint8_t order;
        bool delayed;
        // Set when Stop starts. A doomed item is never run; Stop discards it.
        bool doomed;
    };

    struct Lane {
        SystemWorkQueue* queue = nullptr;
        TaskRetirementTicket ticket;
        TaskHandle_t handle = nullptr;
        uint32_t stack_min_free = UINT32_MAX;
        WorkLane id = WorkLane::kInternal;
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
    void LeavePendingLocked(Slot& slot);
    void RetireLocked(Slot& slot);
    void ReleaseLocked(Slot& slot);
    WorkItem ClaimLocked(Slot& slot, TaskHandle_t discarder);
    void FinishDiscard(size_t index, const WorkItem& item);
    bool DiscardOneDoomed(TaskHandle_t current);

    TaskRetirementOwner retirement_;
    Slot slots_[kSlotCount] = {};
    Lane lanes_[kLaneCount];
    SystemWorkQueueConfig config_;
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
