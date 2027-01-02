#include "test_framework.h"
#include "host_runtime.h"
#include "task_retirement_host.h"
#include "phone_os/camera_service.h"
#include "phone_os/stream_lease.h"
#include "phone_os/task-retirement.h"
#include "esp_peer.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

// Only expose scheduling seams in this test TU. The production translation
// unit is separately compiled, unchanged, with its original private header.
#define private public
#include "phone_os/webrtc_camera_service.h"
#undef private

namespace {
namespace host = rodakos_test::display_host;
using Service = rodakos::WebRtcCameraService;
using namespace std::chrono_literals;

constexpr uint32_t kIdle = static_cast<uint32_t>(Service::LifecycleObservation::kIdle);
constexpr uint32_t kUnsettled = static_cast<uint32_t>(Service::LifecycleObservation::kUnsettled);
constexpr uint32_t kRunning = static_cast<uint32_t>(Service::LifecycleObservation::kRunning);

struct Fixture {
    rodakos::CameraService camera;
    Service service{&camera};
    rodakos::StreamLeasePtr lease;
    uint64_t next_nonce = 0;

    Fixture() { host::Reset(); }
    ~Fixture() {
        service.Stop();
        host::JoinTasks();
    }
    Service::Config NewConfig(const char* session = "camera") {
        lease = std::make_shared<rodakos::StreamLease>(1, 1, ++next_nonce, session);
        Service::Config config;
        config.stream_lease = lease;
        return config;
    }
    uint32_t Observe() const { return static_cast<uint32_t>(service.ObserveLifecycle()); }
    int64_t Deadline() {
        std::lock_guard<std::recursive_mutex> lock(service.mutex_);
        return service.connect_deadline_us_;
    }
};

template <typename F> bool WaitUntil(F&& predicate, std::chrono::milliseconds timeout = 1000ms) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) return true;
        std::this_thread::sleep_for(1ms);
    }
    return predicate();
}

bool WaitForReclaim(size_t deletes) {
    return WaitUntil([&] {
        rodakos::PumpTaskRetirements();
        return retirement_host::Snapshot().task_deletes == deletes;
    }, 2500ms);
}

// Records, from another thread, whether either service lock is held at the moment a captured
// target is destroyed. try_lock never waits, so a lock held by the destroying thread is reported.
struct LockProbe {
    std::atomic<size_t> destroyed{0};
    std::atomic<int> service_free{-1};
    std::atomic<int> api_free{-1};
};
using LockProbePtr = std::shared_ptr<LockProbe>;

std::shared_ptr<int> ProbedToken(Service& service, const LockProbePtr& probe) {
    return std::shared_ptr<int>(new int(0), [&service, probe](int* value) {
        delete value;
        std::thread([&service, probe] {
            const bool service_free = service.mutex_.try_lock();
            if (service_free) service.mutex_.unlock();
            const bool api_free = service.peer_api_mutex_.try_lock();
            if (api_free) service.peer_api_mutex_.unlock();
            probe->service_free = service_free ? 1 : 0;
            probe->api_free = api_free ? 1 : 0;
        }).join();
        ++probe->destroyed;
    });
}

// One Start whose own synchronous NEW_CONNECTION callback calls Stop, as a public StateCallback
// may. Shared with that callback so a failed check never leaves it pointing at a dead frame.
struct CancelledStart {
    std::atomic<bool> stop_inside_sdk_returned{false};
    std::atomic<bool> closed_at_reentrant_stop{true};
    std::atomic<size_t> terminal_inside_sdk{1};
    std::atomic<uint32_t> observed_inside_sdk{0};
    std::atomic<size_t> terminal{0};
    std::atomic<int> terminal_state{-1};
    std::atomic<bool> terminal_inside_new_connection{true};
    std::atomic<bool> self_stop_returned{false};
    std::atomic<int> self_restart{-1};
    retirement_host::Gate pause;
};
using CancelledStartPtr = std::shared_ptr<CancelledStart>;

struct CancelledStartResult {
    bool started = true;
    bool paused = false;
    bool answered = false;
    int running = -1;
    int signaled = -1;
    int replaced = -1;
    uint32_t observed_during_terminal = 0;
    bool start_returned_during_terminal = true;
    bool stop_returned_early = true;
    bool stop_returned = false;
    uint32_t observed_after = 0;
    size_t tasks_created = 1;
    esp_peer_handle_t peer = nullptr;
};

