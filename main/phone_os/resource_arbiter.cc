#include "phone_os/resource_arbiter.h"

namespace rodakos {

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

}  // namespace rodakos
