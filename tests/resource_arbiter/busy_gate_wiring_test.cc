// Co-compiles main/phone_os/busy_gate_policy.h against fake owners, so the gate mapping that
// ships in firmware is the one under test. The fakes mirror the owner observation types and
// also offer the legacy getters, which count calls so a gate that falls back to them fails.
#include "phone_os/busy_gate_policy.h"

#include "test_framework.h"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <new>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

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

using rodakos::AppearanceBusyGate;
using rodakos::ArbitratedResource;
using rodakos::InboxBusyGate;
using rodakos::ObservedBusyOwners;
using rodakos::ObserveForegroundOwners;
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

// Same layout and accessors as VoiceAssistantService::ResourceObservation.
struct FakeVoiceObservation {
    static constexpr uint32_t kFocus = 1U << 0;
    static constexpr uint32_t kTransport = 1U << 1;
    static constexpr uint32_t kRecorder = 1U << 2;
    static constexpr uint32_t kUnsettled = 1U << 3;
    uint32_t bits = 0;
    bool focus_active() const { return (bits & kFocus) != 0; }
    bool transport_active() const { return (bits & kTransport) != 0; }
    bool recorder_active() const { return (bits & kRecorder) != 0; }
    bool unsettled() const { return (bits & kUnsettled) != 0; }
};

// Same values as WebRtc{Camera,Display}Service::LifecycleObservation.
enum class FakeLifecycle : uint32_t { kIdle = 0, kUnsettled = 1, kRunning = 2 };

struct LegacyState {
    bool focus_active = false;
    bool transport_active = false;
    bool recorder_active = false;
};

struct FakeFlagOwner {
    std::atomic<bool> busy{false};
    mutable std::atomic<int> reads{0};
    bool IsBusy() const {
        ++reads;
        return busy.load();
    }
};

struct FakeVoice {
    // Successive ObserveResources calls cycle through `samples`.
    std::vector<uint32_t> samples{0};
    std::atomic<uint32_t> live{0};
    bool use_live = false;
    mutable size_t next = 0;
    mutable std::atomic<int> observations{0};
    mutable std::atomic<int> legacy_reads{0};

    FakeVoiceObservation ObserveResources() const {
        ++observations;
        FakeVoiceObservation observation;
        if (use_live) {
            observation.bits = live.load(std::memory_order_acquire);
        } else {
            observation.bits = samples[next++ % samples.size()];
        }
        return observation;
    }
    LegacyState GetState() const {
        ++legacy_reads;
        return {};
    }
};

struct FakeStream {
    std::atomic<uint32_t> lifecycle{0};
    mutable std::atomic<int> observations{0};
    mutable std::atomic<int> legacy_reads{0};

    FakeLifecycle ObserveLifecycle() const {
        ++observations;
        return static_cast<FakeLifecycle>(lifecycle.load(std::memory_order_acquire));
    }
    bool IsRunning() const {
        ++legacy_reads;
        return true;
    }
};

struct Owners {
    FakeFlagOwner ota;
    FakeVoice voice;
    FakeStream display;
    FakeStream camera;
    FakeFlagOwner appearance;

    bool AppearanceGate() const { return AppearanceBusyGate(ota, voice, display, camera); }
    bool InboxGate() const { return InboxBusyGate(ota, voice, display, camera, appearance); }
    ObservedBusyOwners Observe() const {
        return ObserveForegroundOwners(ota, voice, display, camera);
    }
    int LegacyReads() const {
        return voice.legacy_reads.load() + display.legacy_reads.load() +
               camera.legacy_reads.load();
    }
};

uint32_t Lifecycle(FakeLifecycle value) { return static_cast<uint32_t>(value); }

// Verbatim from the gates main.cc installed before the owner observations.
bool LegacyAppearanceGate(bool ota, bool focus, bool transport, bool recorder, bool display,
                          bool camera) {
    return ota || focus || transport || recorder || display || camera;
}
bool LegacyInboxGate(bool ota, bool focus, bool transport, bool recorder, bool display,
                     bool camera, bool appearance) {
    return ota || focus || transport || recorder || display || camera || appearance;
}