// Starts on its own thread, parks inside the terminal callback, then uses public entries and a
// concurrent Stop from other threads. The pause is released before any join, so a lock held
// across the callback fails a check instead of hanging the suite.
CancelledStartResult RunCancelledStart(Fixture& fixture, const CancelledStartPtr& probe) {
    CancelledStartResult result;
    Service& service = fixture.service;
    const Service::Config config = fixture.NewConfig("cancelled-start");
    const size_t tasks_before = retirement_host::Snapshot().tasks_created;
    std::atomic<int> started{-1};
    std::thread starter([&service, config, probe, &started] {
        const bool value = service.Start(config, [](auto, auto&&) {}, [&service, probe](esp_peer_state_t state) {
            if (state == ESP_PEER_STATE_NEW_CONNECTION) {
                service.Stop();
                probe->stop_inside_sdk_returned = true;
                probe->closed_at_reentrant_stop = host::IsClosed(host::LatestPeer());
                probe->terminal_inside_sdk = probe->terminal.load();
                probe->observed_inside_sdk = static_cast<uint32_t>(service.ObserveLifecycle());
                return;
            }
            ++probe->terminal;
            probe->terminal_state = static_cast<int>(state);
            probe->terminal_inside_new_connection = host::InsideNewConnection();
            // The Start owner reenters from its own terminal callback: no self wait, no restart.
            service.Stop();
            probe->self_stop_returned = true;
            probe->self_restart = service.Start({}, [](auto, auto&&) {}) ? 1 : 0;
            // A wrongly admitted restart is stopped here, before this callback returns into the
            // cancelled generation's cleanup, so the failure reports its check instead of hanging.
            if (probe->self_restart.load() == 1) service.Stop();
            probe->pause.Enter();
        });
        started = value ? 1 : 0;
    });
    result.paused = probe->pause.Wait();
    std::atomic<bool> probe_open{result.paused};
    std::atomic<int> running{-1};
    std::atomic<int> signaled{-1};
    std::atomic<int> replaced{-1};
    std::atomic<bool> stop_returned{false};
    std::thread entries([&] {
        running = service.IsRunning() ? 1 : 0;
        const uint8_t sdp[] = {'v', '=', '0'};
        signaled = service.HandleRemoteMessage(ESP_PEER_MSG_TYPE_SDP, sdp, sizeof(sdp)) ? 1 : 0;
        // A broken Stop can hold the outer Start lock until the timeout
        // releases the callback. Starting a peer then races the old cleanup
        // and can strand a task. Leave the timed-out probe unanswered.
        if (!probe_open.load()) return;
        const bool admitted = service.Start({}, [](auto, auto&&) {});
        // A wrongly admitted replacement is stopped before the pause can be released. Otherwise
        // the cancelled generation's settlement would clear the replacement's peer task handle
        // and leave its task parked, turning a functional failure into a hang.
        if (admitted) service.Stop();
        replaced = admitted ? 1 : 0;
    });
    std::thread stopping([&] { service.Stop(); stop_returned = true; });
    result.answered = WaitUntil([&] { return replaced.load() != -1; });
    result.observed_during_terminal = fixture.Observe();
    result.start_returned_during_terminal = started.load() != -1;
    std::this_thread::sleep_for(30ms);
    // An external Stop must wait for this Start generation's cleanup and terminal callback.
    result.stop_returned_early = stop_returned.load();
    probe_open = false;
    probe->pause.Release();
    entries.join();
    stopping.join();
    starter.join();
    result.started = started.load() == 1;
    result.running = running.load();
    result.signaled = signaled.load();
    result.replaced = replaced.load();
    result.stop_returned = stop_returned.load();
    result.observed_after = fixture.Observe();
    result.tasks_created = retirement_host::Snapshot().tasks_created - tasks_before;
    result.peer = host::LatestPeer();
    return result;
}

void CheckCancelledStart(Fixture& fixture, const CancelledStart& probe, const CancelledStartResult& result) {
    // Inside esp_peer_new_connection the reentrant Stop only records the cancel.
    RODAK_CHECK(probe.stop_inside_sdk_returned.load());
    RODAK_CHECK_FALSE(probe.closed_at_reentrant_stop.load());
    RODAK_CHECK_FALSE(host::ClosedInsideNewConnection());
    RODAK_CHECK_EQ(probe.terminal_inside_sdk.load(), 0u);
    RODAK_CHECK_EQ(probe.observed_inside_sdk.load(), kUnsettled);
    RODAK_CHECK_FALSE(result.started);
    RODAK_CHECK_EQ(probe.terminal.load(), 1u);
    RODAK_CHECK_EQ(probe.terminal_state.load(), static_cast<int>(ESP_PEER_STATE_CLOSED));
    RODAK_CHECK(result.paused);
    // The SDK has returned, and the terminal callback runs with no service or peer API lock.
    RODAK_CHECK_FALSE(probe.terminal_inside_new_connection.load());
    RODAK_CHECK(probe.self_stop_returned.load());
    RODAK_CHECK_EQ(probe.self_restart.load(), 0);
    RODAK_CHECK(result.answered);
    RODAK_CHECK_EQ(result.running, 0);
    RODAK_CHECK_EQ(result.signaled, 0);
    RODAK_CHECK_EQ(result.replaced, 0);
    RODAK_CHECK_EQ(result.observed_during_terminal, kUnsettled);
    RODAK_CHECK_FALSE(result.start_returned_during_terminal);
    RODAK_CHECK_FALSE(result.stop_returned_early);
    RODAK_CHECK(result.stop_returned);
    // The cancelled generation never created a peer task; it settles to idle on its own.
    RODAK_CHECK_EQ(result.tasks_created, 0u);
    RODAK_CHECK_EQ(result.observed_after, kIdle);
    RODAK_CHECK(host::IsClosed(result.peer));
    RODAK_CHECK_FALSE(fixture.service.IsRunning());
    RODAK_CHECK_FALSE(fixture.service.IsChannelOpen());
    RODAK_CHECK_FALSE(fixture.camera.preview_running);
    RODAK_CHECK_FALSE(fixture.camera.jpeg_running);
    RODAK_CHECK_EQ(fixture.Deadline(), 0);
    RODAK_CHECK_EQ(fixture.lease.use_count(), 1);
    {
        std::lock_guard<std::recursive_mutex> lock(fixture.service.mutex_);
        RODAK_CHECK(fixture.service.start_owner_ == nullptr);
        RODAK_CHECK(fixture.service.peer_task_ == nullptr);
        RODAK_CHECK(fixture.service.peer_ == nullptr);
        RODAK_CHECK_FALSE(fixture.service.stream_lease_);
        RODAK_CHECK_FALSE(fixture.service.state_callback_);
        RODAK_CHECK_FALSE(fixture.service.signaling_callback_);
    }
    RODAK_CHECK(host::SentSignals().empty());
    RODAK_CHECK_EQ(retirement_host::Snapshot().live_tasks, 0u);
    RODAK_CHECK_EQ(retirement_host::Snapshot().live_task_buffers, 0u);
}

