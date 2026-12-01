#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>

namespace rodakos {

// Owners of internal DMA SRAM or exclusive hardware that background cloud work must yield to.
enum class ArbitratedResource : uint8_t {
    kOtaUpdate = 0,
    kVoiceFocus,
    kVoiceTransport,
    kVoiceRecorder,
    kRemoteDisplayStream,
    kRemoteCameraStream,
    kAppearanceUpdate,
};

constexpr size_t kArbitratedResourceCount =
    static_cast<size_t>(ArbitratedResource::kAppearanceUpdate) + 1;

using ResourceMask = uint32_t;

constexpr ResourceMask ResourceBit(ArbitratedResource resource) {
    return ResourceMask{1} << static_cast<uint8_t>(resource);
}

constexpr ResourceMask kAllArbitratedResources =
    (ResourceMask{1} << kArbitratedResourceCount) - 1;

constexpr ResourceMask kVoiceSessionResources = ResourceBit(ArbitratedResource::kVoiceFocus) |
                                                ResourceBit(ArbitratedResource::kVoiceTransport) |
                                                ResourceBit(ArbitratedResource::kVoiceRecorder);

constexpr ResourceMask kForegroundResources = ResourceBit(ArbitratedResource::kOtaUpdate) |
                                              kVoiceSessionResources |
                                              ResourceBit(ArbitratedResource::kRemoteDisplayStream) |
                                              ResourceBit(ArbitratedResource::kRemoteCameraStream);

enum class ResourceConsumer : uint8_t {
    kAppearanceUpdate,
    kInboxSync,
};

// The yield relation is deliberately one-way. Inbox sync also yields to an Appearance update,
// but Appearance never consults Inbox or itself: its gate runs inside its own worker, which
// already reports busy, and Inbox reads Appearance's lock, so a reverse edge would add a cycle.
constexpr ResourceMask YieldMaskFor(ResourceConsumer consumer) {
    return consumer == ResourceConsumer::kInboxSync
               ? kForegroundResources | ResourceBit(ArbitratedResource::kAppearanceUpdate)
               : kForegroundResources;
}

constexpr bool ShouldDefer(ResourceConsumer consumer, ResourceMask active) {
    return (active & YieldMaskFor(consumer)) != 0;
}

constexpr ResourceMask VoiceSessionMask(bool focus_active, bool transport_active,
                                        bool recorder_active) {
    return (focus_active ? ResourceBit(ArbitratedResource::kVoiceFocus) : 0) |
           (transport_active ? ResourceBit(ArbitratedResource::kVoiceTransport) : 0) |
           (recorder_active ? ResourceBit(ArbitratedResource::kVoiceRecorder) : 0);
}

// Every result is an observation of one moment, never a permission. None of them proves the
// Camera's native retirement, and none reserves the Camera against a viewer starting it again
// right after the probe ran.
enum class VoiceTransportPreparation : uint8_t {
    // The Camera probe read idle.
    kNothingToPreempt,
    // The hook returned and the probe then read idle.
    kRemoteCameraStopped,
    kRemoteCameraStillRunning,
    // No probe owns the Camera bit, so the hook ran blind and its effect cannot be confirmed.
    kRemoteCameraUnverified,
    kNoPreemptionHook,
    // Another preparation owns the preemption right now: an overlapping voice start, or this
    // call re-entered from inside the hook, a probe, or a task the hook's stop is joining. No
    // probe or hook ran and the call returned at once, so the Camera may still be streaming and
    // its stop may hold locks this thread needs.
    kPreparationInProgress,
};

// Where the voice start runs relative to the Camera's stop path. Only the caller can know.
enum class CameraStopContext : uint8_t {
    // Anything not proven stop-capable, including the hook's own thread, a probe, and any task
    // the Camera stop joins or waits for.
    kUnproven,
    // Proven by construction: not inside the hook or a probe, not a task the Camera stop joins
    // or waits for, and holding no lock that stop path takes.
    kStopCapable,
};

enum class VoiceTransportStep : uint8_t {
    // Fail or defer this voice start. Do not open the transport, do not wait for the
    // preparation in flight, and do not stop the Camera from here.
    kDeferWithoutTransport,
    // The Camera may still stream. Stop it synchronously here, then pass the retirement barrier
    // before opening the transport.
    kStopThenConfirmRetirement,
    // The probe read idle. Open the transport only once the retirement barrier passes.
    kConfirmRetirement,
};

// No step opens the transport on the arbiter's word alone. An overlapping or re-entrant call
// always defers, whatever the context claims: the flight it collided with may be the very stop
// a direct stop here would wait for.
constexpr VoiceTransportStep NextVoiceTransportStep(VoiceTransportPreparation result,
                                                    CameraStopContext context) {
    switch (result) {
        case VoiceTransportPreparation::kNothingToPreempt:
        case VoiceTransportPreparation::kRemoteCameraStopped:
            return VoiceTransportStep::kConfirmRetirement;
        case VoiceTransportPreparation::kRemoteCameraStillRunning:
        case VoiceTransportPreparation::kRemoteCameraUnverified:
        case VoiceTransportPreparation::kNoPreemptionHook:
            return context == CameraStopContext::kStopCapable
                       ? VoiceTransportStep::kStopThenConfirmRetirement
                       : VoiceTransportStep::kDeferWithoutTransport;
        case VoiceTransportPreparation::kPreparationInProgress:
            break;
    }
    return VoiceTransportStep::kDeferWithoutTransport;
}

enum class ProbeRegistration : uint8_t {
    kRegistered,
    kInvalid,
    kOverlap,
};

// Single source of truth for "who holds the scarce resources right now". The arbiter owns no
// state of its own: each owning service reports through one probe, so a stale counter can never
// disagree with the service. Probes and hooks always run with the arbiter lock released, because
// they take service locks that may in turn be held by code that queries the arbiter.
//
// Wiring (A3a) obligations, since the arbiter cannot enforce them itself:
// - Act on NextVoiceTransportStep(result, context), never on the result alone. Report
//   kStopCapable only when proven by construction; a guard like the voice service's
//   start-in-progress flag can be part of that proof but is not one by itself.
// - kDeferWithoutTransport must reach both voice-start paths as a failed or deferred start.
//   Returning early from a void before-transport callback is not that: the interaction is
//   still current and the transport would open anyway.
// - Retirement barrier: open the transport only once the Camera's native retirement is
//   confirmed, meaning its peer task has been joined and that task's SRAM released. Either the
//   registered Camera probe keeps reporting the bit until that retirement completes, or the
//   caller joins it synchronously from a stop-capable context. A probe that only reads the
//   running flag, a hook that has returned, or IsRunning() == false is not confirmation,
//   because the stream service drops its running flag in native cleanup before the retirement
//   is joined. If the barrier cannot be confirmed, defer without the transport.
// - The window between the probe and the transport open is the wiring's own: nothing here
//   stops a viewer from starting the Camera again in it.
// - Check SetRemoteCameraPreemptionHook's result. On false, or if forming the PreemptionHook
//   argument throws first, no hook of the caller's is installed: keep the legacy
//   before-transport Camera stop and its retirement wait. If that legacy path cannot finish
//   safely from the voice context, fail the start rather than continue unconfirmed. Pass a
//   function pointer or capture-free lambda: libstdc++ stores either inside std::function, so
//   forming the argument cannot fail before the setter can report it.
// - Check UnprobedResources(...) is empty for both consumers once every probe is registered.
class ResourceArbiter {
public:
    using Probe = std::function<ResourceMask()>;
    using PreemptionHook = std::function<void()>;

