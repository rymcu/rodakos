#include "phone_os/resource_arbiter.h"

#include "test_framework.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <mutex>
#include <new>
#include <thread>
#include <utility>
#include <vector>

namespace {

// Allocation accounting is per thread, so a scenario observes only its own calls.
thread_local bool count_allocations = false;
thread_local size_t allocations = 0;
thread_local bool fail_next_allocation = false;

}  // namespace

void* operator new(std::size_t size) {
    if (count_allocations) ++allocations;
    if (fail_next_allocation) {
        fail_next_allocation = false;
        throw std::bad_alloc();
    }
    if (void* block = std::malloc(size == 0 ? 1 : size)) return block;
    throw std::bad_alloc();
}
void operator delete(void* block) noexcept { std::free(block); }
void operator delete(void* block, std::size_t) noexcept { std::free(block); }

namespace {

using rodakos::ArbitratedResource;
using rodakos::ProbeRegistration;
using rodakos::ResourceArbiter;
using rodakos::ResourceBit;
using rodakos::ResourceConsumer;
using rodakos::ResourceMask;
using rodakos::VoiceTransportPreparation;

constexpr ResourceMask kOta = ResourceBit(ArbitratedResource::kOtaUpdate);
constexpr ResourceMask kFocus = ResourceBit(ArbitratedResource::kVoiceFocus);
constexpr ResourceMask kTransport = ResourceBit(ArbitratedResource::kVoiceTransport);
constexpr ResourceMask kRecorder = ResourceBit(ArbitratedResource::kVoiceRecorder);
constexpr ResourceMask kDisplay = ResourceBit(ArbitratedResource::kRemoteDisplayStream);
constexpr ResourceMask kCamera = ResourceBit(ArbitratedResource::kRemoteCameraStream);
constexpr ResourceMask kAppearance = ResourceBit(ArbitratedResource::kAppearanceUpdate);

#ifdef RODAK_ARBITER_NEGATIVE_CONTROL
// Built against the 965b446 sources, which have no in-progress result. No old result equals
// this value, so a check that expects single-flight fails on its own assertion.
constexpr auto kInProgress = static_cast<VoiceTransportPreparation>(0x7F);
#else
constexpr auto kInProgress = VoiceTransportPreparation::kPreparationInProgress;
#endif

// Mirrors the services main.cc consults today, one flag per resource.
struct World {
    bool ota = false;
    bool focus = false;
    bool transport = false;
    bool recorder = false;
    bool display = false;
    bool camera = false;
    bool appearance = false;

