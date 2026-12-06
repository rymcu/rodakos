#include "test_framework.h"
#include "host_runtime.h"
#include "task_retirement_host.h"
#include "phone_os/camera_service.h"
#include "phone_os/display_service.h"
#include "phone_os/webrtc_camera_service.h"
#include "phone_os/webrtc_display_service.h"
#include "phone_os/task-retirement.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>

namespace {
namespace host = rodakos_test::display_host;
using namespace std::chrono_literals;

struct ResetHost { ResetHost() { host::Reset(); } };
struct Fixture {
    ResetHost reset;
    rodakos::CameraService camera;
    rodakos::DisplayService display;
    rodakos::WebRtcCameraService camera_peer{&camera};
    rodakos::WebRtcDisplayService display_peer{&display};
    uint64_t nonce = 0;

    ~Fixture() {
        camera_peer.Stop();
        display_peer.Stop();
        host::JoinTasks();
    }
    bool Start(bool camera_kind, std::function<void(esp_peer_state_t)> callback = {}) {
        if (camera_kind) return camera_peer.Start({}, [](auto, auto&&) {}, std::move(callback));
        rodakos::WebRtcDisplayService::Config config;
        config.stream_lease = std::make_shared<rodakos::StreamLease>(1, 1, ++nonce, "retirement");
        return display_peer.Start(config, [](auto, auto&&) {}, std::move(callback));
    }
    void Stop(bool camera_kind) {
        if (camera_kind) camera_peer.Stop();
        else display_peer.Stop();
    }
    bool Running(bool camera_kind) {
        return camera_kind ? camera_peer.IsRunning() : display_peer.IsRunning();
    }
    uint32_t Observe(bool camera_kind) {
        return camera_kind ? static_cast<uint32_t>(camera_peer.ObserveLifecycle())
                           : static_cast<uint32_t>(display_peer.ObserveLifecycle());
    }
};

constexpr uint32_t kIdle =
    static_cast<uint32_t>(rodakos::WebRtcCameraService::LifecycleObservation::kIdle);
constexpr uint32_t kUnsettled =
    static_cast<uint32_t>(rodakos::WebRtcCameraService::LifecycleObservation::kUnsettled);
constexpr uint32_t kRunning =
    static_cast<uint32_t>(rodakos::WebRtcCameraService::LifecycleObservation::kRunning);
static_assert(kUnsettled ==
              static_cast<uint32_t>(rodakos::WebRtcDisplayService::LifecycleObservation::kUnsettled));
constexpr uint32_t kNoAnswer = 0xffffffffu;

// Asks from another thread so a getter that takes the owner's lock is reported, not hung on.
struct OffThreadRead {
    std::atomic<uint32_t> value{kNoAnswer};
    std::thread thread;
    template <typename F> explicit OffThreadRead(F read)
        : thread([this, read] { value = read(); }) {}
    ~OffThreadRead() { thread.join(); }
};

template <typename F> bool Wait(F&& predicate, std::chrono::milliseconds timeout = 2500ms) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) return true;
        std::this_thread::sleep_for(1ms);
    }
    return predicate();
}
}  // namespace

namespace {
void CheckNoCleanupAllocation(bool camera_kind) {
    Fixture fixture;
    retirement_host::RejectCleanupTask(true);
    RODAK_CHECK(fixture.Start(camera_kind));
    fixture.Stop(camera_kind);
    host::JoinTasks();
    const auto tasks = retirement_host::Snapshot();
    RODAK_CHECK_EQ(tasks.cleanup_create_attempts, 0u);
    RODAK_CHECK_EQ(tasks.task_deletes, 1u);
    RODAK_CHECK_EQ(tasks.live_tasks, 0u);
    RODAK_CHECK_EQ(tasks.live_task_buffers, 0u);
}
}  // namespace
RODAK_TEST("retirement camera peer exits without allocating an IDF cleanup task") {
    CheckNoCleanupAllocation(true);
}
RODAK_TEST("retirement display peer exits without allocating an IDF cleanup task") {
    CheckNoCleanupAllocation(false);
}

namespace {
retirement_host::Gate* delete_gate = nullptr;
void ParkBeforeDelete(TaskHandle_t) {
    if (delete_gate != nullptr) delete_gate->Enter();
}
}  // namespace

