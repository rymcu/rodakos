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

enum class VoiceTransportPreparation : uint8_t {
    kNothingToPreempt,
    kRemoteCameraStopped,
    kRemoteCameraStillRunning,
    // No probe owns the Camera bit, so the hook ran blind and its effect cannot be confirmed.
    kRemoteCameraUnverified,
    kNoPreemptionHook,
    // Another preparation, possibly the hook re-entering, owns the preemption right now. This
    // call ran no probe or hook and returned at once, so the Camera may still be streaming.
    kPreparationInProgress,
};

// Only these two results prove the stream is gone. Any other result leaves the caller to stop
// the Camera itself, and that stop may block on the streaming service's own lock, outside the
// arbiter, until a preemption still in progress elsewhere completes.
constexpr bool NeedsDirectCameraStop(VoiceTransportPreparation result) {
    return result != VoiceTransportPreparation::kNothingToPreempt &&
           result != VoiceTransportPreparation::kRemoteCameraStopped;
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
// - Check SetRemoteCameraPreemptionHook's result. On false no hook of the caller's is
//   installed, so keep the legacy before-transport Camera stop instead of relying on the
//   arbiter.
// - In the voice before-transport callback, whenever NeedsDirectCameraStop(result) is true,
//   call StopWebRtcCameraStream() directly, not gated on IsRunning(): the running flag can
//   drop while another task's teardown is still releasing SRAM. The stop is idempotent and
//   takes the stream operation lock, so it waits for a preemption running elsewhere. It must
//   not run on a thread that is inside the hook, whose stop already holds that lock.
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
    // including one from inside the hook or a probe, returns kPreparationInProgress at once.
    // It allocates nothing; probes and hooks are the caller's code and may.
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