    // Verbatim from main.cc before the arbiter.
    bool LegacyAppearanceGate() const {
        return ota || focus || transport || recorder || display || camera;
    }
    bool LegacyInboxGate() const {
        return ota || focus || transport || recorder || display || camera || appearance;
    }
};

void RegisterWorld(ResourceArbiter& arbiter, const World& world) {
    RODAK_CHECK(arbiter.RegisterProbe(kOta, [&world] { return world.ota ? kOta : 0; }) ==
                ProbeRegistration::kRegistered);
    RODAK_CHECK(arbiter.RegisterProbe(rodakos::kVoiceSessionResources, [&world] {
        return rodakos::VoiceSessionMask(world.focus, world.transport, world.recorder);
    }) == ProbeRegistration::kRegistered);
    RODAK_CHECK(arbiter.RegisterProbe(kDisplay, [&world] { return world.display ? kDisplay : 0; }) ==
                ProbeRegistration::kRegistered);
    RODAK_CHECK(arbiter.RegisterProbe(kCamera, [&world] { return world.camera ? kCamera : 0; }) ==
                ProbeRegistration::kRegistered);
    RODAK_CHECK(arbiter.RegisterProbe(kAppearance, [&world] {
        return world.appearance ? kAppearance : 0;
    }) == ProbeRegistration::kRegistered);
}

RODAK_TEST("resource arbiter matches legacy Appearance and Inbox gates in every state") {
    World world;
    ResourceArbiter arbiter;
    RegisterWorld(arbiter, world);
    RODAK_CHECK_EQ(arbiter.UnprobedResources(ResourceConsumer::kAppearanceUpdate), ResourceMask{0});
    RODAK_CHECK_EQ(arbiter.UnprobedResources(ResourceConsumer::kInboxSync), ResourceMask{0});
    const auto appearance_gate = arbiter.GateFor(ResourceConsumer::kAppearanceUpdate);
    const auto inbox_gate = arbiter.GateFor(ResourceConsumer::kInboxSync);
    for (uint32_t bits = 0; bits < (1u << 7); ++bits) {
        world.ota = (bits & 1u) != 0;
        world.focus = (bits & 2u) != 0;
        world.transport = (bits & 4u) != 0;
        world.recorder = (bits & 8u) != 0;
        world.display = (bits & 16u) != 0;
        world.camera = (bits & 32u) != 0;
        world.appearance = (bits & 64u) != 0;
        RODAK_CHECK_EQ(appearance_gate(), world.LegacyAppearanceGate());
        RODAK_CHECK_EQ(inbox_gate(), world.LegacyInboxGate());
        RODAK_CHECK_EQ(arbiter.IsBusyFor(ResourceConsumer::kAppearanceUpdate),
                       arbiter.BusyReasons(ResourceConsumer::kAppearanceUpdate) != 0);
        RODAK_CHECK_EQ(arbiter.IsBusyFor(ResourceConsumer::kInboxSync),
                       arbiter.BusyReasons(ResourceConsumer::kInboxSync) != 0);
    }
}

RODAK_TEST("resource arbiter keeps the Appearance to Inbox yield one-way") {
    World world;
    ResourceArbiter arbiter;
    RegisterWorld(arbiter, world);
    world.appearance = true;
    RODAK_CHECK_FALSE(arbiter.IsBusyFor(ResourceConsumer::kAppearanceUpdate));
    RODAK_CHECK(arbiter.IsBusyFor(ResourceConsumer::kInboxSync));
    RODAK_CHECK_EQ(arbiter.BusyReasons(ResourceConsumer::kInboxSync), kAppearance);
    RODAK_CHECK_EQ(arbiter.BusyReasons(ResourceConsumer::kAppearanceUpdate), ResourceMask{0});
    static_assert((rodakos::YieldMaskFor(ResourceConsumer::kAppearanceUpdate) & kAppearance) == 0,
                  "Appearance must not wait for its own worker");
    static_assert((rodakos::YieldMaskFor(ResourceConsumer::kInboxSync) & kAppearance) != 0,
                  "Inbox must yield to an Appearance update");
}

RODAK_TEST("resource arbiter reports each busy reason separately") {
    World world;
    ResourceArbiter arbiter;
    RegisterWorld(arbiter, world);
    world.ota = true;
    world.recorder = true;
    world.camera = true;
    RODAK_CHECK_EQ(arbiter.BusyReasons(ResourceConsumer::kInboxSync), kOta | kRecorder | kCamera);
    RODAK_CHECK_EQ(arbiter.ActiveResources(rodakos::kVoiceSessionResources), kRecorder);
    RODAK_CHECK_EQ(arbiter.ActiveResources(kDisplay), ResourceMask{0});
}

RODAK_TEST("resource arbiter maps voice state flags to resource bits") {
    RODAK_CHECK_EQ(rodakos::VoiceSessionMask(false, false, false), ResourceMask{0});
    RODAK_CHECK_EQ(rodakos::VoiceSessionMask(true, false, false), kFocus);
    RODAK_CHECK_EQ(rodakos::VoiceSessionMask(false, true, false), kTransport);
    RODAK_CHECK_EQ(rodakos::VoiceSessionMask(false, false, true), kRecorder);
    RODAK_CHECK_EQ(rodakos::VoiceSessionMask(true, true, true), rodakos::kVoiceSessionResources);
}

RODAK_TEST("resource arbiter refuses invalid, overlapping and excess probes") {
    ResourceArbiter arbiter;
    RODAK_CHECK(arbiter.RegisterProbe(0, [] { return ResourceMask{0}; }) ==
                ProbeRegistration::kInvalid);
    RODAK_CHECK(arbiter.RegisterProbe(ResourceMask{1} << 31, [] { return ResourceMask{0}; }) ==
                ProbeRegistration::kInvalid);
    RODAK_CHECK(arbiter.RegisterProbe(kOta, nullptr) == ProbeRegistration::kInvalid);
    RODAK_CHECK_EQ(arbiter.RegisteredResources(), ResourceMask{0});

    RODAK_CHECK(arbiter.RegisterProbe(kOta | kCamera, [] { return ResourceMask{0}; }) ==
                ProbeRegistration::kRegistered);
    RODAK_CHECK(arbiter.RegisterProbe(kCamera, [] { return kCamera; }) ==
                ProbeRegistration::kOverlap);
    RODAK_CHECK_FALSE(arbiter.IsBusyFor(ResourceConsumer::kInboxSync));
}

RODAK_TEST("resource arbiter fits one probe per resource and refuses any more") {
    ResourceArbiter arbiter;
    for (size_t i = 0; i < rodakos::kArbitratedResourceCount; ++i) {
        RODAK_CHECK(arbiter.RegisterProbe(ResourceMask{1} << i, [] { return ResourceMask{0}; }) ==
                    ProbeRegistration::kRegistered);
    }
    RODAK_CHECK_EQ(arbiter.RegisteredResources(), rodakos::kAllArbitratedResources);
    RODAK_CHECK(arbiter.RegisterProbe(kOta, [] { return ResourceMask{0}; }) ==
                ProbeRegistration::kOverlap);
    RODAK_CHECK(arbiter.RegisterProbe(ResourceMask{1} << rodakos::kArbitratedResourceCount,
                                      [] { return ResourceMask{0}; }) ==
                ProbeRegistration::kInvalid);
}

RODAK_TEST("resource arbiter masks a probe answer to the bits it owns") {
    ResourceArbiter arbiter;
    RODAK_CHECK(arbiter.RegisterProbe(kAppearance, [] { return rodakos::kAllArbitratedResources; }) ==
                ProbeRegistration::kRegistered);
    RODAK_CHECK_FALSE(arbiter.IsBusyFor(ResourceConsumer::kAppearanceUpdate));
    RODAK_CHECK_EQ(arbiter.BusyReasons(ResourceConsumer::kInboxSync), kAppearance);
    RODAK_CHECK_EQ(arbiter.ActiveResources(rodakos::kAllArbitratedResources), kAppearance);
}

RODAK_TEST("resource arbiter fails open and names resources nobody reports") {
    ResourceArbiter arbiter;
    RODAK_CHECK_FALSE(arbiter.IsBusyFor(ResourceConsumer::kAppearanceUpdate));
    RODAK_CHECK_FALSE(arbiter.IsBusyFor(ResourceConsumer::kInboxSync));
    RODAK_CHECK_EQ(arbiter.UnprobedResources(ResourceConsumer::kAppearanceUpdate),
                   rodakos::kForegroundResources);
    RODAK_CHECK_EQ(arbiter.UnprobedResources(ResourceConsumer::kInboxSync),
                   rodakos::kForegroundResources | kAppearance);
    RODAK_CHECK(arbiter.RegisterProbe(kOta | kDisplay, [] { return ResourceMask{0}; }) ==
                ProbeRegistration::kRegistered);
    RODAK_CHECK_EQ(arbiter.UnprobedResources(ResourceConsumer::kAppearanceUpdate),
                   rodakos::kVoiceSessionResources | kCamera);
}

RODAK_TEST("resource arbiter skips owners outside the request and stops at the first busy one") {
    ResourceArbiter arbiter;
    int ota_calls = 0;
    int appearance_calls = 0;
    int camera_calls = 0;
    RODAK_CHECK(arbiter.RegisterProbe(kOta, [&] { ++ota_calls; return kOta; }) ==
                ProbeRegistration::kRegistered);
    RODAK_CHECK(arbiter.RegisterProbe(kAppearance, [&] { ++appearance_calls; return kAppearance; }) ==
                ProbeRegistration::kRegistered);
    RODAK_CHECK(arbiter.RegisterProbe(kCamera, [&] { ++camera_calls; return kCamera; }) ==
                ProbeRegistration::kRegistered);

    RODAK_CHECK(arbiter.IsBusyFor(ResourceConsumer::kInboxSync));
    RODAK_CHECK_EQ(ota_calls, 1);
    RODAK_CHECK_EQ(appearance_calls, 0);
    RODAK_CHECK_EQ(camera_calls, 0);

    RODAK_CHECK_EQ(arbiter.ActiveResources(kCamera), kCamera);
    RODAK_CHECK_EQ(ota_calls, 1);
    RODAK_CHECK_EQ(appearance_calls, 0);
    RODAK_CHECK_EQ(camera_calls, 1);

    RODAK_CHECK_EQ(arbiter.BusyReasons(ResourceConsumer::kAppearanceUpdate), kOta | kCamera);
    RODAK_CHECK_EQ(appearance_calls, 0);
}

RODAK_TEST("resource arbiter runs probes and hooks with its lock released") {
    ResourceArbiter arbiter;
    bool camera = true;
    int hook_calls = 0;
    // Each callback re-enters every locking entry point; std::mutex is not recursive, so a
    // callback run under the lock deadlocks and the CTest timeout fails the suite.
    RODAK_CHECK(arbiter.RegisterProbe(kCamera, [&] {
        (void)arbiter.RegisteredResources();
        (void)arbiter.UnprobedResources(ResourceConsumer::kInboxSync);
        return camera ? kCamera : 0;
    }) == ProbeRegistration::kRegistered);
    RODAK_CHECK(arbiter.RegisterProbe(kOta, [&] {
        RODAK_CHECK(arbiter.RegisterProbe(kOta, [] { return ResourceMask{0}; }) ==
                    ProbeRegistration::kOverlap);
        return ResourceMask{0};
    }) == ProbeRegistration::kRegistered);
    arbiter.SetRemoteCameraPreemptionHook([&] {
        ++hook_calls;
        (void)arbiter.RegisteredResources();
        RODAK_CHECK(arbiter.IsBusyFor(ResourceConsumer::kAppearanceUpdate));
        arbiter.SetRemoteCameraPreemptionHook([&] { ++hook_calls; camera = false; });
        camera = false;
    });
    RODAK_CHECK(arbiter.IsBusyFor(ResourceConsumer::kInboxSync));
    RODAK_CHECK(arbiter.PrepareVoiceTransport() == VoiceTransportPreparation::kRemoteCameraStopped);
    RODAK_CHECK_EQ(hook_calls, 1);
    camera = true;
    RODAK_CHECK(arbiter.PrepareVoiceTransport() == VoiceTransportPreparation::kRemoteCameraStopped);
    RODAK_CHECK_EQ(hook_calls, 2);
}

RODAK_TEST("resource arbiter preempts the remote Camera only while it runs") {
    ResourceArbiter arbiter;
    bool camera = false;
    int hook_calls = 0;
    RODAK_CHECK(arbiter.RegisterProbe(kCamera, [&] { return camera ? kCamera : 0; }) ==
                ProbeRegistration::kRegistered);
    arbiter.SetRemoteCameraPreemptionHook([&] { ++hook_calls; camera = false; });

    RODAK_CHECK(arbiter.PrepareVoiceTransport() == VoiceTransportPreparation::kNothingToPreempt);
    RODAK_CHECK_EQ(hook_calls, 0);

    camera = true;
    RODAK_CHECK(arbiter.PrepareVoiceTransport() == VoiceTransportPreparation::kRemoteCameraStopped);
    RODAK_CHECK_EQ(hook_calls, 1);
    RODAK_CHECK_FALSE(camera);

    // Preemption is one-shot: nothing restarts the stream, and a second voice session only
    // stops a stream a viewer has started again in between.
    RODAK_CHECK(arbiter.PrepareVoiceTransport() == VoiceTransportPreparation::kNothingToPreempt);
    RODAK_CHECK_EQ(hook_calls, 1);
    RODAK_CHECK_FALSE(camera);
    camera = true;
    RODAK_CHECK(arbiter.PrepareVoiceTransport() == VoiceTransportPreparation::kRemoteCameraStopped);
    RODAK_CHECK_EQ(hook_calls, 2);
}

RODAK_TEST("resource arbiter reports a Camera stream that survives preemption") {
    ResourceArbiter arbiter;
    int hook_calls = 0;
    RODAK_CHECK(arbiter.RegisterProbe(kCamera, [] { return kCamera; }) ==
                ProbeRegistration::kRegistered);
    RODAK_CHECK(arbiter.PrepareVoiceTransport() == VoiceTransportPreparation::kNoPreemptionHook);
    arbiter.SetRemoteCameraPreemptionHook([&] { ++hook_calls; });
    RODAK_CHECK(arbiter.PrepareVoiceTransport() ==
                VoiceTransportPreparation::kRemoteCameraStillRunning);
    RODAK_CHECK_EQ(hook_calls, 1);
    arbiter.SetRemoteCameraPreemptionHook(nullptr);
    RODAK_CHECK(arbiter.PrepareVoiceTransport() == VoiceTransportPreparation::kNoPreemptionHook);
    RODAK_CHECK_EQ(hook_calls, 1);
}

RODAK_TEST("resource arbiter still preempts when no probe owns the Camera") {
    ResourceArbiter arbiter;
    int hook_calls = 0;
    RODAK_CHECK(arbiter.PrepareVoiceTransport() == VoiceTransportPreparation::kNoPreemptionHook);
    arbiter.SetRemoteCameraPreemptionHook([&] { ++hook_calls; });
    RODAK_CHECK(arbiter.PrepareVoiceTransport() == VoiceTransportPreparation::kRemoteCameraUnverified);
    RODAK_CHECK_EQ(hook_calls, 1);
}

RODAK_TEST("resource arbiter answers consistently while owners change concurrently") {
    ResourceArbiter arbiter;
    std::atomic<bool> ota{false};
    std::atomic<bool> camera{false};
    std::atomic<int> hook_calls{0};
    RODAK_CHECK(arbiter.RegisterProbe(kOta, [&] { return ota.load() ? kOta : 0; }) ==
                ProbeRegistration::kRegistered);
    arbiter.SetRemoteCameraPreemptionHook([&] { hook_calls.fetch_add(1); camera.store(false); });

    std::vector<std::thread> threads;
    threads.emplace_back([&] {
        // Registration racing with queries must publish the slot before readers can see it.
        RODAK_CHECK(arbiter.RegisterProbe(kCamera, [&] { return camera.load() ? kCamera : 0; }) ==
                    ProbeRegistration::kRegistered);
        RODAK_CHECK(arbiter.RegisterProbe(kAppearance, [] { return ResourceMask{0}; }) ==
                    ProbeRegistration::kRegistered);
    });
    threads.emplace_back([&] {
        for (int i = 0; i < 20000; ++i) {
            ota.store((i & 1) != 0);
            camera.store((i & 2) != 0);
        }
    });
    for (int t = 0; t < 3; ++t) {
        threads.emplace_back([&] {
            for (int i = 0; i < 5000; ++i) {
                const ResourceMask reasons = arbiter.BusyReasons(ResourceConsumer::kInboxSync);
                RODAK_CHECK_EQ(reasons & ~(kOta | kCamera), ResourceMask{0});
                (void)arbiter.IsBusyFor(ResourceConsumer::kAppearanceUpdate);
                (void)arbiter.PrepareVoiceTransport();
            }
        });
    }
    for (auto& thread : threads) thread.join();
    RODAK_CHECK_EQ(arbiter.RegisteredResources(), kOta | kCamera | kAppearance);
    ota.store(false);
    camera.store(false);
    RODAK_CHECK_FALSE(arbiter.IsBusyFor(ResourceConsumer::kInboxSync));
    camera.store(true);
    RODAK_CHECK(arbiter.PrepareVoiceTransport() == VoiceTransportPreparation::kRemoteCameraStopped);
    RODAK_CHECK(hook_calls.load() >= 1);
}

// A callback that re-enters the arbiter while its lock is held self-deadlocks, which an
// assertion cannot report. The scenario runs on its own thread and the process exits with 124
// after a short bound, well before the CTest timeout; a stuck thread cannot be joined.
template <typename Scenario>
void RunWithDeadline(const char* name, Scenario scenario) {
    std::mutex mutex;
    std::condition_variable finished;
    bool done = false;
    std::exception_ptr failure;
    std::thread worker([&] {
        try {
            scenario();
        } catch (...) {
            failure = std::current_exception();
        }
        std::lock_guard<std::mutex> lock(mutex);
        done = true;
        finished.notify_one();
    });
    std::unique_lock<std::mutex> lock(mutex);
    if (!finished.wait_for(lock, std::chrono::seconds(5), [&] { return done; })) {
        std::fprintf(stderr, "[FAIL] %s: deadlocked re-entering the arbiter lock\n", name);
        std::fflush(stderr);
        std::_Exit(124);
    }
    lock.unlock();
    worker.join();
    if (failure) std::rethrow_exception(failure);
}

// The single install point for the lock-discipline regressions below, so the negative control
// can rebuild them against the original void-returning API.
template <typename Hook>
bool InstallHook(ResourceArbiter& arbiter, Hook&& hook) {
    return arbiter.SetRemoteCameraPreemptionHook(std::forward<Hook>(hook));
}

// Destroyed last by whoever drops the final shared_ptr, which then queries the arbiter. When
// armed, it also re-enters the hook setter once, which takes the hook mutex, so a target
// destroyed under that mutex self-deadlocks instead of passing.
struct ReentrantRelease {
    const ResourceArbiter* arbiter = nullptr;
    std::atomic<int>* releases = nullptr;
    ResourceArbiter* reinstall_into = nullptr;
    ResourceArbiter::PreemptionHook reinstall;
    std::atomic<int>* reinstalled = nullptr;
    ~ReentrantRelease() {
        (void)arbiter->RegisteredResources();
        if (ResourceArbiter* target = reinstall_into) {
            reinstall_into = nullptr;
            if (target->SetRemoteCameraPreemptionHook(std::move(reinstall))) {
                reinstalled->fetch_add(1);
            }
        }
        releases->fetch_add(1);
    }
};

RODAK_TEST("resource arbiter destroys a replaced hook target outside its lock") {
    RunWithDeadline("replaced hook release", [] {
        ResourceArbiter arbiter;
        std::atomic<int> releases{0};
        std::atomic<int> reinstalled{0};
        int calls = 0;
        auto guard = std::make_shared<ReentrantRelease>();
        guard->arbiter = &arbiter;
        guard->releases = &releases;
        guard->reinstall_into = &arbiter;
        guard->reinstall = [&calls] { calls += 10; };
        guard->reinstalled = &reinstalled;
        RODAK_CHECK(InstallHook(arbiter, [guard, &calls] { ++calls; }));
        guard.reset();
        RODAK_CHECK_EQ(releases.load(), 0);
        RODAK_CHECK(InstallHook(arbiter, [&calls] { calls += 100; }));
        RODAK_CHECK_EQ(releases.load(), 1);
        // The old target's destructor replaced the hook just installed, from outside the lock.
        RODAK_CHECK_EQ(reinstalled.load(), 1);
        RODAK_CHECK(arbiter.PrepareVoiceTransport() ==
                    VoiceTransportPreparation::kRemoteCameraUnverified);
        RODAK_CHECK_EQ(calls, 10);
    });
}

// Copying this callable queries the arbiter once armed, as a capture with a locking copy
// constructor would.
struct ReentrantCopyHook {
    const ResourceArbiter* arbiter = nullptr;
    std::shared_ptr<std::atomic<bool>> armed;
    std::shared_ptr<std::atomic<int>> copies;
    std::shared_ptr<std::atomic<int>> calls;
    ReentrantCopyHook() = default;
    ReentrantCopyHook(const ReentrantCopyHook& other)
        : arbiter(other.arbiter), armed(other.armed), copies(other.copies), calls(other.calls) {
        if (armed && armed->load()) {
            (void)arbiter->RegisteredResources();
            copies->fetch_add(1);
        }
    }
    ReentrantCopyHook& operator=(const ReentrantCopyHook&) = delete;
    void operator()() const { calls->fetch_add(1); }
};

RODAK_TEST("resource arbiter never copies a hook callable under its lock") {
    RunWithDeadline("hook snapshot copy", [] {
        ResourceArbiter arbiter;
        ReentrantCopyHook hook;
        hook.arbiter = &arbiter;
        hook.armed = std::make_shared<std::atomic<bool>>(false);
        hook.copies = std::make_shared<std::atomic<int>>(0);
        hook.calls = std::make_shared<std::atomic<int>>(0);
        const auto armed = hook.armed;
        const auto copies = hook.copies;
        const auto calls = hook.calls;
        RODAK_CHECK(InstallHook(arbiter, hook));
        armed->store(true);
        RODAK_CHECK(arbiter.PrepareVoiceTransport() ==
                    VoiceTransportPreparation::kRemoteCameraUnverified);
        RODAK_CHECK(arbiter.PrepareVoiceTransport() ==
                    VoiceTransportPreparation::kRemoteCameraUnverified);
        RODAK_CHECK_EQ(calls->load(), 2);
        // The snapshot shares the stored target, so the voice path copies no callable at all.
        RODAK_CHECK_EQ(copies->load(), 0);
    });
}

RODAK_TEST("resource arbiter keeps a running hook alive across a concurrent replacement") {
    RunWithDeadline("concurrent hook replacement", [] {
        ResourceArbiter arbiter;
        std::mutex mutex;
        std::condition_variable changed;
        bool entered = false;
        bool release = false;
        std::atomic<int> releases{0};
        auto guard = std::make_shared<ReentrantRelease>();
        guard->arbiter = &arbiter;
        guard->releases = &releases;
        RODAK_CHECK(InstallHook(arbiter, [guard, &mutex, &changed, &entered, &release] {
            std::unique_lock<std::mutex> lock(mutex);
            entered = true;
            changed.notify_all();
            changed.wait(lock, [&] { return release; });
        }));
        guard.reset();

        auto result = VoiceTransportPreparation::kNoPreemptionHook;
        std::thread voice([&] { result = arbiter.PrepareVoiceTransport(); });
        {
            std::unique_lock<std::mutex> lock(mutex);
            changed.wait(lock, [&] { return entered; });
        }
        // The arbiter now holds the new hook and the voice thread the only handle to the old,
        // which must survive until the call that is still running it returns.
        RODAK_CHECK(InstallHook(arbiter, [] {}));
        RODAK_CHECK_EQ(releases.load(), 0);
        {
            std::lock_guard<std::mutex> lock(mutex);
            release = true;
        }
        changed.notify_all();
        voice.join();
        RODAK_CHECK(result == VoiceTransportPreparation::kRemoteCameraUnverified);
        RODAK_CHECK_EQ(releases.load(), 1);
    });
}


// A hook target that counts a second concurrent caller and returns instead of blocking, so the
// old implementation fails on the overlap assertion rather than hanging.
struct BlockingHook {
    std::mutex mutex;
    std::condition_variable changed;
    bool entered = false;
    bool release = false;
    std::atomic<int> inside{0};
    std::atomic<int> overlaps{0};
    std::atomic<int> calls{0};
    std::atomic<bool>* camera = nullptr;

