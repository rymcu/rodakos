#pragma once

#include "phone_os/resource_arbiter.h"

#include <cstdint>

namespace rodakos {

// The background busy gates read only lock-free owner observations, so a poll can never wait
// on a lock an owner holds across its start, stop or cleanup. Each owner is sampled once and
// its resource and transition bits come from that one sample. Owners are sampled one after
// another, so the result is no atomic view across owners, and a clear result reserves and
// retires nothing.
struct ObservedBusyOwners {
    ResourceMask active = 0;
    // An owner in transition, or one reporting a value this code does not know. It defers like
    // an active owner but claims no resource bit: the observation does not say which it holds.
    bool unsettled = false;
};

template <typename VoiceObservation>
void AddVoiceObservation(ObservedBusyOwners& owners, VoiceObservation voice) {
    constexpr uint32_t kKnown = VoiceObservation::kFocus | VoiceObservation::kTransport |
                                VoiceObservation::kRecorder | VoiceObservation::kUnsettled;
    owners.active |= VoiceSessionMask(voice.focus_active(), voice.transport_active(),
                                      voice.recorder_active());
    if (voice.unsettled() || (voice.bits & ~kKnown) != 0) owners.unsettled = true;
}

template <typename LifecycleObservation>
void AddStreamObservation(ObservedBusyOwners& owners, LifecycleObservation lifecycle,
                          ArbitratedResource resource) {
    switch (lifecycle) {
        case LifecycleObservation::kIdle:
            return;
        case LifecycleObservation::kRunning:
            owners.active |= ResourceBit(resource);
            return;
        case LifecycleObservation::kUnsettled:
            break;
    }
    owners.unsettled = true;
}

template <typename Ota, typename Voice, typename Display, typename Camera>
ObservedBusyOwners ObserveForegroundOwners(const Ota& ota, const Voice& voice,
                                           const Display& display, const Camera& camera) {
    ObservedBusyOwners owners;
    if (ota.IsBusy()) {
        owners.active |= ResourceBit(ArbitratedResource::kOtaUpdate);
    }
    AddVoiceObservation(owners, voice.ObserveResources());
    AddStreamObservation(owners, display.ObserveLifecycle(),
                         ArbitratedResource::kRemoteDisplayStream);
    AddStreamObservation(owners, camera.ObserveLifecycle(),
                         ArbitratedResource::kRemoteCameraStream);
    return owners;
}

inline bool ShouldDeferObserved(ResourceConsumer consumer, const ObservedBusyOwners& owners) {
    return owners.unsettled || ShouldDefer(consumer, owners.active);
}

// Takes no Appearance owner: its gate runs inside its own worker, which already reports busy.
template <typename Ota, typename Voice, typename Display, typename Camera>
bool AppearanceBusyGate(const Ota& ota, const Voice& voice, const Display& display,
                        const Camera& camera) {
    return ShouldDeferObserved(ResourceConsumer::kAppearanceUpdate,
                               ObserveForegroundOwners(ota, voice, display, camera));
}

template <typename Ota, typename Voice, typename Display, typename Camera, typename Appearance>
bool InboxBusyGate(const Ota& ota, const Voice& voice, const Display& display,
                   const Camera& camera, const Appearance& appearance) {
    ObservedBusyOwners owners = ObserveForegroundOwners(ota, voice, display, camera);
    if (appearance.IsBusy()) {
        owners.active |= ResourceBit(ArbitratedResource::kAppearanceUpdate);
    }
    return ShouldDeferObserved(ResourceConsumer::kInboxSync, owners);
}

}  // namespace rodakos