// After a cancelled Start the service admits and runs an ordinary session again.
void CheckStartsAfterCancel(Fixture& fixture, esp_peer_handle_t cancelled_peer) {
    std::atomic<size_t> terminal{0};
    std::atomic<size_t> closed{0};
    RODAK_CHECK(fixture.service.Start(fixture.NewConfig("after-cancel"), [](auto, auto&&) {},
        [&](esp_peer_state_t state) {
            ++terminal;
            if (state == ESP_PEER_STATE_CLOSED) ++closed;
        }));
    const auto peer = host::LatestPeer();
    RODAK_CHECK(peer != cancelled_peer);
    RODAK_CHECK(fixture.service.IsRunning());
    RODAK_CHECK_EQ(fixture.Observe(), kRunning);
    host::OpenCameraChannel(peer, 7);
    RODAK_CHECK(fixture.service.IsChannelOpen());
    fixture.service.Stop();
    host::JoinTasks();
    // The synchronous NEW_CONNECTION is not terminal; only Stop's CLOSED counts as one.
    RODAK_CHECK_EQ(closed.load(), 1u);
    RODAK_CHECK_EQ(terminal.load(), 2u);
    RODAK_CHECK_EQ(fixture.Observe(), kIdle);
}
}  // namespace

RODAK_TEST("camera first Start cancelled inside SDK NEW_CONNECTION defers close and terminal past the SDK") {
    Fixture fixture;
    host::SetNewConnectionState(true);
    {
        std::lock_guard<std::recursive_mutex> lock(fixture.service.mutex_);
        RODAK_CHECK_FALSE(fixture.service.peer_retirement_);
    }
    auto probe = std::make_shared<CancelledStart>();
    const auto result = RunCancelledStart(fixture, probe);
    CheckCancelledStart(fixture, *probe, result);
    CheckStartsAfterCancel(fixture, result.peer);
    RODAK_CHECK_EQ(probe->terminal.load(), 1u);
}

RODAK_TEST("camera second Start cancelled inside SDK NEW_CONNECTION waits for its own generation, not the reclaimed ticket") {
    Fixture fixture;
    host::SetNewConnectionState(true);
    RODAK_CHECK(fixture.service.Start(fixture.NewConfig("first"), [](auto, auto&&) {}));
    const auto first_peer = host::LatestPeer();
    fixture.service.Stop();
    host::JoinTasks();
    RODAK_CHECK(host::IsClosed(first_peer));
    {
        // The predecessor's ticket stays stored, and its task is already deleted and reclaimed.
        std::lock_guard<std::recursive_mutex> lock(fixture.service.mutex_);
        RODAK_CHECK(fixture.service.peer_retirement_);
        RODAK_CHECK(fixture.service.peer_task_ == nullptr);
    }
    RODAK_CHECK_EQ(retirement_host::Snapshot().task_deletes, 1u);
    RODAK_CHECK_EQ(retirement_host::Snapshot().live_tasks, 0u);
    auto probe = std::make_shared<CancelledStart>();
    const auto result = RunCancelledStart(fixture, probe);
    RODAK_CHECK(result.peer != first_peer);
    CheckCancelledStart(fixture, *probe, result);
    RODAK_CHECK_EQ(retirement_host::Snapshot().task_deletes, 1u);
    CheckStartsAfterCancel(fixture, result.peer);
    RODAK_CHECK_EQ(retirement_host::Snapshot().task_deletes, 2u);
}

RODAK_TEST("camera Start cancelled inside a failing SDK NEW_CONNECTION still cleans up and publishes CLOSED once") {
    Fixture fixture;
    host::SetNewConnectionState(true);
    host::SetConnectionResult(ESP_PEER_ERR_FAIL);
    auto probe = std::make_shared<CancelledStart>();
    const auto result = RunCancelledStart(fixture, probe);
    CheckCancelledStart(fixture, *probe, result);
    host::SetConnectionResult(ESP_PEER_ERR_NONE);
    CheckStartsAfterCancel(fixture, result.peer);
    RODAK_CHECK_EQ(probe->terminal.load(), 1u);
}