    void Run() {
        calls.fetch_add(1);
        if (inside.fetch_add(1) != 0) {
            overlaps.fetch_add(1);
            inside.fetch_sub(1);
            return;
        }
        // Like the stream service, the running flag drops before teardown has released SRAM.
        if (camera != nullptr) camera->store(false);
        std::unique_lock<std::mutex> lock(mutex);
        entered = true;
        changed.notify_all();
        changed.wait(lock, [&] { return release; });
        inside.fetch_sub(1);
    }
    void WaitEntered() {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [&] { return entered; });
    }
    void Release() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            release = true;
        }
        changed.notify_all();
    }
};

RODAK_TEST("resource arbiter never runs one hook target on two threads at once") {
    RunWithDeadline("single-flight preparation", [] {
        ResourceArbiter arbiter;
        BlockingHook hook;
        RODAK_CHECK(InstallHook(arbiter, [&hook] { hook.Run(); }));

        auto first = VoiceTransportPreparation::kNoPreemptionHook;
        std::thread voice([&] { first = arbiter.PrepareVoiceTransport(); });
        hook.WaitEntered();
        const auto second = arbiter.PrepareVoiceTransport();
        hook.Release();
        voice.join();

        RODAK_CHECK_EQ(hook.overlaps.load(), 0);
        RODAK_CHECK_EQ(hook.calls.load(), 1);
        RODAK_CHECK(second == kInProgress);
        RODAK_CHECK(first == VoiceTransportPreparation::kRemoteCameraUnverified);
        // Single-flight covers overlapping calls only; the next preparation runs the hook again.
        RODAK_CHECK(arbiter.PrepareVoiceTransport() ==
                    VoiceTransportPreparation::kRemoteCameraUnverified);
        RODAK_CHECK_EQ(hook.calls.load(), 2);
    });
}