RODAK_TEST("retirement peer late Stop waits for callback destruction and allows self Stop") {
    for (bool camera_kind : {false, true}) {
        Fixture fixture;
        retirement_host::Gate destructor;
        std::atomic<size_t> callbacks{0};
        auto token = std::shared_ptr<int>(new int(1), [&](int* value) {
            delete value;
            destructor.Enter();
        });
        std::function<void(esp_peer_state_t)> callback = [&, token](auto) {
            fixture.Stop(camera_kind);
            ++callbacks;
        };
        token.reset();
        RODAK_CHECK(fixture.Start(camera_kind, std::move(callback)));
        host::EmitState(host::LatestPeer(), ESP_PEER_STATE_DISCONNECTED);
        const bool legacy_running_after_request = fixture.Running(camera_kind);
        const uint32_t requested = fixture.Observe(camera_kind);
        host::RunPeerTasks();
        const bool entered = destructor.Wait();
        // Display publishes idle after native cleanup while the old stack is still live. Camera
        // settles only after its captured targets are destroyed, so it is unsettled here.
        const uint32_t native_cleanup_done = fixture.Observe(camera_kind);
        // Camera refuses a replacement while the old generation destroys its targets.
        const bool admitted_during_cleanup = camera_kind && fixture.Start(camera_kind);
        if (admitted_during_cleanup) fixture.Stop(camera_kind);
        std::atomic<bool> returned{false};
        std::thread stopping([&] { fixture.Stop(camera_kind); returned = true; });
        std::this_thread::sleep_for(30ms);
        rodakos::PumpTaskRetirements();
        const bool returned_early = returned.load();
        const size_t deleted_early = retirement_host::Snapshot().task_deletes;
        destructor.Release();
        stopping.join();
        host::JoinTasks();
        const uint32_t settled = fixture.Observe(camera_kind);
        const size_t deleted_after = retirement_host::Snapshot().task_deletes;
        const bool replacement_after = camera_kind && fixture.Start(camera_kind);
        if (replacement_after) fixture.Stop(camera_kind);
        // A Stop that did not join leaves the replacement's task parked; release it so a missed
        // join fails its assertion below instead of aborting the fixture.
        host::RunPeerTasks();
        host::JoinTasks();
        RODAK_CHECK(entered);
        RODAK_CHECK_EQ(callbacks.load(), 1u);
        RODAK_CHECK(legacy_running_after_request);
        RODAK_CHECK_EQ(requested, kUnsettled);
        RODAK_CHECK_EQ(native_cleanup_done, camera_kind ? kUnsettled : kIdle);
        RODAK_CHECK_FALSE(admitted_during_cleanup);
        RODAK_CHECK_FALSE(returned_early);
        RODAK_CHECK_EQ(deleted_early, 0u);
        RODAK_CHECK_EQ(settled, kIdle);
        RODAK_CHECK_EQ(deleted_after, 1u);
        if (camera_kind) {
            RODAK_CHECK(replacement_after);
            RODAK_CHECK_EQ(retirement_host::Snapshot().task_deletes, 2u);
        }
        RODAK_CHECK_EQ(retirement_host::Snapshot().live_task_buffers, 0u);
    }
}