RODAK_TEST("camera Start passes a synchronous SDK NEW_CONNECTION through without a cancel") {
    Fixture fixture;
    host::SetNewConnectionState(true);
    auto states = std::make_shared<std::vector<int>>();
    auto states_mutex = std::make_shared<std::mutex>();
    RODAK_CHECK(fixture.service.Start(fixture.NewConfig("plain"), [](auto, auto&&) {},
        [states, states_mutex](esp_peer_state_t state) {
            std::lock_guard<std::mutex> lock(*states_mutex);
            states->push_back(static_cast<int>(state));
        }));
    const auto peer = host::LatestPeer();
    RODAK_CHECK_FALSE(host::ClosedInsideNewConnection());
    RODAK_CHECK_FALSE(host::IsClosed(peer));
    RODAK_CHECK_EQ(fixture.Observe(), kRunning);
    {
        std::lock_guard<std::recursive_mutex> lock(fixture.service.mutex_);
        RODAK_CHECK(fixture.service.start_owner_ == nullptr);
        RODAK_CHECK(fixture.service.peer_task_ != nullptr);
    }
    host::RunPeerTasks();
    RODAK_CHECK(host::WaitForMainLoops(2));
    fixture.service.Stop();
    host::JoinTasks();
    RODAK_CHECK(host::IsClosed(peer));
    std::lock_guard<std::mutex> lock(*states_mutex);
    RODAK_CHECK_EQ(states->size(), 2u);
    RODAK_CHECK_EQ((*states)[0], static_cast<int>(ESP_PEER_STATE_NEW_CONNECTION));
    RODAK_CHECK_EQ((*states)[1], static_cast<int>(ESP_PEER_STATE_CLOSED));
}

RODAK_TEST("camera terminal callback runs outside the service and peer API locks") {
    Fixture fixture;
    auto pause = std::make_shared<retirement_host::Gate>();
    auto terminal = std::make_shared<std::atomic<size_t>>(0);
    auto restart_inside_terminal = std::make_shared<std::atomic<int>>(-1);
    Service& service = fixture.service;
    RODAK_CHECK(service.Start(fixture.NewConfig("terminal"), [](auto, auto&&) {},
        [&service, pause, terminal, restart_inside_terminal](esp_peer_state_t) {
            ++*terminal;
            *restart_inside_terminal = service.Start({}, [](auto, auto&&) {}) ? 1 : 0;
            pause->Enter();
        }));
    const auto peer = host::LatestPeer();
    host::EmitState(peer, ESP_PEER_STATE_DISCONNECTED);
    host::RunPeerTasks();
    const bool paused = pause->Wait();
    // Other threads use entries guarded by mutex_ and peer_api_mutex_ while the peer task is
    // parked inside the terminal callback. The pause is released before any join, so a lock
    // still held across the callback fails a check instead of hanging the suite.
    std::atomic<int> running{-1};
    std::atomic<int> signaled{-1};
    std::atomic<int> replaced{-1};
    std::atomic<bool> stop_returned{false};
    std::thread entries([&] {
        running = service.IsRunning() ? 1 : 0;
        const uint8_t sdp[] = {'v', '=', '0'};
        signaled = service.HandleRemoteMessage(ESP_PEER_MSG_TYPE_SDP, sdp, sizeof(sdp)) ? 1 : 0;
        replaced = service.Start({}, [](auto, auto&&) {}) ? 1 : 0;
    });
    std::thread stopping([&] { service.Stop(); stop_returned = true; });
    const bool answered = WaitUntil([&] { return replaced.load() != -1; });
    const uint32_t observed = fixture.Observe();
    std::this_thread::sleep_for(30ms);
    // Stop must still join the old generation, which is inside its terminal callback.
    const bool stop_returned_early = stop_returned.load();
    pause->Release();
    entries.join();
    stopping.join();
    RODAK_CHECK(paused);
    RODAK_CHECK(answered);
    RODAK_CHECK_EQ(running.load(), 0);
    RODAK_CHECK_EQ(signaled.load(), 0);
    RODAK_CHECK_EQ(replaced.load(), 0);
    RODAK_CHECK_EQ(restart_inside_terminal->load(), 0);
    RODAK_CHECK_EQ(observed, kUnsettled);
    RODAK_CHECK_FALSE(stop_returned_early);
    RODAK_CHECK(stop_returned.load());
    const bool reclaimed = WaitForReclaim(1);
    RODAK_CHECK(reclaimed);
    RODAK_CHECK_EQ(terminal->load(), 1u);
    RODAK_CHECK(host::IsClosed(peer));
    RODAK_CHECK_FALSE(fixture.camera.preview_running);
    RODAK_CHECK_FALSE(fixture.camera.jpeg_running);
    RODAK_CHECK_EQ(fixture.Observe(), kIdle);
    RODAK_CHECK(host::SentSignals().empty());

    RODAK_CHECK(service.Start(fixture.NewConfig("next"), [](auto, auto&&) {}));
    RODAK_CHECK(host::LatestPeer() != peer);
    service.Stop();
    RODAK_CHECK_EQ(terminal->load(), 1u);
}