RODAK_TEST("resource arbiter reports no success while another preemption is still tearing down") {
    RunWithDeadline("preparation in progress", [] {
        ResourceArbiter arbiter;
        std::atomic<bool> camera{true};
        BlockingHook hook;
        hook.camera = &camera;
        RODAK_CHECK(arbiter.RegisterProbe(kCamera, [&camera] {
            return camera.load() ? kCamera : 0;
        }) == ProbeRegistration::kRegistered);
        RODAK_CHECK(InstallHook(arbiter, [&hook] { hook.Run(); }));

        auto first = VoiceTransportPreparation::kNoPreemptionHook;
        std::thread voice([&] { first = arbiter.PrepareVoiceTransport(); });
        hook.WaitEntered();
        // The probe already reads idle, but the first teardown has not returned yet.
        RODAK_CHECK_FALSE(camera.load());
        const auto second = arbiter.PrepareVoiceTransport();
        hook.Release();
        voice.join();

        RODAK_CHECK(second == kInProgress);
        RODAK_CHECK(first == VoiceTransportPreparation::kRemoteCameraStopped);
        RODAK_CHECK_EQ(hook.overlaps.load(), 0);
#if !defined(RODAK_ARBITER_NEGATIVE_CONTROL) && !defined(RODAK_ARBITER_REJECTED_CONTRACT)
        // Overlap never licenses a stop from here or a transport open, in any context.
        RODAK_CHECK(rodakos::NextVoiceTransportStep(second, rodakos::CameraStopContext::kUnproven) ==
                    rodakos::VoiceTransportStep::kDeferWithoutTransport);
        RODAK_CHECK(rodakos::NextVoiceTransportStep(second,
                                                    rodakos::CameraStopContext::kStopCapable) ==
                    rodakos::VoiceTransportStep::kDeferWithoutTransport);
#endif
    });
}

