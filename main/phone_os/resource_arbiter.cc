#include "phone_os/resource_arbiter.h"

#include <utility>

namespace rodakos {

ProbeRegistration ResourceArbiter::RegisterProbe(ResourceMask owned, Probe probe) {
    if (owned == 0 || (owned & ~kAllArbitratedResources) != 0 || !probe) {
        return ProbeRegistration::kInvalid;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if ((registered_ & owned) != 0) return ProbeRegistration::kOverlap;
    const size_t index = published_.load(std::memory_order_relaxed);
    slots_[index].owned = owned;
    slots_[index].probe = std::move(probe);
    registered_ |= owned;
    published_.store(index + 1, std::memory_order_release);
    return ProbeRegistration::kRegistered;
}

void ResourceArbiter::SetRemoteCameraPreemptionHook(PreemptionHook hook) {
    std::lock_guard<std::mutex> lock(mutex_);
    camera_preemption_ = std::move(hook);
}

ResourceMask ResourceArbiter::RegisteredResources() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return registered_;
}

ResourceMask ResourceArbiter::UnprobedResources(ResourceConsumer consumer) const {
    return YieldMaskFor(consumer) & ~RegisteredResources();
}

ResourceMask ResourceArbiter::ActiveResources(ResourceMask of_interest) const {
    ResourceMask active = 0;
    const size_t count = published_.load(std::memory_order_acquire);
    for (size_t i = 0; i < count; ++i) {
        const Slot& slot = slots_[i];
        if ((slot.owned & of_interest) == 0) continue;
        active |= slot.probe() & slot.owned;
    }
    return active & of_interest;
}

ResourceMask ResourceArbiter::BusyReasons(ResourceConsumer consumer) const {
    return ActiveResources(YieldMaskFor(consumer));
}

bool ResourceArbiter::IsBusyFor(ResourceConsumer consumer) const {
    const ResourceMask yield = YieldMaskFor(consumer);
    const size_t count = published_.load(std::memory_order_acquire);
    for (size_t i = 0; i < count; ++i) {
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
    constexpr ResourceMask kCamera = ResourceBit(ArbitratedResource::kRemoteCameraStream);
    const bool probed = (RegisteredResources() & kCamera) != 0;
    if (probed && ActiveResources(kCamera) == 0) {
        return VoiceTransportPreparation::kNothingToPreempt;
    }
    PreemptionHook hook;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        hook = camera_preemption_;
    }
    if (!hook) return VoiceTransportPreparation::kNoPreemptionHook;
    hook();
    if (!probed) return VoiceTransportPreparation::kRemoteCameraUnverified;
    return ActiveResources(kCamera) == 0 ? VoiceTransportPreparation::kRemoteCameraStopped
                                         : VoiceTransportPreparation::kRemoteCameraStillRunning;
}

}  // namespace rodakos
