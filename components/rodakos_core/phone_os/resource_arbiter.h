#pragma once

#include <cstddef>
#include <cstdint>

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

}  // namespace rodakos