std::string ReadFile(const char* path) {
    std::ifstream file(path);
    RODAK_CHECK(file.good());
    std::stringstream text;
    text << file.rdbuf();
    return text.str();
}

std::string Between(const std::string& text, const std::string& begin, const std::string& end) {
    const size_t start = text.find(begin);
    RODAK_CHECK(start != std::string::npos);
    const size_t stop = text.find(end, start + begin.size());
    RODAK_CHECK(stop != std::string::npos);
    return text.substr(start, stop - start);
}

RODAK_TEST("settled observations match both legacy gates in every combination") {
    for (uint32_t combination = 0; combination < (1U << 7); ++combination) {
        const bool ota = (combination & (1U << 0)) != 0;
        const bool focus = (combination & (1U << 1)) != 0;
        const bool transport = (combination & (1U << 2)) != 0;
        const bool recorder = (combination & (1U << 3)) != 0;
        const bool display = (combination & (1U << 4)) != 0;
        const bool camera = (combination & (1U << 5)) != 0;
        const bool appearance = (combination & (1U << 6)) != 0;

        Owners owners;
        owners.ota.busy = ota;
        owners.voice.samples = {(focus ? FakeVoiceObservation::kFocus : 0U) |
                                (transport ? FakeVoiceObservation::kTransport : 0U) |
                                (recorder ? FakeVoiceObservation::kRecorder : 0U)};
        owners.display.lifecycle =
            Lifecycle(display ? FakeLifecycle::kRunning : FakeLifecycle::kIdle);
        owners.camera.lifecycle =
            Lifecycle(camera ? FakeLifecycle::kRunning : FakeLifecycle::kIdle);
        owners.appearance.busy = appearance;

        RODAK_CHECK_EQ(owners.AppearanceGate(),
                       LegacyAppearanceGate(ota, focus, transport, recorder, display, camera));
        RODAK_CHECK_EQ(owners.InboxGate(), LegacyInboxGate(ota, focus, transport, recorder,
                                                           display, camera, appearance));

        const ObservedBusyOwners observed = owners.Observe();
        RODAK_CHECK_FALSE(observed.unsettled);
        RODAK_CHECK_EQ(observed.active,
                       (ota ? kOta : 0U) |
                           rodakos::VoiceSessionMask(focus, transport, recorder) |
                           (display ? kDisplay : 0U) | (camera ? kCamera : 0U));
        RODAK_CHECK_EQ(owners.LegacyReads(), 0);
    }
}

RODAK_TEST("an unsettled voice owner defers both consumers without inventing a resource") {
    Owners owners;
    owners.voice.samples = {FakeVoiceObservation::kUnsettled};
    const ObservedBusyOwners observed = owners.Observe();
    RODAK_CHECK(observed.unsettled);
    RODAK_CHECK_EQ(observed.active, 0U);
    RODAK_CHECK(owners.AppearanceGate());
    RODAK_CHECK(owners.InboxGate());

    // Flags committed so far stay as reported, next to the transition.
    owners.voice.samples = {FakeVoiceObservation::kUnsettled | FakeVoiceObservation::kRecorder};
    const ObservedBusyOwners partial = owners.Observe();
    RODAK_CHECK(partial.unsettled);
    RODAK_CHECK_EQ(partial.active, kRecorder);
    RODAK_CHECK_EQ(owners.LegacyReads(), 0);
}

RODAK_TEST("an unsettled stream owner defers both consumers without inventing a resource") {
    for (int which = 0; which < 2; ++which) {
        Owners owners;
        FakeStream& stream = which == 0 ? owners.display : owners.camera;
        stream.lifecycle = Lifecycle(FakeLifecycle::kUnsettled);
        const ObservedBusyOwners observed = owners.Observe();
        RODAK_CHECK(observed.unsettled);
        RODAK_CHECK_EQ(observed.active, 0U);
        RODAK_CHECK(owners.AppearanceGate());
        RODAK_CHECK(owners.InboxGate());
        RODAK_CHECK_EQ(owners.LegacyReads(), 0);
    }
}