RODAK_TEST("resource arbiter refuses re-entry from its own hook and probe without waiting") {
    RunWithDeadline("re-entrant preparation", [] {
        ResourceArbiter arbiter;
        bool camera = true;
        int hook_calls = 0;
        bool probe_reentered = false;
        auto from_hook = VoiceTransportPreparation::kNoPreemptionHook;
        auto from_probe = VoiceTransportPreparation::kNoPreemptionHook;
        RODAK_CHECK(arbiter.RegisterProbe(kCamera, [&] {
            // Re-enters once, so the old re-entrant implementation cannot recurse forever.
            if (!probe_reentered) {
                probe_reentered = true;
                from_probe = arbiter.PrepareVoiceTransport();
            }
            return camera ? kCamera : 0;
        }) == ProbeRegistration::kRegistered);
        RODAK_CHECK(InstallHook(arbiter, [&] {
            if (++hook_calls == 1) from_hook = arbiter.PrepareVoiceTransport();
            camera = false;
        }));
        const auto outer = arbiter.PrepareVoiceTransport();
        RODAK_CHECK(from_probe == kInProgress);
        RODAK_CHECK(from_hook == kInProgress);
        RODAK_CHECK_EQ(hook_calls, 1);
        RODAK_CHECK(outer == VoiceTransportPreparation::kRemoteCameraStopped);
    });
}