RODAK_TEST("retirement peer Stop joins old generation while callback destructor starts replacement") {
    for (bool camera_kind : {false, true}) {
        Fixture fixture;
        retirement_host::Gate destructor;
        std::atomic<bool> replacement_started{false};
        auto token = std::shared_ptr<int>(new int(1), [&](int* value) {
            delete value;
            replacement_started = fixture.Start(camera_kind);
            destructor.Enter();
        });
        std::function<void(esp_peer_state_t)> callback = [token](auto) {};
        token.reset();
        RODAK_CHECK(fixture.Start(camera_kind, std::move(callback)));
        const auto old_peer = host::LatestPeer();
        std::atomic<bool> old_joined{false};
        retirement_host::Gate delete_park;
        if (camera_kind) {
            delete_gate = &delete_park;
            retirement_host::SetBeforeDeleteHook(ParkBeforeDelete);
        }
        std::thread stopping([&] { fixture.Stop(camera_kind); old_joined = true; });
        const bool entered = destructor.Wait();
        const bool replacement_running = fixture.Running(camera_kind);
        const bool returned_early = old_joined.load();
        destructor.Release();
        // Camera refused the destructor's Start. Its old generation settles, returns, and parks
        // before its task delete, with the external Stop still joining the old ticket: the
        // replacement is admitted only now, and the old Stop must not join it.
        bool parked_before_delete = true;
        uint32_t settled_before_replacement = kNoAnswer;
        bool replacement_after = false;
        if (camera_kind) {
            parked_before_delete = delete_park.Wait();
            settled_before_replacement = fixture.Observe(camera_kind);
            replacement_after = fixture.Start(camera_kind);
            delete_park.Release();
        }
        const bool joined_old_only = Wait([&] { return old_joined.load(); }, 500ms);
        // The predecessor's cleanup has fully returned and must not have overwritten this.
        const uint32_t replacement_observed = fixture.Observe(camera_kind);
        // Always release the replacement before reporting a failed assertion so
        // a cross-generation negative control does not merely time out.
        fixture.Stop(camera_kind);
        stopping.join();
        host::JoinTasks();
        retirement_host::SetBeforeDeleteHook(nullptr);
        delete_gate = nullptr;
        RODAK_CHECK(entered);
        if (camera_kind) {
            RODAK_CHECK_FALSE(replacement_started.load());
            RODAK_CHECK_FALSE(replacement_running);
            RODAK_CHECK(parked_before_delete);
            RODAK_CHECK_EQ(settled_before_replacement, kIdle);
            RODAK_CHECK(replacement_after);
        } else {
            RODAK_CHECK(replacement_started.load());
            RODAK_CHECK(replacement_running);
        }
        RODAK_CHECK_FALSE(returned_early);
        RODAK_CHECK(joined_old_only);
        RODAK_CHECK_EQ(replacement_observed, kRunning);
        RODAK_CHECK_EQ(fixture.Observe(camera_kind), kIdle);
        RODAK_CHECK(host::IsClosed(old_peer));
        RODAK_CHECK_EQ(retirement_host::Snapshot().task_deletes, 2u);
        RODAK_CHECK_EQ(retirement_host::Snapshot().live_task_buffers, 0u);
    }
}

RODAK_TEST("retirement autonomous peer failure is reclaimed by permanent pump without Stop") {
    for (bool camera_kind : {false, true}) {
        Fixture fixture;
        retirement_host::RejectCleanupTask(true);
        std::atomic<size_t> callbacks{0};
        RODAK_CHECK(fixture.Start(camera_kind, [&](auto state) {
            if (state == ESP_PEER_STATE_CONNECT_FAILED) ++callbacks;
        }));
        const auto peer = host::LatestPeer();
        host::SetMainLoopResult(ESP_PEER_ERR_NO_MEM);
        host::RunPeerTasks();
        const bool reclaimed = Wait([&] {
            rodakos::PumpTaskRetirements();
            return retirement_host::Snapshot().task_deletes == 1;
        });
        RODAK_CHECK(reclaimed);
        RODAK_CHECK_EQ(callbacks.load(), 1u);
        RODAK_CHECK(host::IsClosed(peer));
        RODAK_CHECK_FALSE(fixture.Running(camera_kind));
        RODAK_CHECK_EQ(fixture.Observe(camera_kind), kIdle);
        RODAK_CHECK(fixture.Start(camera_kind));
        RODAK_CHECK_EQ(fixture.Observe(camera_kind), kRunning);
        fixture.Stop(camera_kind);
        RODAK_CHECK_EQ(fixture.Observe(camera_kind), kIdle);
        RODAK_CHECK_EQ(retirement_host::Snapshot().cleanup_create_attempts, 0u);
        RODAK_CHECK_EQ(retirement_host::Snapshot().live_task_buffers, 0u);
    }
}