RODAK_TEST("unknown observations are never read as idle") {
    for (const uint32_t bits : {1U << 4, 1U << 31, 0xFFFFFFF0U}) {
        Owners owners;
        owners.voice.samples = {bits};
        const ObservedBusyOwners observed = owners.Observe();
        RODAK_CHECK(observed.unsettled);
        RODAK_CHECK_EQ(observed.active, 0U);
        RODAK_CHECK(owners.AppearanceGate());
        RODAK_CHECK(owners.InboxGate());
    }
    for (const uint32_t value : {3U, 4U, 0xFFFFFFFFU}) {
        for (int which = 0; which < 2; ++which) {
            Owners owners;
            (which == 0 ? owners.display : owners.camera).lifecycle = value;
            const ObservedBusyOwners observed = owners.Observe();
            RODAK_CHECK(observed.unsettled);
            RODAK_CHECK_EQ(observed.active, 0U);
            RODAK_CHECK(owners.AppearanceGate());
            RODAK_CHECK(owners.InboxGate());
            RODAK_CHECK_EQ(owners.LegacyReads(), 0);
        }
    }
}

RODAK_TEST("settled owners never report a transition") {
    Owners owners;
    RODAK_CHECK_FALSE(owners.Observe().unsettled);
    RODAK_CHECK_FALSE(owners.AppearanceGate());
    RODAK_CHECK_FALSE(owners.InboxGate());

    owners.voice.samples = {FakeVoiceObservation::kFocus | FakeVoiceObservation::kTransport |
                            FakeVoiceObservation::kRecorder};
    owners.display.lifecycle = Lifecycle(FakeLifecycle::kRunning);
    owners.camera.lifecycle = Lifecycle(FakeLifecycle::kRunning);
    owners.ota.busy = true;
    const ObservedBusyOwners observed = owners.Observe();
    RODAK_CHECK_FALSE(observed.unsettled);
    RODAK_CHECK_EQ(observed.active, rodakos::kForegroundResources);
}

RODAK_TEST("appearance never yields to itself and inbox yields to appearance alone") {
    Owners owners;
    owners.appearance.busy = true;
    RODAK_CHECK_FALSE(owners.AppearanceGate());
    RODAK_CHECK_EQ(owners.appearance.reads.load(), 0);
    RODAK_CHECK(owners.InboxGate());
    RODAK_CHECK_EQ(owners.appearance.reads.load(), 1);
}

RODAK_TEST("each owner is sampled once per poll and transition and resources share it") {
    Owners owners;
    // A gate that read resources and transition from separate samples would see the
    // resource-free transition first and the settled focus second, and report idle.
    owners.voice.samples = {FakeVoiceObservation::kUnsettled, FakeVoiceObservation::kFocus};
    for (int poll = 0; poll < 8; ++poll) {
        const int voice_before = owners.voice.observations.load();
        const int display_before = owners.display.observations.load();
        const int camera_before = owners.camera.observations.load();
        const int ota_before = owners.ota.reads.load();
        const int appearance_before = owners.appearance.reads.load();
        const bool inbox = poll % 2 == 0;
        RODAK_CHECK(inbox ? owners.InboxGate() : owners.AppearanceGate());
        RODAK_CHECK_EQ(owners.voice.observations.load() - voice_before, 1);
        RODAK_CHECK_EQ(owners.display.observations.load() - display_before, 1);
        RODAK_CHECK_EQ(owners.camera.observations.load() - camera_before, 1);
        RODAK_CHECK_EQ(owners.ota.reads.load() - ota_before, 1);
        RODAK_CHECK_EQ(owners.appearance.reads.load() - appearance_before, inbox ? 1 : 0);
    }
    RODAK_CHECK_EQ(owners.LegacyReads(), 0);
}

RODAK_TEST("polling allocates nothing") {
    Owners owners;
    owners.voice.samples = {FakeVoiceObservation::kUnsettled};
    owners.camera.lifecycle = Lifecycle(FakeLifecycle::kRunning);
    allocations = 0;
    count_allocations = true;
    const bool appearance = owners.AppearanceGate();
    const bool inbox = owners.InboxGate();
    count_allocations = false;
    RODAK_CHECK(appearance);
    RODAK_CHECK(inbox);
    RODAK_CHECK_EQ(allocations, 0U);
}