// TSan target: the hook is a mutable callable with plain state. Concurrent preparations must
// be serialized by the arbiter, so no access here is a data race.
RODAK_TEST("resource arbiter serializes a mutable hook target across voice threads") {
    ResourceArbiter arbiter;
    std::atomic<int> total{0};
    RODAK_CHECK(InstallHook(arbiter, [count = 0, &total]() mutable {
        ++count;
        total.store(count, std::memory_order_relaxed);
    }));
    std::atomic<int> ran{0};
    std::atomic<int> refused{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&] {
            for (int i = 0; i < 2000; ++i) {
                const auto result = arbiter.PrepareVoiceTransport();
                if (result == VoiceTransportPreparation::kRemoteCameraUnverified) {
                    ran.fetch_add(1);
                } else if (result == kInProgress) {
                    refused.fetch_add(1);
                }
            }
        });
    }
    for (auto& thread : threads) thread.join();
    RODAK_CHECK_EQ(ran.load() + refused.load(), 4 * 2000);
    // Serialized increments are never lost, so the target saw exactly the calls that ran it.
    RODAK_CHECK_EQ(total.load(), ran.load());
}

RODAK_TEST("resource arbiter never reports a resource its registration view lacks") {
    RunWithDeadline("registration view", [] {
        constexpr int kRounds = 2000;
        int split_views = 0;
        int rounds = 0;
        for (; rounds < kRounds && split_views == 0; ++rounds) {
            ResourceArbiter arbiter;
            std::atomic<bool> start{false};
            std::atomic<bool> stop{false};
            // Traffic on the old arbiter lock delays the registered mask behind slot
            // publication; the single registration word has no such gap to widen.
            std::thread contender([&] {
                while (!start.load()) {}
                while (!stop.load()) (void)arbiter.RegisteredResources();
            });
            std::thread registrar([&] {
                while (!start.load()) {}
                (void)arbiter.RegisterProbe(kCamera, [] { return kCamera; });
            });
            start.store(true);
            for (;;) {
                const ResourceMask active = arbiter.ActiveResources(kCamera);
                const ResourceMask registered = arbiter.RegisteredResources();
                if (active != 0) {
                    if ((registered & kCamera) == 0) ++split_views;
                    break;
                }
            }
            stop.store(true);
            registrar.join();
            contender.join();
            RODAK_CHECK_EQ(arbiter.RegisteredResources(), kCamera);
        }
        if (split_views != 0) {
            std::fprintf(stderr, "split registration view after %d rounds\n", rounds);
        }
        RODAK_CHECK_EQ(split_views, 0);
    });
}

RODAK_TEST("resource arbiter refuses a second claim while the first is still registering") {
    for (int round = 0; round < 200; ++round) {
        ResourceArbiter arbiter;
        std::atomic<bool> start{false};
        std::atomic<int> registered{0};
        std::atomic<int> overlaps{0};
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([&] {
                while (!start.load()) {}
                const auto result = arbiter.RegisterProbe(kCamera | kOta, [] { return kCamera; });
                if (result == ProbeRegistration::kRegistered) registered.fetch_add(1);
                if (result == ProbeRegistration::kOverlap) overlaps.fetch_add(1);
            });
        }
        start.store(true);
        for (auto& thread : threads) thread.join();
        RODAK_CHECK_EQ(registered.load(), 1);
        RODAK_CHECK_EQ(overlaps.load(), 3);
        RODAK_CHECK_EQ(arbiter.RegisteredResources(), kCamera | kOta);
        RODAK_CHECK_EQ(arbiter.ActiveResources(rodakos::kAllArbitratedResources), kCamera);
    }
}

RODAK_TEST("resource arbiter prepares voice without allocating") {
    ResourceArbiter arbiter;
    bool camera = true;
    RODAK_CHECK(arbiter.RegisterProbe(kCamera, [&camera] { return camera ? kCamera : 0; }) ==
                ProbeRegistration::kRegistered);
    RODAK_CHECK(InstallHook(arbiter, [&camera] { camera = false; }));
    allocations = 0;
    count_allocations = true;
    const auto stopped = arbiter.PrepareVoiceTransport();
    const auto idle = arbiter.PrepareVoiceTransport();
    count_allocations = false;
    RODAK_CHECK(stopped == VoiceTransportPreparation::kRemoteCameraStopped);
    RODAK_CHECK(idle == VoiceTransportPreparation::kNothingToPreempt);
    RODAK_CHECK_EQ(allocations, size_t{0});
}

RODAK_TEST("resource arbiter keeps the previous hook when installing a new one cannot allocate") {
    ResourceArbiter arbiter;
    int previous_calls = 0;
    int replacement_calls = 0;
    RODAK_CHECK(InstallHook(arbiter, [&previous_calls] { ++previous_calls; }));
    ResourceArbiter::PreemptionHook replacement = [&replacement_calls] { ++replacement_calls; };
    fail_next_allocation = true;
    const bool installed = arbiter.SetRemoteCameraPreemptionHook(std::move(replacement));
    const bool injected = !fail_next_allocation;
    fail_next_allocation = false;
    RODAK_CHECK(injected);
    RODAK_CHECK_FALSE(installed);
    RODAK_CHECK(arbiter.PrepareVoiceTransport() ==
                VoiceTransportPreparation::kRemoteCameraUnverified);
    RODAK_CHECK_EQ(previous_calls, 1);
    RODAK_CHECK_EQ(replacement_calls, 0);
}