RODAK_TEST("camera terminal callback targets are released outside the service and peer API locks") {
    Fixture fixture;
    auto state_probe = std::make_shared<LockProbe>();
    auto signal_probe = std::make_shared<LockProbe>();
    auto state_token = ProbedToken(fixture.service, state_probe);
    auto signal_token = ProbedToken(fixture.service, signal_probe);
    std::atomic<size_t> terminal{0};
    RODAK_CHECK(fixture.service.Start(fixture.NewConfig("released"),
        [signal_token](auto, auto&&) {}, [state_token, &terminal](auto) { ++terminal; }));
    state_token.reset();
    signal_token.reset();
    RODAK_CHECK_EQ(state_probe->destroyed.load(), 0u);
    fixture.service.Stop();
    host::JoinTasks();
    RODAK_CHECK_EQ(terminal.load(), 1u);
    RODAK_CHECK_EQ(state_probe->destroyed.load(), 1u);
    RODAK_CHECK_EQ(state_probe->service_free.load(), 1);
    RODAK_CHECK_EQ(state_probe->api_free.load(), 1);
    RODAK_CHECK_EQ(signal_probe->destroyed.load(), 1u);
    RODAK_CHECK_EQ(signal_probe->service_free.load(), 1);
    RODAK_CHECK_EQ(signal_probe->api_free.load(), 1);
    RODAK_CHECK_EQ(fixture.lease.use_count(), 1);
    RODAK_CHECK_EQ(fixture.Observe(), kIdle);
}

RODAK_TEST("camera startup failures release callbacks, lease and placeholder outside locks before retry") {
    // 0 preview, 1 no esp_peer implementation, 2 open NO_MEM, 3 new_connection failure,
    // 4 peer task allocation failure, 5 JPEG stream failure.
    for (int failure = 0; failure < 6; ++failure) {
        Fixture fixture;
        if (failure == 0) fixture.camera.preview_allowed = false;
        if (failure == 1) host::SetDefaultImplAvailable(false);
        if (failure == 2) host::SetOpenResult(ESP_PEER_ERR_NO_MEM);
        if (failure == 3) host::SetConnectionResult(ESP_PEER_ERR_FAIL);
        if (failure == 4) host::SetTaskCreationAllowed(false);
        if (failure == 5) fixture.camera.jpeg_allowed = false;
        auto state_probe = std::make_shared<LockProbe>();
        auto signal_probe = std::make_shared<LockProbe>();
        auto state_token = ProbedToken(fixture.service, state_probe);
        auto signal_token = ProbedToken(fixture.service, signal_probe);
        const Service::Config config = fixture.NewConfig("failing");
        Service::SignalingCallback on_signal = [signal_token](auto, auto&&) {};
        Service::StateCallback on_state = [state_token](auto) {};
        state_token.reset();
        signal_token.reset();
        const bool started = fixture.service.Start(config, std::move(on_signal), std::move(on_state));
        host::JoinTasks();
        RODAK_CHECK_FALSE(started);
        RODAK_CHECK_EQ(state_probe->destroyed.load(), 1u);
        RODAK_CHECK_EQ(state_probe->service_free.load(), 1);
        RODAK_CHECK_EQ(state_probe->api_free.load(), 1);
        RODAK_CHECK_EQ(signal_probe->destroyed.load(), 1u);
        RODAK_CHECK_EQ(signal_probe->service_free.load(), 1);
        RODAK_CHECK_EQ(signal_probe->api_free.load(), 1);
        RODAK_CHECK_EQ(fixture.lease.use_count(), 2);
        RODAK_CHECK_FALSE(fixture.service.IsRunning());
        RODAK_CHECK_EQ(fixture.Observe(), kIdle);
        RODAK_CHECK_FALSE(fixture.camera.preview_running);
        RODAK_CHECK_FALSE(fixture.camera.jpeg_running);
        if (failure >= 2) RODAK_CHECK(host::LatestPeer() == nullptr || host::IsClosed(host::LatestPeer()));
        fixture.camera.preview_allowed = fixture.camera.jpeg_allowed = true;
        host::SetDefaultImplAvailable(true);
        host::SetOpenResult(ESP_PEER_ERR_NONE);
        host::SetConnectionResult(ESP_PEER_ERR_NONE);
        host::SetTaskCreationAllowed(true);
        const bool retried = fixture.service.Start(fixture.NewConfig("retry"), [](auto, auto&&) {});
        RODAK_CHECK(retried);
        RODAK_CHECK_EQ(fixture.Observe(), kRunning);
        {
            std::lock_guard<std::recursive_mutex> lock(fixture.service.mutex_);
            RODAK_CHECK(fixture.service.start_owner_ == nullptr);
            RODAK_CHECK(fixture.service.stream_lease_ == fixture.lease);
        }
        fixture.service.Stop();
        host::JoinTasks();
        RODAK_CHECK_EQ(fixture.Observe(), kIdle);
        RODAK_CHECK_EQ(fixture.lease.use_count(), 1);
    }
}

