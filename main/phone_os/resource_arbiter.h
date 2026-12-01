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
};

enum class ProbeRegistration : uint8_t {
    kRegistered,
    kInvalid,
    kOverlap,
};

// Single source of truth for "who holds the scarce resources right now". The arbiter owns no
// state of its own: each owning service reports through one probe, so a stale counter can never
// disagree with the service. Probes and hooks always run with the arbiter lock released, because
// they take service locks that may in turn be held by code that queries the arbiter.
class ResourceArbiter {
public:
    using Probe = std::function<ResourceMask()>;
    using PreemptionHook = std::function<void()>;

    // Probes own disjoint, non-empty bit sets, so one slot per resource is always enough.
    static constexpr size_t kMaxProbes = kArbitratedResourceCount;

    // Each resource bit has exactly one owner; a second claim is refused rather than merged.
    // A probe's answer is masked to the bits it owns. Registration is serialized on its own
    // lock, so a probe's constructor may query the arbiter but must not register again.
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

    // Evaluates only probes that own a bit in `of_interest`.
    ResourceMask ActiveResources(ResourceMask of_interest) const;
    ResourceMask BusyReasons(ResourceConsumer consumer) const;
    // Stops at the first busy owner, in registration order, so idle owners further down are
    // not locked on every poll.
    bool IsBusyFor(ResourceConsumer consumer) const;
    // The returned gate refers to this arbiter, which must outlive every holder of the gate.
    std::function<bool()> GateFor(ResourceConsumer consumer) const;

    VoiceTransportPreparation PrepareVoiceTransport() const;

private:
    struct Slot {
        ResourceMask owned = 0;
        Probe probe;
    };

    // Slots are append-only: a slot below the published count is never written again, so a
    // query reads it without the lock and without copying the probe on every poll.
    std::array<Slot, kMaxProbes> slots_;
    std::atomic<size_t> published_{0};
    std::mutex registration_mutex_;

    // Held only to read or swap plain words and shared handles; no callable is constructed,
    // copied, run or destroyed under it.
    mutable std::mutex mutex_;
    ResourceMask registered_ = 0;
    std::shared_ptr<const PreemptionHook> camera_preemption_;
};

}  // namespace rodakos