RODAK_TEST("camera peer without an open channel closes at the connect deadline and allows retry") {
    // Reproduces the device case where DTLS returned ALLOC_FAILED and then retried with
    // unexpected-message errors: esp_peer kept main_loop healthy and never reported a
    // terminal state, so the session held the peer and camera indefinitely.
    Fixture fixture;
    retirement_host::RejectCleanupTask(true);
    std::atomic<size_t> failed{0};
    std::atomic<size_t> terminal{0};
    rodakos::WebRtcCameraService::Config config;
    // The host clock is real time plus an offset, so leave seconds of margin for test runtime.
    config.connect_timeout_ms = 10000;
    RODAK_CHECK(fixture.camera_peer.Start(config, [](auto, auto&&) {}, [&](auto state) {
        ++terminal;
        if (state == ESP_PEER_STATE_CONNECT_FAILED) ++failed;
    }));
    const auto peer = host::LatestPeer();
    host::RunPeerTasks();
    RODAK_CHECK(host::WaitForMainLoops(3));
    RODAK_CHECK(fixture.camera_peer.IsRunning());
    RODAK_CHECK_EQ(terminal.load(), 0u);
    host::AdvanceTimeUs(7000000);
    RODAK_CHECK(host::WaitForMainLoops(host::MainLoopCount() + 3));
    RODAK_CHECK(fixture.camera_peer.IsRunning());
    RODAK_CHECK_EQ(terminal.load(), 0u);
    host::AdvanceTimeUs(4000000);
    const bool reclaimed = Wait([&] {
        rodakos::PumpTaskRetirements();
        return retirement_host::Snapshot().task_deletes == 1;
    });
    RODAK_CHECK(reclaimed);
    RODAK_CHECK_EQ(failed.load(), 1u);
    RODAK_CHECK_EQ(terminal.load(), 1u);
    RODAK_CHECK(host::IsClosed(peer));
    RODAK_CHECK_FALSE(fixture.camera_peer.IsRunning());
    RODAK_CHECK_EQ(static_cast<uint32_t>(fixture.camera_peer.ObserveLifecycle()), kIdle);
    RODAK_CHECK_FALSE(fixture.camera.preview_running);
    RODAK_CHECK_FALSE(fixture.camera.jpeg_running);
    RODAK_CHECK_EQ(retirement_host::Snapshot().live_task_buffers, 0u);

    RODAK_CHECK(fixture.camera_peer.Start(config, [](auto, auto&&) {}, {}));
    RODAK_CHECK(host::LatestPeer() != peer);
    fixture.camera_peer.Stop();
}

RODAK_TEST("camera peer with an open JPEG channel is not closed by the connect deadline") {
    Fixture fixture;
    std::atomic<size_t> terminal{0};
    rodakos::WebRtcCameraService::Config config;
    config.connect_timeout_ms = 10000;
    RODAK_CHECK(fixture.camera_peer.Start(config, [](auto, auto&&) {}, [&](auto) { ++terminal; }));
    const auto peer = host::LatestPeer();
    host::OpenCameraChannel(peer, 1);
    RODAK_CHECK(fixture.camera_peer.IsChannelOpen());
    host::RunPeerTasks();
    host::AdvanceTimeUs(60000000);
    RODAK_CHECK(host::WaitForMainLoops(host::MainLoopCount() + 5));
    RODAK_CHECK(fixture.camera_peer.IsRunning());
    RODAK_CHECK_FALSE(host::IsClosed(peer));
    RODAK_CHECK_EQ(terminal.load(), 0u);
    fixture.camera_peer.Stop();
    RODAK_CHECK_EQ(terminal.load(), 1u);
}

RODAK_TEST("camera peer rejects a zero connect deadline before touching media") {
    Fixture fixture;
    rodakos::WebRtcCameraService::Config config;
    config.connect_timeout_ms = 0;
    RODAK_CHECK_FALSE(fixture.camera_peer.Start(config, [](auto, auto&&) {}, {}));
    RODAK_CHECK_FALSE(fixture.camera.preview_running);
    RODAK_CHECK(host::LatestPeer() == nullptr);
}