RODAK_TEST("camera revoked lease refuses a later camera-jpeg open before its asynchronous Stop") {
    Fixture fixture;
    host::FreezeClock();
    std::atomic<size_t> terminal{0};
    std::atomic<int> terminal_state{-1};
    RODAK_CHECK(fixture.service.Start(fixture.NewConfig("revoked"), [](auto, auto&&) {},
        [&](esp_peer_state_t state) {
            ++terminal;
            terminal_state = static_cast<int>(state);
        }));
    const auto peer = host::LatestPeer();
    const int64_t deadline_us = fixture.Deadline();
    RODAK_CHECK(deadline_us != 0);
    // A connection epoch change revokes the lease first; MQTT stops the stream later.
    fixture.lease->Revoke();
    host::OpenCameraChannel(peer, 3);
    {
        std::lock_guard<std::recursive_mutex> lock(fixture.service.mutex_);
        RODAK_CHECK_FALSE(fixture.service.channel_open_);
        RODAK_CHECK_EQ(fixture.service.connect_deadline_us_, deadline_us);
        RODAK_CHECK(fixture.service.stop_requested_);
        RODAK_CHECK_EQ(fixture.service.terminal_state_, ESP_PEER_STATE_DATA_CHANNEL_CLOSED);
    }
    RODAK_CHECK_FALSE(fixture.service.IsChannelOpen());
    RODAK_CHECK_EQ(fixture.Observe(), kUnsettled);
    RODAK_CHECK(fixture.camera.EmitJpeg({1, 2, 3}));
    host::RunPeerTasks();
    const bool reclaimed = WaitForReclaim(1);
    RODAK_CHECK(reclaimed);
    RODAK_CHECK_EQ(terminal.load(), 1u);
    RODAK_CHECK_EQ(terminal_state.load(), static_cast<int>(ESP_PEER_STATE_DATA_CHANNEL_CLOSED));
    RODAK_CHECK(host::IsClosed(peer));
    RODAK_CHECK_FALSE(fixture.camera.preview_running);
    RODAK_CHECK_FALSE(fixture.camera.jpeg_running);
    RODAK_CHECK(host::SentFrames().empty());

    // A replacement with its own active lease still admits its own camera-jpeg open.
    RODAK_CHECK(fixture.service.Start(fixture.NewConfig("replacement"), [](auto, auto&&) {}));
    const auto next_peer = host::LatestPeer();
    RODAK_CHECK(next_peer != peer);
    host::OpenCameraChannel(next_peer, 5);
    RODAK_CHECK(fixture.service.IsChannelOpen());
    RODAK_CHECK_EQ(fixture.Deadline(), 0);
    RODAK_CHECK(fixture.camera.EmitJpeg({4, 5, 6}));
    RODAK_CHECK(host::WaitForSendReturns(1));
    fixture.service.Stop();
    host::JoinTasks();
    const auto frames = host::SentFrames();
    RODAK_CHECK_EQ(frames.size(), 1u);
    RODAK_CHECK(frames[0].peer == next_peer);
    RODAK_CHECK_EQ(terminal.load(), 1u);
}

namespace {
// A shared_ptr whose deleter parks in `gate`, standing in for a captured callback target whose
// destructor is slow.
std::shared_ptr<int> GatedToken(retirement_host::Gate& gate) {
    return std::shared_ptr<int>(new int(0), [&gate](int* value) {
        delete value;
        gate.Enter();
    });
}

// Runs on other threads while a Start generation is parked in a captured target's destructor:
// an external Stop, a replacement Start and a lifecycle observation. A wrongly admitted
// replacement is stopped at once, and every pause is released before any join, so a missing
// boundary fails a check instead of hanging the suite.
struct DestructionProbe {
    bool stopped_while_destroying = true;
    int replaced = -1;
    uint32_t observed = 0;
    bool stop_returned = false;
};

DestructionProbe ProbeWhileDestroying(Fixture& fixture, retirement_host::Gate& destruction,
                                      std::thread& owner) {
    DestructionProbe result;
    Service& service = fixture.service;
    std::atomic<bool> stop_returned{false};
    std::thread stopper([&] { service.Stop(); stop_returned = true; });
    result.stopped_while_destroying = WaitUntil([&] { return stop_returned.load(); }, 100ms);
    std::atomic<int> replaced{-1};
    std::thread replacement([&] {
        const bool admitted = service.Start({}, [](auto, auto&&) {});
        if (admitted) service.Stop();
        replaced = admitted ? 1 : 0;
    });
    WaitUntil([&] { return replaced.load() != -1; });
    result.observed = fixture.Observe();
    destruction.Release();
    replacement.join();
    owner.join();
    stopper.join();
    result.replaced = replaced.load();
    result.stop_returned = stop_returned.load();
    return result;
}
}  // namespace

RODAK_TEST("camera cancelled Start keeps its generation until its callback targets are destroyed") {
    Fixture fixture;
    Service& service = fixture.service;
    host::SetNewConnectionState(true);
    retirement_host::Gate destruction;
    const Service::Config config = fixture.NewConfig("cancelled-destroying");
    std::atomic<int> started{-1};
    std::thread starter([&, target = GatedToken(destruction)]() mutable {
        Service::SignalingCallback signal = [target = std::move(target)](auto, auto&&) {};
        started = service.Start(config, std::move(signal), [&](esp_peer_state_t state) {
            if (state == ESP_PEER_STATE_NEW_CONNECTION) service.Stop();
        }) ? 1 : 0;
    });
    const bool paused = destruction.Wait();
    const auto peer = host::LatestPeer();
    const auto probe = ProbeWhileDestroying(fixture, destruction, starter);
    RODAK_CHECK(paused);
    // The cancelled generation has closed and returned its terminal callback, but it settles only
    // after its captured targets are gone: an external Stop waits and a replacement is refused.
    RODAK_CHECK_FALSE(probe.stopped_while_destroying);
    RODAK_CHECK_EQ(probe.replaced, 0);
    RODAK_CHECK_EQ(probe.observed, kUnsettled);
    RODAK_CHECK(probe.stop_returned);
    RODAK_CHECK_EQ(started.load(), 0);
    RODAK_CHECK(host::IsClosed(peer));
    RODAK_CHECK_EQ(fixture.Observe(), kIdle);
    // Only the fixture and this test's config still own the lease.
    RODAK_CHECK_EQ(fixture.lease.use_count(), 2);
    CheckStartsAfterCancel(fixture, peer);
}