#ifndef RODAK_ARBITER_NEGATIVE_CONTROL
#ifndef RODAK_ARBITER_REJECTED_CONTRACT
RODAK_TEST("resource arbiter maps each observation to a step that never opens the transport alone") {
    using rodakos::CameraStopContext;
    using rodakos::NextVoiceTransportStep;
    using rodakos::VoiceTransportStep;
    constexpr VoiceTransportPreparation kUnconfirmed[] = {
        VoiceTransportPreparation::kRemoteCameraStillRunning,
        VoiceTransportPreparation::kRemoteCameraUnverified,
        VoiceTransportPreparation::kNoPreemptionHook,
    };
    for (const auto result : kUnconfirmed) {
        RODAK_CHECK(NextVoiceTransportStep(result, CameraStopContext::kStopCapable) ==
                    VoiceTransportStep::kStopThenConfirmRetirement);
        RODAK_CHECK(NextVoiceTransportStep(result, CameraStopContext::kUnproven) ==
                    VoiceTransportStep::kDeferWithoutTransport);
    }
    for (const auto context : {CameraStopContext::kUnproven, CameraStopContext::kStopCapable}) {
        // An idle observation still owes the retirement barrier and never stops anything.
        RODAK_CHECK(NextVoiceTransportStep(VoiceTransportPreparation::kNothingToPreempt, context) ==
                    VoiceTransportStep::kConfirmRetirement);
        RODAK_CHECK(NextVoiceTransportStep(VoiceTransportPreparation::kRemoteCameraStopped,
                                           context) == VoiceTransportStep::kConfirmRetirement);
        // The rejected contract mapped this to a direct, blocking stop.
        RODAK_CHECK(NextVoiceTransportStep(VoiceTransportPreparation::kPreparationInProgress,
                                           context) == VoiceTransportStep::kDeferWithoutTransport);
    }
}
#endif

// The rejected be42cea directive, kept verbatim so the regressions below can show that the
// same scenario drives it into the hazard the current contract avoids.
constexpr bool RejectedNeedsDirectCameraStop(VoiceTransportPreparation result) {
    return result != VoiceTransportPreparation::kNothingToPreempt &&
           result != VoiceTransportPreparation::kRemoteCameraStopped;
}

// Models the remote Camera behind StopWebRtcCameraStream: a nonrecursive operation lock held
// for the whole stop, a running flag that drops during native cleanup, and a peer task whose
// retirement is only joined afterwards. Acquiring the held operation lock is recorded rather
// than performed, because in the service it waits for a holder that is waiting for us.
struct StreamModel {
    std::atomic<bool> operation_held{false};
    std::atomic<bool> running{false};
    std::atomic<bool> retired{true};
    std::atomic<int> blocked_stops{0};
    std::atomic<int> direct_stops{0};
    std::atomic<int> transport_opens{0};
    std::atomic<int> unretired_opens{0};

    void Start() {
        retired.store(false);
        running.store(true);
    }
    bool DirectStop() {
        if (operation_held.exchange(true)) {
            blocked_stops.fetch_add(1);
            return false;
        }
        direct_stops.fetch_add(1);
        running.store(false);
        retired.store(true);
        operation_held.store(false);
        return true;
    }
    // The hook's own stop: `while_stopping` runs between native cleanup and the retirement
    // join, as a re-entrant callback or a task the stop joins would.
    template <typename Body>
    void HookStop(Body&& while_stopping) {
        RODAK_CHECK_FALSE(operation_held.exchange(true));
        running.store(false);
        while_stopping();
        retired.store(true);
        operation_held.store(false);
    }
    bool RetirementConfirmed() const { return !running.load() && retired.load(); }
    void OpenTransport() {
        transport_opens.fetch_add(1);
        if (!retired.load()) unretired_opens.fetch_add(1);
    }
};

enum class Wiring : uint8_t { kContract, kRejected };

struct VoiceStart {
    VoiceTransportPreparation result;
    bool opened;
};

// A voice start's before-transport step. `between` runs after the arbiter answered and before
// the barrier, where a viewer could start the Camera again.
template <typename Between>
VoiceStart StartVoice(const ResourceArbiter& arbiter, StreamModel& stream,
                      [[maybe_unused]] bool stop_capable, Wiring wiring, Between&& between) {
    const auto result = arbiter.PrepareVoiceTransport();
#ifdef RODAK_ARBITER_REJECTED_CONTRACT
    // Control build against be42cea: its header is the contract, so run what it prescribed.
    wiring = Wiring::kRejected;
    RODAK_CHECK(rodakos::NeedsDirectCameraStop(result) == RejectedNeedsDirectCameraStop(result));
#endif
    if (wiring == Wiring::kRejected) {
        if (RejectedNeedsDirectCameraStop(result) && !stream.DirectStop()) return {result, false};
        between();
        stream.OpenTransport();
        return {result, true};
    }
#ifndef RODAK_ARBITER_REJECTED_CONTRACT
    using rodakos::VoiceTransportStep;
    const auto step = rodakos::NextVoiceTransportStep(
        result, stop_capable ? rodakos::CameraStopContext::kStopCapable
                             : rodakos::CameraStopContext::kUnproven);
    if (step == VoiceTransportStep::kDeferWithoutTransport) return {result, false};
    if (step == VoiceTransportStep::kStopThenConfirmRetirement && !stream.DirectStop()) {
        return {result, false};
    }
    between();
    if (!stream.RetirementConfirmed()) return {result, false};
    stream.OpenTransport();
    return {result, true};
#else
    return {result, false};
#endif
}

VoiceStart StartVoice(const ResourceArbiter& arbiter, StreamModel& stream, bool stop_capable,
                      Wiring wiring) {
    return StartVoice(arbiter, stream, stop_capable, wiring, [] {});
}

struct NestedRun {
    VoiceStart outer;
    VoiceStart nested;
    int blocked_stops;
    int transport_opens;
    int unretired_opens;
};

