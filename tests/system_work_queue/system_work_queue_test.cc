#include "phone_os/system_work_queue.h"
#include "system_work_queue_host.h"
#include "task_retirement_host.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "esp_heap_caps.h"

namespace {
using rodakos::PostResult;
using rodakos::SystemWorkQueue;
using rodakos::SystemWorkQueueConfig;
using rodakos::WorkItem;
using rodakos::WorkLane;
using rodakos::WorkStopMode;
using retirement_host::Gate;
using Clock = std::chrono::steady_clock;

[[noreturn]] void Fail(const char* marker) {
    std::fprintf(stderr, "SWQ_TEST_ASSERT: %s\n", marker);
    std::fflush(stderr);
    std::abort();
}
void Check(bool value, const char* marker) { if (!value) Fail(marker); }
template<class T> void Await(T condition, const char* marker) {
    const auto deadline = Clock::now() + std::chrono::seconds(3);
    while (!condition()) {
        if (Clock::now() >= deadline) Fail(marker);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

constexpr unsigned kInternalCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr unsigned kPsramCaps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;

SystemWorkQueueConfig Config(bool ordinary) {
    SystemWorkQueueConfig config;
    config.internal_stack_bytes = 6144;
    config.ordinary_stack_bytes = ordinary ? 4096 : 0;
    config.priority = 5;
    config.core = 1;
    return config;
}

// One record per accepted item; run and discard each count, so exactly-once is
// "runs + discards == 1" for every accepted record.
struct Job {
    std::atomic<int> runs{0};
    std::atomic<int> discards{0};
    std::string lane_task;
    Gate* gate = nullptr;
    std::atomic<bool> entered{false};
    Clock::time_point ran_at{};
    int id = 0;
    std::mutex* order_mutex = nullptr;
    std::vector<int>* order = nullptr;
    void (*extra)(Job&) = nullptr;
    SystemWorkQueue* queue = nullptr;
    const void* tag = nullptr;
    std::atomic<int> cancel_result{-1};
    std::atomic<int> stop_result{-1};
};

void RunJob(void* context) noexcept {
    auto& job = *static_cast<Job*>(context);
    Check(retirement_host::IsWorkerTask(), "items run on a lane task");
    job.lane_task = retirement_host::CurrentTaskName();
    job.ran_at = Clock::now();
    if (job.order) {
        std::lock_guard<std::mutex> lock(*job.order_mutex);
        job.order->push_back(job.id);
    }
    job.entered = true;
    if (job.gate) job.gate->Enter();
    if (job.extra) job.extra(job);
    ++job.runs;
}
void DiscardJob(void* context) noexcept {
    auto& job = *static_cast<Job*>(context);
    Check(!retirement_host::IsWorkerTask(), "discard runs on the Stop or Cancel caller");
    ++job.discards;
}
WorkItem ItemFor(Job& job) { return {RunJob, DiscardJob, &job}; }

void CheckExactlyOnce(const std::vector<std::unique_ptr<Job>>& jobs) {
    for (const auto& job : jobs) {
        Check(job->runs + job->discards == 1, "every accepted item runs or is discarded once");
    }
}

void CheckReclaimed() {
    retirement_host::JoinTasks();
    const auto state = retirement_host::Snapshot();
    Check(state.live_tasks == 0 && state.live_task_buffers == 0,
          "every lane stack and TCB reclaimed");
    Check(state.tasks_created == state.task_deletes, "each created lane deleted exactly once");
    Check(state.cleanup_create_attempts == 0, "lane exit never creates an IDF cleanup task");
    Check(state.dynamic_tasks_created == 0, "lanes use WithCaps creation only");
    const auto semaphores = swq_host::Semaphores();
    Check(semaphores.live == 0, "no LwIP thread semaphore outlives its lane");
}

void StartConfig() {
    {
        SystemWorkQueue queue;
        Check(queue.Start(Config(true)), "two-lane start");
        Check(queue.IsRunning(), "running after start");
        const auto creations = swq_host::Creations();
        Check(creations.size() == 2, "exactly two lanes created");
        Check(creations[0].name == "sys_work" && creations[0].caps == kInternalCaps &&
              creations[0].stack_bytes == 6144, "internal lane stack is internal SRAM");
        Check(creations[1].name == "sys_work_io" && creations[1].caps == kPsramCaps &&
              creations[1].stack_bytes == 4096, "ordinary lane stack is PSRAM");
        for (const auto& creation : creations) {
            Check(creation.priority == 5 && creation.core == 1, "configured priority and core");
        }
        Check(retirement_host::Snapshot().last_stack_bytes == 4096, "real WithCaps got the depth");
        const auto semaphores = swq_host::Semaphores();
        Check(semaphores.allocated == 1 && semaphores.live == 1 &&
              semaphores.last_owner == "sys_work",
              "only the internal lane owns an LwIP semaphore, taken before Start returns");
        const auto allocations = retirement_host::Snapshot().allocation_calls;
        Job job;
        Check(queue.Post(WorkLane::kInternal, ItemFor(job)) == PostResult::kQueued, "post");
        Await([&] { return job.runs == 1; }, "item ran");
        Check(queue.Stop(WorkStopMode::kDrain), "stop");
        Check(retirement_host::Snapshot().allocation_calls == allocations,
              "Post, run and Stop allocate nothing");
        const auto after = swq_host::Semaphores();
        Check(after.freed == 1 && after.live == 0, "internal lane frees its semaphore once");
        Check(!queue.IsRunning(), "stopped");
        Check(!queue.Start(Config(true)), "a stopped queue never restarts");
        Check(queue.Stop(WorkStopMode::kDrain), "repeated Stop is a no-op");
    }
    {
        SystemWorkQueue unused;
        Check(unused.Stop(WorkStopMode::kCancel), "Stop before Start succeeds");
        Check(!unused.Start(Config(false)), "Start after Stop is refused");
        SystemWorkQueue invalid;
        SystemWorkQueueConfig small = Config(false);
        small.internal_stack_bytes = SystemWorkQueue::kMinStackBytes - 1;
        Check(!invalid.Start(small), "undersized internal stack refused");
        small = Config(true);
        small.ordinary_stack_bytes = 512;
        Check(!invalid.Start(small), "undersized ordinary stack refused");
        Check(swq_host::Creations().size() == 2, "invalid config creates nothing");
        Check(invalid.Start(Config(false)), "valid config still starts after refusals");
    }
    CheckReclaimed();
}

void Lanes() {
    SystemWorkQueue queue;
    Check(queue.Start(Config(true)), "start");
    std::mutex order_mutex;
    std::vector<int> order;
    Gate hold;
    std::vector<std::unique_ptr<Job>> jobs;
    for (int index = 0; index < 6; ++index) {
        auto job = std::make_unique<Job>();
        job->id = index;
        job->order_mutex = &order_mutex;
        job->order = &order;
        if (index == 0) job->gate = &hold;
        jobs.push_back(std::move(job));
    }
    Check(queue.Post(WorkLane::kInternal, ItemFor(*jobs[0])) == PostResult::kQueued, "post 0");
    Check(hold.Wait(), "internal lane busy");
    for (int index = 1; index < 5; ++index) {
        Check(queue.Post(WorkLane::kInternal, ItemFor(*jobs[index])) == PostResult::kQueued,
              "post internal");
    }
    Check(queue.Post(WorkLane::kOrdinary, ItemFor(*jobs[5])) == PostResult::kQueued, "ordinary");
    Await([&] { return jobs[5]->runs == 1; }, "ordinary lane is independent of a busy internal lane");
    Check(jobs[5]->lane_task == "sys_work_io", "ordinary item ran on the PSRAM lane");
    hold.Release();
    Await([&] { return jobs[4]->runs == 1; }, "internal items ran");
    {
        std::lock_guard<std::mutex> lock(order_mutex);
        std::vector<int> internal;
        for (int id : order) if (id != 5) internal.push_back(id);
        Check(internal == std::vector<int>({0, 1, 2, 3, 4}), "same-lane FIFO");
    }
    for (int index = 0; index < 5; ++index) {
        Check(jobs[index]->lane_task == "sys_work", "internal items ran on the internal lane");
    }
    const auto stats = queue.Stats();
    Check(stats.ordinary_lane && stats.executed == 6 && stats.pending == 0, "stats count runs");
    Check(stats.internal_stack_min_free != UINT32_MAX &&
          stats.ordinary_stack_min_free != UINT32_MAX, "stack watermark sampled per lane");
    Check(queue.Stop(WorkStopMode::kDrain), "stop");
    CheckExactlyOnce(jobs);

    SystemWorkQueue single;
    Check(single.Start(Config(false)), "internal-only start");
    Check(swq_host::Creations().size() == 3, "internal-only queue creates one lane");
    Job fallback;
    Check(single.Post(WorkLane::kOrdinary, ItemFor(fallback)) == PostResult::kQueued,
          "ordinary post accepted without an ordinary lane");
    Await([&] { return fallback.runs == 1; }, "fallback ran");
    Check(fallback.lane_task == "sys_work", "ordinary work falls back to the internal lane");
    Check(!single.Stats().ordinary_lane, "stats report no ordinary lane");
    Check(single.Stop(WorkStopMode::kDrain), "stop");
    CheckReclaimed();
}

void Capacity() {
    SystemWorkQueue queue;
    Check(queue.Start(Config(false)), "start");
    Gate hold;
    std::vector<std::unique_ptr<Job>> jobs;
    auto blocker = std::make_unique<Job>();
    blocker->gate = &hold;
    Check(queue.Post(WorkLane::kInternal, ItemFor(*blocker)) == PostResult::kQueued, "blocker");
    Check(hold.Wait(), "lane busy");
    jobs.push_back(std::move(blocker));
    const auto allocations = retirement_host::Snapshot().allocation_calls;
    for (size_t index = 0; index < SystemWorkQueue::kCapacity; ++index) {
        jobs.push_back(std::make_unique<Job>());
        Check(queue.Post(WorkLane::kInternal, ItemFor(*jobs.back())) == PostResult::kQueued,
              "fill to capacity");
    }
    Job overflow;
    const auto before = Clock::now();
    Check(queue.Post(WorkLane::kInternal, ItemFor(overflow)) == PostResult::kFull,
          "full queue rejects");
    Check(queue.PostDelayed(WorkLane::kInternal, ItemFor(overflow), 5) == PostResult::kFull,
          "full queue rejects delayed work");
    Check(Clock::now() - before < std::chrono::milliseconds(500), "full Post does not block");
    Check(overflow.runs == 0 && overflow.discards == 0, "rejected item is never called");
    Check(retirement_host::Snapshot().allocation_calls == allocations, "admission never allocates");
    auto stats = queue.Stats();
    Check(stats.pending == SystemWorkQueue::kCapacity &&
          stats.pending_high_water == SystemWorkQueue::kCapacity && stats.rejected_full == 2,
          "stats report fixed capacity and rejections");
    hold.Release();
    Await([&] { return queue.Stats().executed == SystemWorkQueue::kCapacity + 1; }, "drained");
    jobs.push_back(std::make_unique<Job>());
    Check(queue.Post(WorkLane::kInternal, ItemFor(*jobs.back())) == PostResult::kQueued,
          "slots reusable after run");
    Check(queue.Stop(WorkStopMode::kDrain), "stop");
    CheckExactlyOnce(jobs);
    CheckReclaimed();
}

void Admission() {
    SystemWorkQueue queue;
    Job job;
    Check(queue.Post(WorkLane::kInternal, ItemFor(job)) == PostResult::kNotRunning,
          "Post before Start");
    Check(queue.Start(Config(false)), "start");
    Check(queue.Post(WorkLane::kInternal, {nullptr, DiscardJob, &job}) == PostResult::kInvalid,
          "null run");
    Check(queue.Post(static_cast<WorkLane>(7), ItemFor(job)) == PostResult::kInvalid, "bad lane");
    Check(queue.PostDelayed(WorkLane::kInternal, ItemFor(job), 0) == PostResult::kInvalid,
          "zero delay");
    Check(queue.PostDelayed(WorkLane::kInternal, ItemFor(job),
                            SystemWorkQueue::kMaxDelayTicks + 1) == PostResult::kInvalid,
          "delay above bound");
    Check(queue.Cancel(nullptr) == 0, "untagged cancel is a no-op");
    Check(queue.Stop(WorkStopMode::kDrain), "stop");
    Check(queue.Post(WorkLane::kInternal, ItemFor(job)) == PostResult::kNotRunning,
          "Post after Stop");
    Check(job.runs == 0 && job.discards == 0, "refused items never called");
    Check(queue.Stats().pending == 0, "nothing pending");
    CheckReclaimed();
}

void StartFailureAt(int attempt, bool oom, bool ordinary, const char* marker) {
    swq_host::FailCreationAttempt(attempt, oom);
    const auto created = retirement_host::Snapshot().tasks_created;
    SystemWorkQueue queue;
    Check(!queue.Start(Config(ordinary)), marker);
    Check(!queue.IsRunning(), "failed start is not running");
    Job job;
    Check(queue.Post(WorkLane::kInternal, ItemFor(job)) == PostResult::kNotRunning,
          "failed start admits nothing");
    const auto state = retirement_host::Snapshot();
    Check(state.live_tasks == 0 && state.live_task_buffers == 0,
          "failed start leaves no task, stack or TCB");
    Check(swq_host::Semaphores().live == 0, "failed start leaves no LwIP semaphore");
    swq_host::FailCreationAttempt(-1);
    Check(queue.Start(Config(ordinary)), "start retried after failure");
    Check(retirement_host::Snapshot().tasks_created > created, "retry created lanes");
    Check(queue.Post(WorkLane::kInternal, ItemFor(job)) == PostResult::kQueued, "retry admits");
    Await([&] { return job.runs == 1; }, "retry runs work");
    Check(queue.Stop(WorkStopMode::kDrain), "stop");
}

void StartFailure() {
    StartFailureAt(0, false, true, "internal lane creation failure fails Start");
    StartFailureAt(0, true, false, "internal lane OOM in real WithCaps fails Start");
    const auto freed = swq_host::Semaphores().freed;
    StartFailureAt(1, false, true, "ordinary lane failure fails Start");
    // The first, successful internal lane took and must release its semaphore on rollback.
    Check(swq_host::Semaphores().freed >= freed + 2, "rolled-back internal lane freed semaphore");
    StartFailureAt(1, true, true, "ordinary lane OOM in real WithCaps fails Start");
    CheckReclaimed();
}

void SemaphoreFailure() {
    swq_host::FailNextSemaphore();
    SystemWorkQueue queue;
    Check(!queue.Start(Config(true)), "LwIP semaphore OOM fails Start");
    Check(swq_host::Creations().size() == 1, "ordinary lane not attempted after internal failure");
    const auto state = retirement_host::Snapshot();
    Check(state.live_tasks == 0 && state.task_deletes == 1, "failed internal lane reclaimed");
    const auto semaphores = swq_host::Semaphores();
    Check(semaphores.allocated == 0 && semaphores.freed == 0 && semaphores.attempts == 1,
          "no cleanup call re-allocates a semaphore that was never obtained");
    Check(queue.Start(Config(true)), "retry after semaphore OOM");
    Check(swq_host::Semaphores().live == 1, "retry takes the semaphore");
    Check(queue.Stop(WorkStopMode::kCancel), "stop");
    CheckReclaimed();
}

void StopMode(WorkStopMode mode) {
    SystemWorkQueue queue;
    Check(queue.Start(Config(true)), "start");
    Gate hold;
    std::vector<std::unique_ptr<Job>> jobs;
    jobs.push_back(std::make_unique<Job>());
    jobs[0]->gate = &hold;
    Check(queue.Post(WorkLane::kInternal, ItemFor(*jobs[0])) == PostResult::kQueued, "running");
    Check(hold.Wait(), "lane busy");
    for (int index = 0; index < 3; ++index) {
        jobs.push_back(std::make_unique<Job>());
        Check(queue.Post(index == 2 ? WorkLane::kOrdinary : WorkLane::kInternal,
                         ItemFor(*jobs.back())) == PostResult::kQueued, "pending");
    }
    // The ordinary item may already have run; only internal items are surely pending.
    jobs.push_back(std::make_unique<Job>());
    Job& delayed = *jobs.back();
    Check(queue.PostDelayed(WorkLane::kInternal, ItemFor(delayed),
                            SystemWorkQueue::kMaxDelayTicks) == PostResult::kQueued, "delayed");
    std::atomic<bool> stopped{false};
    std::thread stopper([&] { Check(queue.Stop(mode), "stop"); stopped = true; });
    Await([&] { return !queue.IsRunning(); }, "Stop closes admission first");
    Job late;
    Check(queue.Post(WorkLane::kInternal, ItemFor(late)) == PostResult::kNotRunning,
          "no admission while stopping");
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    Check(!stopped, "Stop waits for the running item");
    Await([&] { return delayed.discards == 1; }, "not-yet-due delayed work discarded at Stop");
    hold.Release();
    stopper.join();
    Check(jobs[0]->runs == 1, "running item finishes");
    if (mode == WorkStopMode::kDrain) {
        Check(jobs[1]->runs == 1 && jobs[2]->runs == 1, "drain runs pending due work");
    } else {
        Check(jobs[1]->discards == 1 && jobs[2]->discards == 1, "cancel discards pending work");
    }
    CheckExactlyOnce(jobs);
    const auto stats = queue.Stats();
    Check(stats.pending == 0, "nothing pending after Stop");
    CheckReclaimed();
}
void StopDrain() { StopMode(WorkStopMode::kDrain); }
void StopCancel() { StopMode(WorkStopMode::kCancel); }

int owner_a = 0;
int owner_b = 0;

void CancelTag() {
    SystemWorkQueue queue;
    Check(queue.Start(Config(false)), "start");
    Gate hold;
    Job running;
    running.gate = &hold;
    Check(queue.Post(WorkLane::kInternal, ItemFor(running), &owner_a) == PostResult::kQueued,
          "running A");
    Check(hold.Wait(), "A running");
    std::vector<std::unique_ptr<Job>> jobs;
    for (int index = 0; index < 4; ++index) {
        jobs.push_back(std::make_unique<Job>());
        const void* tag = index % 2 == 0 ? static_cast<const void*>(&owner_a)
                                         : static_cast<const void*>(&owner_b);
        const auto result = index == 3
            ? queue.PostDelayed(WorkLane::kInternal, ItemFor(*jobs.back()), 10000, tag)
            : queue.Post(WorkLane::kInternal, ItemFor(*jobs.back()), tag);
        Check(result == PostResult::kQueued, "tagged posts");
    }
    std::atomic<int> cancelled{-1};
    std::thread canceller([&] { cancelled = static_cast<int>(queue.Cancel(&owner_a)); });
    Await([&] { return jobs[0]->discards == 1 && jobs[2]->discards == 1; },
          "pending A discarded first");
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    Check(cancelled == -1, "Cancel waits for a running item with its tag");
    hold.Release();
    canceller.join();
    Check(cancelled == 2 && running.runs == 1, "Cancel returns discarded count after the run");
    Check(jobs[1]->discards == 0 && jobs[3]->discards == 0, "other tags untouched");
    Await([&] { return jobs[1]->runs == 1; }, "B still runs");
    Check(queue.Cancel(&owner_b) == 1, "delayed B cancelled");
    Check(jobs[3]->discards == 1 && jobs[3]->runs == 0, "cancelled delayed item never runs");
    Check(queue.Stop(WorkStopMode::kDrain), "stop");
    CheckExactlyOnce(jobs);
    CheckReclaimed();
}

void CancelFromWorker(Job& job) {
    job.cancel_result = static_cast<int>(job.queue->Cancel(job.tag));
}

void WorkerCalls() {
    SystemWorkQueue queue;
    Check(queue.Start(Config(true)), "start");
    // A lane-worker Stop would join this very lane; it must be refused without effect.
    Job stopper;
    stopper.extra = [](Job& job) {
        job.stop_result = job.queue->Stop(WorkStopMode::kCancel) ? 1 : 0;
    };
    stopper.queue = &queue;
    Check(queue.Post(WorkLane::kInternal, ItemFor(stopper)) == PostResult::kQueued, "stopper");
    Await([&] { return stopper.runs == 1; }, "worker Stop returns");
    Check(stopper.stop_result == 0, "Stop from a lane worker is refused");
    Check(queue.IsRunning(), "refused Stop has no effect");
    // Each lane cancels a tag the other lane is running; neither may wait.
    Gate internal_hold, ordinary_hold;
    Job internal_job, ordinary_job;
    internal_job.gate = &internal_hold;
    ordinary_job.gate = &ordinary_hold;
    internal_job.extra = CancelFromWorker;
    ordinary_job.extra = CancelFromWorker;
    internal_job.queue = ordinary_job.queue = &queue;
    internal_job.tag = &owner_b;
    ordinary_job.tag = &owner_a;
    Check(queue.Post(WorkLane::kInternal, ItemFor(internal_job), &owner_a) == PostResult::kQueued,
          "internal");
    Check(queue.Post(WorkLane::kOrdinary, ItemFor(ordinary_job), &owner_b) == PostResult::kQueued,
          "ordinary");
    Check(internal_hold.Wait() && ordinary_hold.Wait(), "both lanes running");
    internal_hold.Release();
    ordinary_hold.Release();
    Await([&] { return internal_job.runs == 1 && ordinary_job.runs == 1; },
          "cross-lane Cancel from workers does not deadlock");
    Check(internal_job.cancel_result == 0 && ordinary_job.cancel_result == 0,
          "nothing pending to cancel");
    Job self;
    self.extra = [](Job& job) { job.cancel_result = static_cast<int>(job.queue->Cancel(job.tag)); };
    self.queue = &queue;
    self.tag = &owner_a;
    Check(queue.Post(WorkLane::kInternal, ItemFor(self), &owner_a) == PostResult::kQueued, "self");
    Await([&] { return self.runs == 1; }, "self-cancel returns without waiting for itself");
    Job posted;
    Job poster;
    poster.extra = [](Job& job) {
        job.cancel_result = static_cast<int>(job.queue->Post(WorkLane::kOrdinary,
                                                            {RunJob, DiscardJob,
                                                             const_cast<void*>(job.tag)}));
    };
    poster.queue = &queue;
    poster.tag = &posted;
    Check(queue.Post(WorkLane::kInternal, ItemFor(poster)) == PostResult::kQueued, "poster");
    Await([&] { return posted.runs == 1; }, "a lane worker can Post to another lane");
    Check(poster.cancel_result == static_cast<int>(PostResult::kQueued), "worker Post accepted");
    Check(queue.Stop(WorkStopMode::kDrain), "external stop");
    CheckReclaimed();
}

void Delayed() {
    SystemWorkQueue queue;
    Check(queue.Start(Config(false)), "start");
    std::mutex order_mutex;
    std::vector<int> order;
    Job later, sooner, now;
    for (auto* job : {&later, &sooner, &now}) {
        job->order_mutex = &order_mutex;
        job->order = &order;
    }
    later.id = 3;
    sooner.id = 2;
    now.id = 1;
    const auto posted = Clock::now();
    Check(queue.PostDelayed(WorkLane::kInternal, ItemFor(later), 80) == PostResult::kQueued, "80");
    Check(queue.PostDelayed(WorkLane::kInternal, ItemFor(sooner), 30) == PostResult::kQueued, "30");
    Check(queue.Post(WorkLane::kInternal, ItemFor(now)) == PostResult::kQueued, "now");
    Await([&] { return later.runs == 1; }, "delayed items run");
    Check(order == std::vector<int>({1, 2, 3}), "immediate first, then by due tick");
    // Host ticks truncate milliseconds, so a due tick can land up to 1 ms early.
    Check(sooner.ran_at - posted >= std::chrono::milliseconds(29), "30-tick item not early");
    Check(later.ran_at - posted >= std::chrono::milliseconds(79), "80-tick item not early");
    // The due tick wraps past UINT32_MAX; it must run after the delay, not at once or never.
    swq_host::SetCurrentTick(UINT32_MAX - 10);
    Job wrapped;
    const auto wrap_posted = Clock::now();
    Check(queue.PostDelayed(WorkLane::kInternal, ItemFor(wrapped), 40) == PostResult::kQueued,
          "wrapping delay");
    Await([&] { return wrapped.runs == 1; }, "wrapped delay runs");
    Check(wrapped.ran_at - wrap_posted >= std::chrono::milliseconds(39), "wrapped delay not early");
    Check(queue.Stop(WorkStopMode::kDrain), "stop");
    CheckReclaimed();
}

// A poster can be preempted between slot admission and its notify. Stop must not let
// the lane retire (and its TCB be freed) while that poster still holds the handle.
void PosterRace() {
    SystemWorkQueue queue;
    Check(queue.Start(Config(false)), "start");
    Gate notify;
    swq_host::HoldNextExternalNotify(&notify);
    Job job;
    std::thread poster([&] {
        Check(queue.Post(WorkLane::kInternal, ItemFor(job)) == PostResult::kQueued, "post");
    });
    Check(notify.Wait(), "poster held before notify");
    std::atomic<bool> stopped{false};
    std::thread stopper([&] { Check(queue.Stop(WorkStopMode::kDrain), "stop"); stopped = true; });
    Await([&] { return job.runs == 1; }, "lane drains the admitted item");
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    Check(!stopped && retirement_host::Snapshot().task_deletes == 0,
          "lane outlives a poster that still holds its handle");
    notify.Release();
    poster.join();
    stopper.join();
    Check(job.runs == 1 && job.discards == 0, "item ran exactly once");
    CheckReclaimed();
}

void Concurrent(WorkStopMode mode) {
    SystemWorkQueue queue;
    Check(queue.Start(Config(true)), "start");
    constexpr int kThreads = 4;
    constexpr int kPerThread = 200;
    std::vector<std::unique_ptr<Job>> jobs(kThreads * kPerThread);
    for (auto& job : jobs) job = std::make_unique<Job>();
    std::vector<std::vector<Job*>> accepted(kThreads);
    std::atomic<bool> go{false};
    std::vector<std::thread> posters;
    for (int thread = 0; thread < kThreads; ++thread) {
        posters.emplace_back([&, thread] {
            while (!go) std::this_thread::yield();
            for (int index = 0; index < kPerThread; ++index) {
                Job& job = *jobs[thread * kPerThread + index];
                const auto lane = index % 2 ? WorkLane::kOrdinary : WorkLane::kInternal;
                const auto result = index % 7 == 0
                    ? queue.PostDelayed(lane, ItemFor(job), 1 + index % 3, &owner_a)
                    : queue.Post(lane, ItemFor(job), &owner_b);
                if (result == PostResult::kQueued) accepted[thread].push_back(&job);
                else Check(result == PostResult::kFull || result == PostResult::kNotRunning,
                           "only full or stopped rejections");
                if (index % 50 == 0) queue.Cancel(&owner_a);
            }
        });
    }
    go = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    Check(queue.Stop(mode), "stop under contention");
    for (auto& poster : posters) poster.join();
    size_t total = 0;
    for (const auto& list : accepted) {
        total += list.size();
        for (const Job* job : list) {
            Check(job->runs + job->discards == 1, "accepted item called exactly once");
        }
    }
    for (const auto& job : jobs) Check(job->runs + job->discards <= 1, "no item called twice");
    const auto stats = queue.Stats();
    Check(stats.executed + stats.discarded == total, "stats match accepted items");
    Check(stats.pending == 0, "nothing pending after Stop");
    CheckReclaimed();
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    swq_host::Reset();
    const char* scenario = argv[1];
    if (!std::strcmp(scenario, "start_config")) StartConfig();
    else if (!std::strcmp(scenario, "lanes")) Lanes();
    else if (!std::strcmp(scenario, "capacity")) Capacity();
    else if (!std::strcmp(scenario, "admission")) Admission();
    else if (!std::strcmp(scenario, "start_failure")) StartFailure();
    else if (!std::strcmp(scenario, "semaphore_failure")) SemaphoreFailure();
    else if (!std::strcmp(scenario, "stop_drain")) StopDrain();
    else if (!std::strcmp(scenario, "stop_cancel")) StopCancel();
    else if (!std::strcmp(scenario, "cancel_tag")) CancelTag();
    else if (!std::strcmp(scenario, "worker_calls")) WorkerCalls();
    else if (!std::strcmp(scenario, "delayed")) Delayed();
    else if (!std::strcmp(scenario, "poster_race")) PosterRace();
    else if (!std::strcmp(scenario, "concurrent_drain")) Concurrent(WorkStopMode::kDrain);
    else if (!std::strcmp(scenario, "concurrent_cancel")) Concurrent(WorkStopMode::kCancel);
    else return 2;
    swq_host::Reset();
    std::printf("PASS %s\n", scenario);
}