RODAK_TEST("camera failed preview keeps its generation until its callback targets are destroyed") {
    Fixture fixture;
    Service& service = fixture.service;
    fixture.camera.preview_allowed = false;
    retirement_host::Gate destruction;
    const Service::Config config = fixture.NewConfig("preview-destroying");
    std::atomic<int> started{-1};
    std::thread starter([&, target = GatedToken(destruction)]() mutable {
        Service::SignalingCallback signal = [target = std::move(target)](auto, auto&&) {};
        started = service.Start(config, std::move(signal)) ? 1 : 0;
    });
    const bool paused = destruction.Wait();
    fixture.camera.preview_allowed = true;
    const auto probe = ProbeWhileDestroying(fixture, destruction, starter);
    RODAK_CHECK(paused);
    RODAK_CHECK_EQ(probe.replaced, 0);
    RODAK_CHECK_FALSE(probe.stopped_while_destroying);
    RODAK_CHECK_EQ(probe.observed, kUnsettled);
    RODAK_CHECK(probe.stop_returned);
    RODAK_CHECK_EQ(started.load(), 0);
    RODAK_CHECK(host::OpenAttempts().empty());
    RODAK_CHECK_EQ(fixture.Observe(), kIdle);
    RODAK_CHECK_EQ(fixture.lease.use_count(), 2);
    RODAK_CHECK(service.Start(fixture.NewConfig("after-preview"), [](auto, auto&&) {}));
    RODAK_CHECK_EQ(fixture.Observe(), kRunning);
    service.Stop();
    RODAK_CHECK_EQ(fixture.Observe(), kIdle);
}

RODAK_TEST("camera JPEG startup failure settles only its own generation, never a newer peer") {
    Fixture fixture;
    Service& service = fixture.service;
    fixture.camera.jpeg_allowed = false;
    retirement_host::Gate old_failure;
    fixture.camera.before_last_error = [&] { old_failure.Enter(); };
    std::atomic<size_t> old_terminal{0};
    std::atomic<int> old_terminal_state{-1};
    std::atomic<int> old_started{-1};
    const Service::Config old_config = fixture.NewConfig("jpeg-old");
    std::thread starter([&] {
        old_started = service.Start(old_config, [](auto, auto&&) {}, [&](esp_peer_state_t state) {
            ++old_terminal;
            old_terminal_state = static_cast<int>(state);
        }) ? 1 : 0;
    });
    // The failed Start is parked after it released the service lock and before it settles.
    const bool paused = old_failure.Wait();
    const auto old_peer = host::LatestPeer();
    // The old generation's peer reports its own end and its task retires.
    if (paused) host::EmitState(old_peer, ESP_PEER_STATE_DISCONNECTED);
    host::RunPeerTasks();
    const bool old_reclaimed = paused && WaitForReclaim(1);
    fixture.camera.jpeg_allowed = true;
    std::atomic<size_t> replacement_terminal{0};
    const bool replacement = old_reclaimed &&
        service.Start(fixture.NewConfig("jpeg-replacement"), [](auto, auto&&) {},
                      [&](esp_peer_state_t) { ++replacement_terminal; });
    const auto replacement_peer = host::LatestPeer();
    old_failure.Release();
    starter.join();
    const bool replacement_was_closed = replacement && host::IsClosed(replacement_peer);
    const uint32_t observed_after_old = fixture.Observe();
    const bool replacement_running = service.IsRunning();
    if (replacement) service.Stop();
    RODAK_CHECK(paused);
    RODAK_CHECK(old_reclaimed);
    RODAK_CHECK(replacement);
    RODAK_CHECK(replacement_peer != old_peer);
    RODAK_CHECK_FALSE(replacement_was_closed);
    RODAK_CHECK(replacement_running);
    RODAK_CHECK_EQ(observed_after_old, kRunning);
    RODAK_CHECK_EQ(old_started.load(), 0);
    RODAK_CHECK(host::IsClosed(old_peer));
    // The JPEG failure recorded its own cancel first, so its one terminal state is CLOSED.
    RODAK_CHECK_EQ(old_terminal.load(), 1u);
    RODAK_CHECK_EQ(old_terminal_state.load(), static_cast<int>(ESP_PEER_STATE_CLOSED));
    RODAK_CHECK_EQ(replacement_terminal.load(), 1u);
    RODAK_CHECK(host::IsClosed(replacement_peer));
    RODAK_CHECK_EQ(fixture.Observe(), kIdle);
}

