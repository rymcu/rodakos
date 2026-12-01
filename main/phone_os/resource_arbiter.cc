#include "phone_os/resource_arbiter.h"

#include <new>
#include <utility>

namespace rodakos {

namespace {

constexpr ResourceMask kCamera = ResourceBit(ArbitratedResource::kRemoteCameraStream);

class PreparationFlight {
public:
    explicit PreparationFlight(std::atomic<bool>& busy) : busy_(busy) {
        bool expected = false;
        // Acquire pairs with the release below, so each hook run happens after the previous
        // one finished and a mutable hook target is never touched by two threads at once.
        owner_ = busy_.compare_exchange_strong(expected, true, std::memory_order_acquire,
                                               std::memory_order_relaxed);
    }
    ~PreparationFlight() {
        if (owner_) busy_.store(false, std::memory_order_release);
    }
    PreparationFlight(const PreparationFlight&) = delete;
    PreparationFlight& operator=(const PreparationFlight&) = delete;

    bool owner() const { return owner_; }

private:
    std::atomic<bool>& busy_;
    bool owner_ = false;
};

}  // namespace

ProbeRegistration ResourceArbiter::RegisterProbe(ResourceMask owned, Probe probe) {
    if (owned == 0 || (owned & ~kAllArbitratedResources) != 0 || !probe) {
        return ProbeRegistration::kInvalid;
    }
    uint32_t claimed = claims_.load(std::memory_order_relaxed);
    size_t index = 0;
    do {
        if ((claimed & owned) != 0) return ProbeRegistration::kOverlap;
        index = claimed >> kReadyShift;
        // Unreachable while owned sets are disjoint and non-empty; kept so a slot is never
        // written out of bounds.
        if (index >= kMaxProbes) return ProbeRegistration::kOverlap;
    } while (!claims_.compare_exchange_weak(claimed,
                                            (claimed | owned) + (uint32_t{1} << kReadyShift),
                                            std::memory_order_relaxed));
    // The claim makes this slot ours alone. Swapping into the empty slot cannot throw, so a
    // claimed slot is always published and its bits never strand.
    slots_[index].owned = owned;
    slots_[index].probe.swap(probe);
    view_.fetch_or(owned | (uint32_t{1} << (kReadyShift + index)), std::memory_order_release);
    return ProbeRegistration::kRegistered;
}

bool ResourceArbiter::SetRemoteCameraPreemptionHook(PreemptionHook hook) {
    std::shared_ptr<const PreemptionHook> replaced;
    if (hook) {
        try {
            replaced = std::make_shared<const PreemptionHook>(std::move(hook));
        } catch (const std::bad_alloc&) {
            return false;
        }
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        camera_preemption_.swap(replaced);
    }
    // `replaced` now holds the previous hook; its target may be destroyed here, after unlock.
    return true;
}

ResourceMask ResourceArbiter::RegisteredResources() const {
    return view_.load(std::memory_order_acquire) & kAllArbitratedResources;
}

ResourceMask ResourceArbiter::UnprobedResources(ResourceConsumer consumer) const {
    return YieldMaskFor(consumer) & ~RegisteredResources();
}

ResourceMask ResourceArbiter::ActiveIn(uint32_t view, ResourceMask of_interest) const {
    ResourceMask active = 0;
    for (size_t i = 0; i < kMaxProbes; ++i) {
        if ((view & (uint32_t{1} << (kReadyShift + i))) == 0) continue;
        const Slot& slot = slots_[i];
        if ((slot.owned & of_interest) == 0) continue;
        active |= slot.probe() & slot.owned;
    }
    return active & of_interest;
}

ResourceMask ResourceArbiter::ActiveResources(ResourceMask of_interest) const {
    return ActiveIn(view_.load(std::memory_order_acquire), of_interest);
}

ResourceMask ResourceArbiter::BusyReasons(ResourceConsumer consumer) const {
    return ActiveResources(YieldMaskFor(consumer));
}

bool ResourceArbiter::IsBusyFor(ResourceConsumer consumer) const {
    const ResourceMask yield = YieldMaskFor(consumer);
    const uint32_t view = view_.load(std::memory_order_acquire);
    for (size_t i = 0; i < kMaxProbes; ++i) {
        if ((view & (uint32_t{1} << (kReadyShift + i))) == 0) continue;
        const Slot& slot = slots_[i];
        if ((slot.owned & yield) == 0) continue;
        if ((slot.probe() & slot.owned & yield) != 0) return true;
    }
    return false;
}

std::function<bool()> ResourceArbiter::GateFor(ResourceConsumer consumer) const {
    return [this, consumer]() { return IsBusyFor(consumer); };
}

VoiceTransportPreparation ResourceArbiter::PrepareVoiceTransport() const {
    // Waiting here could deadlock a hook that re-enters, and a second runner would race the
    // first on one target or report a stream as gone while its teardown is still running.
    const PreparationFlight flight(preparing_);
    if (!flight.owner()) return VoiceTransportPreparation::kPreparationInProgress;

    const uint32_t view = view_.load(std::memory_order_acquire);
    if ((view & kCamera) != 0 && ActiveIn(view, kCamera) == 0) {
        return VoiceTransportPreparation::kNothingToPreempt;
    }
    std::shared_ptr<const PreemptionHook> hook;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        hook = camera_preemption_;
    }
    if (!hook) return VoiceTransportPreparation::kNoPreemptionHook;
    (*hook)();
    // A concurrent replacement may leave this snapshot as the last owner; drop it before the
    // probe below so the old target is destroyed here, still outside the lock.
    hook.reset();
    // A Camera probe registered while the hook ran can confirm the outcome after all.
    const uint32_t after = view_.load(std::memory_order_acquire);
    if ((after & kCamera) == 0) return VoiceTransportPreparation::kRemoteCameraUnverified;
    return ActiveIn(after, kCamera) == 0 ? VoiceTransportPreparation::kRemoteCameraStopped
                                         : VoiceTransportPreparation::kRemoteCameraStillRunning;
}

}  // namespace rodakos