RODAK_TEST("retirement peer concurrent Stop and pump delete one original task") {
    for (bool camera_kind : {false, true}) {
        Fixture fixture;
        retirement_host::Gate destructor;
        auto token = std::shared_ptr<int>(new int(1), [&](int* value) {
            delete value;
            destructor.Enter();
        });
        std::function<void(esp_peer_state_t)> callback = [token](auto) {};
        token.reset();
        RODAK_CHECK(fixture.Start(camera_kind, std::move(callback)));
        host::EmitState(host::LatestPeer(), ESP_PEER_STATE_DISCONNECTED);
        host::RunPeerTasks();
        const bool entered = destructor.Wait();
        std::atomic<size_t> joined{0};
        std::thread first([&] { fixture.Stop(camera_kind); ++joined; });
        std::thread second([&] { fixture.Stop(camera_kind); ++joined; });
        std::thread pump([&] {
            while (joined.load() != 2) {
                rodakos::PumpTaskRetirements();
                std::this_thread::sleep_for(1ms);
            }
        });
        destructor.Release();
        first.join();
        second.join();
        pump.join();
        host::JoinTasks();
        RODAK_CHECK(entered);
        RODAK_CHECK_EQ(joined.load(), 2u);
        RODAK_CHECK_EQ(retirement_host::Snapshot().task_deletes, 1u);
        RODAK_CHECK_EQ(retirement_host::Snapshot().live_task_buffers, 0u);
    }
}

namespace {
retirement_host::Gate* start_pause = nullptr;
void PauseStartBeforeTaskPublication(TaskHandle_t) { start_pause->Enter(); }

struct PausedAnswers {
    uint32_t lock_free = kNoAnswer;
    bool locked_getter_blocked = false;
    uint32_t locked_getter = kNoAnswer;
};

// While the owner is paused holding its service lock, ask both getters from other threads.
// Release always happens before the readers are joined, so a lock-taking getter fails the
// check instead of hanging the suite.
PausedAnswers AskWhilePaused(Fixture& fixture, bool camera_kind, retirement_host::Gate& pause) {
    PausedAnswers answers;
    OffThreadRead observer([&] { return fixture.Observe(camera_kind); });
    OffThreadRead legacy([&] { return static_cast<uint32_t>(fixture.Running(camera_kind)); });
    Wait([&] { return observer.value.load() != kNoAnswer; }, 500ms);
    answers.lock_free = observer.value.load();
    // Give the locked getter the same chance to answer; it must still be waiting.
    std::this_thread::sleep_for(50ms);
    answers.locked_getter = legacy.value.load();
    answers.locked_getter_blocked = answers.locked_getter == kNoAnswer;
    pause.Release();
    return answers;
}
}  // namespace

RODAK_TEST("lifecycle observation answers while Start holds the service lock in native setup") {
    for (bool camera_kind : {false, true}) {
        Fixture fixture;
        retirement_host::Gate pause;
        start_pause = &pause;
        // The pause runs inside xTaskCreateWithCaps, after running_ is set under mutex_. The
        // hook needs the new task started so it can reach its publication wait.
        retirement_host::SetAutoStart(true);
        retirement_host::SetBeforeCreateReturnsHook(PauseStartBeforeTaskPublication);
        std::atomic<bool> started{false};
        std::thread starting([&] { started = fixture.Start(camera_kind); });
        const bool paused = pause.Wait();
        const auto answers = AskWhilePaused(fixture, camera_kind, pause);
        starting.join();
        retirement_host::SetBeforeCreateReturnsHook(nullptr);
        retirement_host::SetAutoStart(false);
        start_pause = nullptr;
        RODAK_CHECK(paused);
        RODAK_CHECK(answers.locked_getter_blocked);
        RODAK_CHECK_EQ(answers.lock_free, kUnsettled);
        RODAK_CHECK(started.load());
        RODAK_CHECK_EQ(fixture.Observe(camera_kind), kRunning);
        fixture.Stop(camera_kind);
        RODAK_CHECK_EQ(fixture.Observe(camera_kind), kIdle);
    }
}