    // Probes own disjoint, non-empty bit sets, so one slot per resource is always enough.
    static constexpr size_t kMaxProbes = kArbitratedResourceCount;

    // Each resource bit has exactly one owner; a second claim is refused rather than merged,
    // including a claim racing one that has not finished yet. A probe's answer is masked to the
    // bits it owns. Registration takes no lock. Probes may run on several threads at once,
    // because every busy gate polls on its own worker, so a probe must be safe to call
    // concurrently with itself.
    ProbeRegistration RegisterProbe(ResourceMask owned, Probe probe);

    // Voice preempts the remote Camera stream without resuming it afterwards: a streaming
    // session leaves too little contiguous internal SRAM for the voice transport task, and a
    // resumed stream would need a fresh viewer request anyway. The hook must be idempotent.
    // The lock only swaps a shared handle, so a replaced hook's target is destroyed after the
    // lock is released, possibly by a PrepareVoiceTransport call still running it. Each
    // non-empty hook costs one allocation here, never on the voice path; when it fails the
    // previous hook stays in place and this returns false.
    bool SetRemoteCameraPreemptionHook(PreemptionHook hook);

    ResourceMask RegisteredResources() const;
    // Resources a consumer would yield to but nobody reports. Gates fail open on them, matching
    // the unset busy gate they replace, so the wiring step must check this is empty.
    ResourceMask UnprobedResources(ResourceConsumer consumer) const;

    // Evaluates only probes that own a bit in `of_interest`. A bit any query reports active is
    // already in RegisteredResources(), because both read the same registration word.
    ResourceMask ActiveResources(ResourceMask of_interest) const;
    ResourceMask BusyReasons(ResourceConsumer consumer) const;
    // Stops at the first busy owner, in registration order, so idle owners further down are
    // not locked on every poll.
    bool IsBusyFor(ResourceConsumer consumer) const;
    // The returned gate refers to this arbiter, which must outlive every holder of the gate.
    std::function<bool()> GateFor(ResourceConsumer consumer) const;

    // Single-flight and nonblocking: one call at a time probes the Camera and runs the hook,
    // so the hook target never runs on two threads at once. A call that overlaps another,
    // including one from inside the hook or a probe, returns kPreparationInProgress at once,
    // which only ever means to defer. It allocates nothing; probes and hooks are the caller's
    // code and may.
    VoiceTransportPreparation PrepareVoiceTransport() const;

private:
    struct Slot {
        ResourceMask owned = 0;
        Probe probe;
    };

    // One word holds both the owned mask and which slots are readable, so a reader can never
    // find a probe whose bits RegisteredResources() does not yet report, or the reverse.
    static constexpr unsigned kReadyShift = 16;
    static_assert(kAllArbitratedResources < (ResourceMask{1} << kReadyShift),
                  "owned bits must fit below the ready-slot bits");
    static_assert(kMaxProbes <= 32 - kReadyShift, "ready-slot bits must fit the word");

    // Evaluates the ready probes of one registration view that own a bit in `of_interest`.
    ResourceMask ActiveIn(uint32_t view, ResourceMask of_interest) const;

    // A slot is written once by the registration that claimed it, before its ready bit is set,
    // and never again, so readers call its probe without a lock and without a copy.
    std::array<Slot, kMaxProbes> slots_;
    // Owned bits of claims, finished or not, and the next slot index above kReadyShift.
    std::atomic<uint32_t> claims_{0};
    // Owned bits and ready-slot bits of finished registrations.
    std::atomic<uint32_t> view_{0};

    mutable std::atomic<bool> preparing_{false};

    // Held only to read or swap the shared handle; no callable is constructed, copied, run or
    // destroyed under it.
    mutable std::mutex mutex_;
    std::shared_ptr<const PreemptionHook> camera_preemption_;
};

}  // namespace rodakos