// The hook stops the Camera, and while that stop still holds the operation lock a voice start
// runs inside it: on the hook's own thread, or on a peer task the stop joins.
NestedRun RunNestedVoiceStart(Wiring wiring, bool nested_claims_stop_capable, bool on_peer_task) {
    ResourceArbiter arbiter;
    StreamModel stream;
    stream.Start();
    RODAK_CHECK(arbiter.RegisterProbe(kCamera, [&stream] {
        return stream.running.load() ? kCamera : 0;
    }) == ProbeRegistration::kRegistered);
    VoiceStart nested{VoiceTransportPreparation::kNoPreemptionHook, false};
    RODAK_CHECK(InstallHook(arbiter, [&] {
        stream.HookStop([&] {
            const auto voice = [&] {
                nested = StartVoice(arbiter, stream, nested_claims_stop_capable, wiring);
            };
            if (on_peer_task) {
                std::thread peer(voice);
                peer.join();
            } else {
                voice();
            }
        });
    }));
    const auto outer = StartVoice(arbiter, stream, true, wiring);
    return {outer, nested, stream.blocked_stops.load(), stream.transport_opens.load(),
            stream.unretired_opens.load()};
}

RODAK_TEST("resource arbiter never lets a nested voice start stop the Camera it is inside") {
    RunWithDeadline("nested voice start", [] {
        for (const bool on_peer_task : {false, true}) {
            // Even a nested caller that wrongly claims a stop-capable context must defer.
            for (const bool claims_stop_capable : {false, true}) {
                const auto run = RunNestedVoiceStart(Wiring::kContract, claims_stop_capable,
                                                     on_peer_task);
                RODAK_CHECK(run.nested.result == kInProgress);
                RODAK_CHECK_FALSE(run.nested.opened);
                RODAK_CHECK_EQ(run.blocked_stops, 0);
                RODAK_CHECK(run.outer.result == VoiceTransportPreparation::kRemoteCameraStopped);
                RODAK_CHECK(run.outer.opened);
                RODAK_CHECK_EQ(run.transport_opens, 1);
                RODAK_CHECK_EQ(run.unretired_opens, 0);
            }
            // The rejected directive reaches the operation lock the stop still holds, which in
            // the service never returns.
            const auto rejected = RunNestedVoiceStart(Wiring::kRejected, true, on_peer_task);
            RODAK_CHECK(rejected.nested.result == kInProgress);
            RODAK_CHECK(RejectedNeedsDirectCameraStop(rejected.nested.result));
            RODAK_CHECK_EQ(rejected.blocked_stops, 1);
        }
    });
}

// An MQTT or peer-initiated teardown that does not own the arbiter flight: native cleanup has
// cleared the running flag, but the peer task's retirement has not been joined.
RODAK_TEST("resource arbiter treats a cleared running flag as no proof of Camera retirement") {
    for (const auto wiring : {Wiring::kContract, Wiring::kRejected}) {
        ResourceArbiter arbiter;
        StreamModel stream;
        stream.Start();
        int hook_calls = 0;
        RODAK_CHECK(arbiter.RegisterProbe(kCamera, [&stream] {
            return stream.running.load() ? kCamera : 0;
        }) == ProbeRegistration::kRegistered);
        RODAK_CHECK(InstallHook(arbiter, [&hook_calls] { ++hook_calls; }));
        stream.running.store(false);

        const auto start = StartVoice(arbiter, stream, true, wiring);
        RODAK_CHECK(start.result == VoiceTransportPreparation::kNothingToPreempt);
        RODAK_CHECK_EQ(hook_calls, 0);
        if (wiring == Wiring::kRejected) {
            // The rejected contract read this observation as proof and opened the transport
            // while the peer task still held its SRAM.
            RODAK_CHECK_FALSE(RejectedNeedsDirectCameraStop(start.result));
            RODAK_CHECK(start.opened);
            RODAK_CHECK_EQ(stream.unretired_opens.load(), 1);
            continue;
        }
        RODAK_CHECK_FALSE(start.opened);
        RODAK_CHECK_EQ(stream.transport_opens.load(), 0);
        RODAK_CHECK_EQ(stream.direct_stops.load(), 0);

        stream.retired.store(true);
        const auto retried = StartVoice(arbiter, stream, true, wiring);
        RODAK_CHECK(retried.result == VoiceTransportPreparation::kNothingToPreempt);
        RODAK_CHECK(retried.opened);
        RODAK_CHECK_EQ(stream.unretired_opens.load(), 0);
    }
}

RODAK_TEST("resource arbiter treats a returned hook as no proof of Camera retirement") {
    for (const auto wiring : {Wiring::kContract, Wiring::kRejected}) {
        ResourceArbiter arbiter;
        StreamModel stream;
        stream.Start();
        RODAK_CHECK(arbiter.RegisterProbe(kCamera, [&stream] {
            return stream.running.load() ? kCamera : 0;
        }) == ProbeRegistration::kRegistered);
        // Native cleanup only: the hook returns while a trampoline still owns the retirement.
        RODAK_CHECK(InstallHook(arbiter, [&stream] { stream.running.store(false); }));

        const auto start = StartVoice(arbiter, stream, true, wiring);
        RODAK_CHECK(start.result == VoiceTransportPreparation::kRemoteCameraStopped);
        if (wiring == Wiring::kRejected) {
            RODAK_CHECK(start.opened);
            RODAK_CHECK_EQ(stream.unretired_opens.load(), 1);
            continue;
        }
        RODAK_CHECK_FALSE(start.opened);
        RODAK_CHECK_EQ(stream.transport_opens.load(), 0);
    }
}

RODAK_TEST("resource arbiter treats an idle observation as no reservation against a new Camera") {
    for (const auto wiring : {Wiring::kContract, Wiring::kRejected}) {
        ResourceArbiter arbiter;
        StreamModel stream;
        RODAK_CHECK(arbiter.RegisterProbe(kCamera, [&stream] {
            return stream.running.load() ? kCamera : 0;
        }) == ProbeRegistration::kRegistered);
        RODAK_CHECK(InstallHook(arbiter, [] {}));
        // A viewer starts the stream after the probe read idle.
        const auto start = StartVoice(arbiter, stream, true, wiring, [&stream] { stream.Start(); });
        RODAK_CHECK(start.result == VoiceTransportPreparation::kNothingToPreempt);
        if (wiring == Wiring::kRejected) {
            RODAK_CHECK(start.opened);
            RODAK_CHECK_EQ(stream.unretired_opens.load(), 1);
            continue;
        }
        RODAK_CHECK_FALSE(start.opened);
        RODAK_CHECK_EQ(stream.transport_opens.load(), 0);
    }
}
#endif

}  // namespace