RODAK_TEST("camera terminal callback exception still unbinds targets and clears the Start placeholder") {
    Fixture fixture;
    Service& service = fixture.service;
    host::SetNewConnectionState(true);
    auto state_probe = std::make_shared<LockProbe>();
    auto signal_probe = std::make_shared<LockProbe>();
    auto state_token = ProbedToken(service, state_probe);
    auto signal_token = ProbedToken(service, signal_probe);
    auto terminal = std::make_shared<std::atomic<size_t>>(0);
    const Service::Config config = fixture.NewConfig("throwing-terminal");
    bool thrown = false;
    {
        Service::SignalingCallback on_signal = [signal_token](auto, auto&&) {};
        // The cancel is recorded inside the SDK; the terminal callback then throws.
        Service::StateCallback on_state = [&service, state_token, terminal](esp_peer_state_t state) {
            if (state == ESP_PEER_STATE_NEW_CONNECTION) {
                service.Stop();
                return;
            }
            ++*terminal;
            throw std::runtime_error("terminal callback failed");
        };
        state_token.reset();
        signal_token.reset();
        try {
            service.Start(config, std::move(on_signal), std::move(on_state));
        } catch (const std::runtime_error&) {
            thrown = true;
        }
    }
    // The exception still reaches the caller of Start, as before.
    RODAK_CHECK(thrown);
    {
        std::lock_guard<std::recursive_mutex> lock(service.mutex_);
        RODAK_CHECK(service.start_owner_ == nullptr);
        RODAK_CHECK(service.peer_task_ == nullptr);
        RODAK_CHECK_FALSE(service.peer_task_ready_);
        RODAK_CHECK_FALSE(service.stream_lease_);
        RODAK_CHECK_FALSE(service.state_callback_);
        RODAK_CHECK_FALSE(service.signaling_callback_);
    }
    RODAK_CHECK_EQ(terminal->load(), 1u);
    RODAK_CHECK_EQ(state_probe->destroyed.load(), 1u);
    RODAK_CHECK_EQ(state_probe->service_free.load(), 1);
    RODAK_CHECK_EQ(state_probe->api_free.load(), 1);
    RODAK_CHECK_EQ(signal_probe->destroyed.load(), 1u);
    RODAK_CHECK_EQ(signal_probe->service_free.load(), 1);
    RODAK_CHECK_EQ(signal_probe->api_free.load(), 1);
    RODAK_CHECK_EQ(fixture.lease.use_count(), 2);
    RODAK_CHECK(host::IsClosed(host::LatestPeer()));
    RODAK_CHECK_FALSE(service.IsRunning());
    RODAK_CHECK_FALSE(fixture.camera.preview_running);
    RODAK_CHECK_FALSE(fixture.camera.jpeg_running);
    RODAK_CHECK_EQ(fixture.Observe(), kIdle);
    // The placeholder is gone: an ordinary session is admitted and stops normally.
    RODAK_CHECK(service.Start(fixture.NewConfig("after-throw"), [](auto, auto&&) {}));
    RODAK_CHECK_EQ(fixture.Observe(), kRunning);
    service.Stop();
    host::JoinTasks();
    RODAK_CHECK_EQ(fixture.Observe(), kIdle);
}

RODAK_TEST("camera published task JPEG failure keeps its generation until its callback targets are destroyed") {
    Fixture fixture;
    Service& service = fixture.service;
    fixture.camera.jpeg_allowed = false;
    retirement_host::Gate failure_point;
    retirement_host::Gate destruction;
    fixture.camera.before_last_error = [&] { failure_point.Enter(); };
    const Service::Config config = fixture.NewConfig("published-destroying");
    std::atomic<int> started{-1};
    std::thread starter([&, target = GatedToken(destruction)]() mutable {
        Service::SignalingCallback signal = [target = std::move(target)](auto, auto&&) {};
        started = service.Start(config, std::move(signal)) ? 1 : 0;
    });
    // The failed Start published its task and cancelled it. Release that task so its FinishStop
    // runs and parks inside the signaling target's destructor.
    const bool failed = failure_point.Wait();
    const auto peer = host::LatestPeer();
    if (failed) host::RunPeerTasks();
    failure_point.Release();
    const bool paused = failed && destruction.Wait();
    fixture.camera.before_last_error = {};
    fixture.camera.jpeg_allowed = true;
    const auto probe = ProbeWhileDestroying(fixture, destruction, starter);
    RODAK_CHECK(failed);
    RODAK_CHECK(paused);
    // The old peer task is still releasing its targets: a replacement is refused and an external
    // Stop keeps waiting on the ticket, although the generation has a published task.
    RODAK_CHECK_EQ(probe.replaced, 0);
    RODAK_CHECK_FALSE(probe.stopped_while_destroying);
    RODAK_CHECK_EQ(probe.observed, kUnsettled);
    RODAK_CHECK(probe.stop_returned);
    RODAK_CHECK_EQ(started.load(), 0);
    RODAK_CHECK(host::IsClosed(peer));
    RODAK_CHECK_EQ(fixture.Observe(), kIdle);
    RODAK_CHECK_EQ(fixture.lease.use_count(), 2);
    RODAK_CHECK(service.Start(fixture.NewConfig("after-published"), [](auto, auto&&) {}));
    RODAK_CHECK_EQ(fixture.Observe(), kRunning);
    service.Stop();
    host::JoinTasks();
    RODAK_CHECK_EQ(fixture.Observe(), kIdle);
}
