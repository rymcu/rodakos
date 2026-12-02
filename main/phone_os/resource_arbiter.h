#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>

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

enum class ProbeRegistration : uint8_t {
    kRegistered,
    kInvalid,
    kOverlap,
};

// Single source of truth for "who holds the scarce resources right now". The arbiter owns no
// state of its own: each owning service reports through one probe, so a stale counter can never
// disagree with the service. It only observes. It holds no lock and no callback other than the
// probes, and it never stops, joins, reserves or admits anything, so no arbiter call can wait on
// a resource owner's stop path or make one wait on the caller.
//
// Probe contract, which the arbiter cannot enforce:
// - Report the owner's current state and nothing else. Never stop, join or wait for the owner,
//   never take a lock the owner holds across its stop, start or retirement, and never call back
//   into code that may.
// - Be safe to call on several threads at once, including concurrently with itself, because
//   every busy gate polls on its own worker.
// - A clear bit is a snapshot, not a grant. It proves no retirement, for example of the Camera
//   peer task's SRAM, reserves nothing against an owner starting again right after, and gives
//   no caller authority to open a voice transport. Wiring that needs any of that owns it.
//
// The wiring step must check UnprobedResources(...) is empty for both consumers once every probe
// is registered.
class ResourceArbiter {
public:
    using Probe = std::function<ResourceMask()>;

    // Probes own disjoint, non-empty bit sets, so one slot per resource is always enough.
    static constexpr size_t kMaxProbes = kArbitratedResourceCount;

    // Each resource bit has exactly one owner; a second claim is refused rather than merged,
    // including a claim racing one that has not finished yet. A probe's answer is masked to the
    // bits it owns. Registration takes no lock.
    ProbeRegistration RegisterProbe(ResourceMask owned, Probe probe);

    ResourceMask RegisteredResources() const;
    // Resources a consumer would yield to but nobody reports. Gates fail open on them, matching
    // the unset busy gate they replace, so the wiring step must check this is empty.
    ResourceMask UnprobedResources(ResourceConsumer consumer) const;

    // Evaluates only probes that own a bit in `of_interest`. A bit any query reports active is
    // already in RegisteredResources(), because both read the same registration word.
    ResourceMask ActiveResources(ResourceMask of_interest) const;
    ResourceMask BusyReasons(ResourceConsumer consumer) const;
    // Stops at the first busy owner, in registration order, so idle owners further down are
    // not probed on every poll.
    bool IsBusyFor(ResourceConsumer consumer) const;
    // The returned gate refers to this arbiter, which must outlive every holder of the gate.
    std::function<bool()> GateFor(ResourceConsumer consumer) const;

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
};

}  // namespace rodakos