RODAK_TEST("lifecycle observation answers while the terminal callback runs") {
    for (bool camera_kind : {false, true}) {
        Fixture fixture;
        retirement_host::Gate pause;
        std::atomic<bool> reentrant_start{true};
        std::atomic<uint32_t> after_reentry{kNoAnswer};
        RODAK_CHECK(fixture.Start(camera_kind, [&](auto) {
            // Same-thread reentry passes the recursive lock; Start must refuse it without
            // replacing the predecessor's unsettled observation.
            reentrant_start = fixture.Start(camera_kind);
            after_reentry = fixture.Observe(camera_kind);
            pause.Enter();
        }));
        std::thread stopping([&] { fixture.Stop(camera_kind); });
        const bool paused = pause.Wait();
        const auto answers = AskWhilePaused(fixture, camera_kind, pause);
        stopping.join();
        RODAK_CHECK(paused);
        // Both peers publish with no lock held, so the locked getter answers from another thread
        // with the already-cleared legacy flag.
        RODAK_CHECK_EQ(answers.locked_getter, 0u);
        RODAK_CHECK_EQ(answers.lock_free, kUnsettled);
        RODAK_CHECK_FALSE(reentrant_start.load());
        RODAK_CHECK_EQ(after_reentry.load(), kUnsettled);
        RODAK_CHECK_FALSE(fixture.Running(camera_kind));
        RODAK_CHECK_EQ(fixture.Observe(camera_kind), kIdle);
    }
}

RODAK_TEST("lifecycle observation stays a known value and settles with the legacy flag across cycles") {
    for (bool camera_kind : {false, true}) {
        Fixture fixture;
        std::atomic<bool> done{false};
        std::atomic<uint32_t> unknown{0};
        std::thread reader([&] {
            while (!done.load()) {
                const uint32_t value = fixture.Observe(camera_kind);
                if (value != kIdle && value != kUnsettled && value != kRunning) ++unknown;
            }
        });
        bool settled = true;
        for (int cycle = 0; cycle < 20; ++cycle) {
            settled = settled && fixture.Start(camera_kind);
            settled = settled && fixture.Observe(camera_kind) == kRunning && fixture.Running(camera_kind);
            fixture.Stop(camera_kind);
            settled = settled && fixture.Observe(camera_kind) == kIdle && !fixture.Running(camera_kind);
        }
        done = true;
        reader.join();
        RODAK_CHECK(settled);
        RODAK_CHECK_EQ(unknown.load(), 0u);
    }
}

namespace {
std::atomic<retirement_host::Gate*> worker_park{nullptr};
std::atomic<bool> request_stop_in_start{false};
void ParkWorkersBeforePublication(TickType_t) {
    // Outside a worker this matches the fixture's default hook, so it may stay installed.
    if (!retirement_host::IsWorkerTask()) retirement_host::RunTasks();
    else if (auto* park = worker_park.load()) park->Enter();
}
void RequestStopInsideStart(TaskHandle_t) {
    // Runs on the Start thread while it still holds the service lock, like a terminal state
    // that esp_peer reports synchronously during setup.
    if (request_stop_in_start) host::EmitState(host::LatestPeer(), ESP_PEER_STATE_DISCONNECTED);
}
}  // namespace

RODAK_TEST("lifecycle observation stays unsettled when a stop is requested inside Start") {
    for (bool camera_kind : {false, true}) {
        Fixture fixture;
        retirement_host::Gate park;
        worker_park = &park;
        request_stop_in_start = true;
        std::atomic<size_t> terminal{0};
        // The peer task parks before its body, so it cannot finish the stop until released.
        retirement_host::SetAutoStart(true);
        retirement_host::SetDelayHook(ParkWorkersBeforePublication);
        retirement_host::SetBeforeCreateReturnsHook(RequestStopInsideStart);
        const bool started = fixture.Start(camera_kind, [&](auto) { ++terminal; });
        retirement_host::SetBeforeCreateReturnsHook(nullptr);
        request_stop_in_start = false;
        const bool legacy_running = fixture.Running(camera_kind);
        const uint32_t observed_after_start = fixture.Observe(camera_kind);
        park.Release();
        const bool reclaimed = Wait([&] {
            rodakos::PumpTaskRetirements();
            return retirement_host::Snapshot().task_deletes == 1;
        });
        retirement_host::SetAutoStart(false);
        worker_park = nullptr;
        RODAK_CHECK(started);
        RODAK_CHECK(legacy_running);
        RODAK_CHECK_EQ(observed_after_start, kUnsettled);
        RODAK_CHECK(reclaimed);
        RODAK_CHECK_EQ(terminal.load(), 1u);
        RODAK_CHECK_FALSE(fixture.Running(camera_kind));
        RODAK_CHECK_EQ(fixture.Observe(camera_kind), kIdle);
    }
}