RODAK_TEST("a gate polled across owner transitions never reports a busy owner as idle") {
    Owners owners;
    owners.voice.use_live = true;
    // Every value the writers publish is busy or in transition, so any idle answer could only
    // come from combining two different samples of one owner.
    owners.voice.live = FakeVoiceObservation::kFocus;
    std::atomic<bool> stop{false};
    std::atomic<int> idle_answers{0};
    std::thread voice_writer([&] {
        const uint32_t sequence[] = {FakeVoiceObservation::kUnsettled,
                                     FakeVoiceObservation::kFocus,
                                     FakeVoiceObservation::kUnsettled |
                                         FakeVoiceObservation::kTransport,
                                     FakeVoiceObservation::kRecorder};
        for (size_t i = 0; !stop.load(); ++i) {
            owners.voice.live.store(sequence[i % 4], std::memory_order_release);
        }
    });
    std::vector<std::thread> readers;
    for (int reader = 0; reader < 2; ++reader) {
        readers.emplace_back([&, reader] {
            for (int poll = 0; poll < 20000; ++poll) {
                const bool busy = reader == 0 ? owners.AppearanceGate() : owners.InboxGate();
                if (!busy) ++idle_answers;
            }
        });
    }
    for (std::thread& reader : readers) reader.join();
    stop = true;
    voice_writer.join();
    RODAK_CHECK_EQ(idle_answers.load(), 0);
    RODAK_CHECK_EQ(owners.LegacyReads(), 0);
}

RODAK_TEST("main.cc installs the shared busy_gate_policy gates in place of the legacy getters") {
    const std::string policy_text = ReadFile(BUSY_GATE_POLICY_HEADER);
    for (const char* forbidden : {"GetState", "IsRunning", "lock_guard", "unique_lock", "mutex",
                                  "std::function", "new ", "Wait", "Register", "GateFor"}) {
        RODAK_CHECK(policy_text.find(forbidden) == std::string::npos);
    }

    const std::string text = ReadFile(BUSY_GATE_MAIN_CC);
    RODAK_CHECK(text.find("#include \"phone_os/busy_gate_policy.h\"") != std::string::npos);

    const std::string appearance_gate =
        Between(text, "appearance_service.SetBusyGate([]() {", "});");
    RODAK_CHECK(appearance_gate.find("rodakos::AppearanceBusyGate(ota_update_service, "
                                     "voice_assistant_service,") != std::string::npos);
    RODAK_CHECK(appearance_gate.find("web_rtc_display_service, web_rtc_camera_service);") !=
                std::string::npos);
    RODAK_CHECK(appearance_gate.find("appearance_service.", 1) == std::string::npos);
    RODAK_CHECK(appearance_gate.find("GetState") == std::string::npos);
    RODAK_CHECK(appearance_gate.find("IsRunning") == std::string::npos);

    const std::string inbox_gate = Between(text, "inbox_service.SetBusyGate([]() {", "});");
    RODAK_CHECK(inbox_gate.find("rodakos::InboxBusyGate(ota_update_service, "
                                "voice_assistant_service,") != std::string::npos);
    RODAK_CHECK(inbox_gate.find("web_rtc_display_service, web_rtc_camera_service,") !=
                std::string::npos);
    RODAK_CHECK(inbox_gate.find("appearance_service);") != std::string::npos);
    RODAK_CHECK(inbox_gate.find("GetState") == std::string::npos);
    RODAK_CHECK(inbox_gate.find("IsRunning") == std::string::npos);

    // Install order is unchanged: Appearance first, then the Inbox service and its gate.
    const size_t appearance_at = text.find("appearance_service.SetBusyGate(");
    const size_t inbox_construct_at = text.find("static rodakos::InboxService inbox_service(");
    const size_t inbox_at = text.find("inbox_service.SetBusyGate(");
    RODAK_CHECK(appearance_at != std::string::npos);
    RODAK_CHECK(appearance_at < inbox_construct_at);
    RODAK_CHECK(inbox_construct_at < inbox_at);
    size_t installs = 0;
    for (size_t at = text.find("SetBusyGate("); at != std::string::npos;
         at = text.find("SetBusyGate(", at + 1)) {
        ++installs;
    }
    RODAK_CHECK_EQ(installs, 2U);
}

}  // namespace
