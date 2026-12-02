#include "phone_os/resource_arbiter.h"

#include "test_framework.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <functional>
#include <mutex>
#include <new>
#include <sstream>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

// Allocation accounting is per thread, so a scenario observes only its own calls.
thread_local bool count_allocations = false;
thread_local size_t allocations = 0;

}  // namespace

void* operator new(std::size_t size) {
    if (count_allocations) ++allocations;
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

constexpr ResourceMask kOta = ResourceBit(ArbitratedResource::kOtaUpdate);
constexpr ResourceMask kFocus = ResourceBit(ArbitratedResource::kVoiceFocus);
constexpr ResourceMask kTransport = ResourceBit(ArbitratedResource::kVoiceTransport);
constexpr ResourceMask kRecorder = ResourceBit(ArbitratedResource::kVoiceRecorder);
constexpr ResourceMask kDisplay = ResourceBit(ArbitratedResource::kRemoteDisplayStream);
constexpr ResourceMask kCamera = ResourceBit(ArbitratedResource::kRemoteCameraStream);
constexpr ResourceMask kAppearance = ResourceBit(ArbitratedResource::kAppearanceUpdate);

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

RODAK_TEST("resource arbiter answers consistently while owners change concurrently") {
    ResourceArbiter arbiter;
    std::atomic<bool> ota{false};
    std::atomic<bool> camera{false};
    RODAK_CHECK(arbiter.RegisterProbe(kOta, [&] { return ota.load() ? kOta : 0; }) ==
                ProbeRegistration::kRegistered);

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
                RODAK_CHECK_EQ(arbiter.ActiveResources(kCamera) & ~arbiter.RegisteredResources(),
                               ResourceMask{0});
            }
        });
    }
    for (auto& thread : threads) thread.join();
    RODAK_CHECK_EQ(arbiter.RegisteredResources(), kOta | kCamera | kAppearance);
    ota.store(false);
    camera.store(false);
    RODAK_CHECK_FALSE(arbiter.IsBusyFor(ResourceConsumer::kInboxSync));
    camera.store(true);
    RODAK_CHECK_EQ(arbiter.BusyReasons(ResourceConsumer::kAppearanceUpdate), kCamera);
}

// A query that ends up waiting on itself, for example through a probe that re-enters the
// arbiter, hangs instead of failing an assertion. The scenario runs on its own thread and the process exits with 124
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
        std::fprintf(stderr, "[FAIL] %s: did not finish re-entering the arbiter\n", name);
        std::fflush(stderr);
        std::_Exit(124);
    }
    lock.unlock();
    worker.join();
    if (failure) std::rethrow_exception(failure);
}

RODAK_TEST("resource arbiter lets a probe re-enter every query and registration") {
    RunWithDeadline("re-entrant probe", [] {
        ResourceArbiter arbiter;
        bool camera = true;
        RODAK_CHECK(arbiter.RegisterProbe(kCamera, [&] {
            (void)arbiter.RegisteredResources();
            (void)arbiter.UnprobedResources(ResourceConsumer::kInboxSync);
            return camera ? kCamera : 0;
        }) == ProbeRegistration::kRegistered);
        RODAK_CHECK(arbiter.RegisterProbe(kOta, [&] {
            RODAK_CHECK(arbiter.RegisterProbe(kOta, [] { return ResourceMask{0}; }) ==
                        ProbeRegistration::kOverlap);
            // Asks only for the Camera, so this probe is not evaluated again from inside itself.
            (void)arbiter.ActiveResources(kCamera);
            return ResourceMask{0};
        }) == ProbeRegistration::kRegistered);
        RODAK_CHECK(arbiter.IsBusyFor(ResourceConsumer::kInboxSync));
        RODAK_CHECK_EQ(arbiter.BusyReasons(ResourceConsumer::kAppearanceUpdate), kCamera);
        camera = false;
        RODAK_CHECK_FALSE(arbiter.IsBusyFor(ResourceConsumer::kInboxSync));
    });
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

RODAK_TEST("resource arbiter registers and answers every poll without allocating") {
    ResourceArbiter arbiter;
    bool camera = true;
    ResourceArbiter::Probe probe = [&camera] { return camera ? kCamera : 0; };
    allocations = 0;
    count_allocations = true;
    const auto registration = arbiter.RegisterProbe(kCamera, std::move(probe));
    const ResourceMask registered = arbiter.RegisteredResources();
    const ResourceMask unprobed = arbiter.UnprobedResources(ResourceConsumer::kInboxSync);
    const ResourceMask active = arbiter.ActiveResources(rodakos::kAllArbitratedResources);
    const ResourceMask reasons = arbiter.BusyReasons(ResourceConsumer::kAppearanceUpdate);
    const bool busy = arbiter.IsBusyFor(ResourceConsumer::kInboxSync);
    count_allocations = false;
    RODAK_CHECK(registration == ProbeRegistration::kRegistered);
    RODAK_CHECK_EQ(registered, kCamera);
    RODAK_CHECK_EQ(unprobed, (rodakos::kForegroundResources | kAppearance) & ~kCamera);
    RODAK_CHECK_EQ(active, kCamera);
    RODAK_CHECK_EQ(reasons, kCamera);
    RODAK_CHECK(busy);
    RODAK_CHECK_EQ(allocations, size_t{0});
}

// Each trait detects one entry point through which a rejected revision stopped the Camera,
// stored an effectful callback or decided a voice transport start. Built against such a
// revision through RESOURCE_ARBITER_MAIN_DIR, the suite fails on these assertions rather than
// on a missing name.
template <typename T, typename = void>
struct HasPrepareVoiceTransport : std::false_type {};
template <typename T>
struct HasPrepareVoiceTransport<
    T, std::void_t<decltype(std::declval<const T&>().PrepareVoiceTransport())>>
    : std::true_type {};

template <typename T, typename = void>
struct HasCameraPreemptionSetter : std::false_type {};
template <typename T>
struct HasCameraPreemptionSetter<
    T, std::void_t<decltype(std::declval<T&>().SetRemoteCameraPreemptionHook(nullptr))>>
    : std::true_type {};

template <typename T, typename = void>
struct HasPreemptionHookType : std::false_type {};
template <typename T>
struct HasPreemptionHookType<T, std::void_t<typename T::PreemptionHook>> : std::true_type {};

RODAK_TEST("resource arbiter exposes only observations, never a stop or transport entry point") {
    RODAK_CHECK_FALSE(HasPrepareVoiceTransport<ResourceArbiter>::value);
    RODAK_CHECK_FALSE(HasCameraPreemptionSetter<ResourceArbiter>::value);
    RODAK_CHECK_FALSE(HasPreemptionHookType<ResourceArbiter>::value);
    // The only callables the arbiter stores or hands out answer a question.
    RODAK_CHECK((std::is_same<ResourceArbiter::Probe, std::function<ResourceMask()>>::value));
    RODAK_CHECK((std::is_same<decltype(std::declval<const ResourceArbiter&>().GateFor(
                                  ResourceConsumer::kInboxSync)),
                              std::function<bool()>>::value));
    RODAK_CHECK(std::atomic<uint32_t>::is_always_lock_free);
}

std::string ReadSource(const char* path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        std::fprintf(stderr, "cannot read %s\n", path);
        return {};
    }
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

// Covers what the traits cannot see: private members and the implementation. Without a lock,
// a thread, a join or a stored effectful callback, no arbiter call can wait on the Camera's
// stop path, so the stop-join-voice cycle of the rejected revisions has nothing to close over.
RODAK_TEST("resource arbiter sources hold no lock, thread, join or effectful callback") {
    constexpr const char* kForbidden[] = {
        "std::mutex",        "lock_guard",         "unique_lock",          "std::thread",
        "condition_variable", ".join(",            "std::shared_ptr",      "PreemptionHook",
        "PrepareVoiceTransport", "VoiceTransportPreparation", "NextVoiceTransportStep",
        "CameraStopContext", "std::function<void",
    };
    for (const char* path : {RESOURCE_ARBITER_HEADER, RESOURCE_ARBITER_SOURCE}) {
        const std::string text = ReadSource(path);
        RODAK_CHECK_FALSE(text.empty());
        for (const char* token : kForbidden) {
            if (text.find(token) != std::string::npos) {
                std::fprintf(stderr, "%s contains %s\n", path, token);
            }
            RODAK_CHECK_EQ(text.find(token), std::string::npos);
        }
    }
}

}  // namespace
