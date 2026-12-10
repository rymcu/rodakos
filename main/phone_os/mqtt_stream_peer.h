#pragma once

#include "phone_os/stream_lease.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace rodakos {

enum class MqttStreamSignalType : uint8_t {
    kNone = 0,
    kSdp = 1,
    kCandidate = 2,
};

enum class MqttStreamPeerState : uint8_t {
    kNew = 0,
    kConnecting = 1,
    kConnected = 2,
    kDataChannelConnected = 3,
    kDisconnected = 4,
    kFailed = 5,
    kClosed = 6,
    kUnknown = 7,
};

struct MqttStreamStartConfig {
    StreamLeasePtr stream_lease;
    int width = 320;
    int height = 240;
    uint8_t fps = 5;
    uint16_t chunk_size = 10000;
};

using MqttStreamSignalingCallback =
    std::function<void(MqttStreamSignalType type, std::vector<uint8_t>&& payload)>;
using MqttStreamStateCallback = std::function<void(MqttStreamPeerState state)>;
using MqttDisplayStreamControlReply = std::function<void(bool accepted, const char* reason)>;
using MqttDisplayStreamControlCallback =
    std::function<void(const std::string& payload, MqttDisplayStreamControlReply reply)>;

struct MqttCameraStreamPeerOps {
    bool (*start)(void* context, const MqttStreamStartConfig& config,
                  MqttStreamSignalingCallback on_signaling,
                  MqttStreamStateCallback on_state) = nullptr;
    void (*stop)(void* context) = nullptr;
    bool (*handle_remote_message)(void* context, MqttStreamSignalType type,
                                  const std::vector<uint8_t>& data) = nullptr;
};

struct MqttCameraStreamPeerBinding {
    void* context = nullptr;
    const MqttCameraStreamPeerOps* ops = nullptr;

    constexpr MqttCameraStreamPeerBinding() = default;
    constexpr MqttCameraStreamPeerBinding(std::nullptr_t) {}
    constexpr MqttCameraStreamPeerBinding(void* ctx, const MqttCameraStreamPeerOps* table)
        : context(ctx), ops(table) {}

    template <typename Service,
              typename = std::enable_if_t<!std::is_same_v<std::decay_t<Service>, void> &&
                                          !std::is_same_v<std::decay_t<Service>,
                                                          MqttCameraStreamPeerBinding>>>
    MqttCameraStreamPeerBinding(Service* service)
        : MqttCameraStreamPeerBinding(service == nullptr ? MqttCameraStreamPeerBinding{}
                                                         : BindMqttCameraStreamPeer(service)) {}

    explicit constexpr operator bool() const { return context != nullptr && ops != nullptr; }

    bool Start(const MqttStreamStartConfig& config, MqttStreamSignalingCallback on_signaling,
               MqttStreamStateCallback on_state) const {
        if (context == nullptr || ops == nullptr || ops->start == nullptr) return false;
        return ops->start(context, config, std::move(on_signaling), std::move(on_state));
    }

    void Stop() const {
        if (context != nullptr && ops != nullptr && ops->stop != nullptr) {
            ops->stop(context);
        }
    }

    bool HandleRemoteMessage(MqttStreamSignalType type, const std::vector<uint8_t>& data) const {
        if (context == nullptr || ops == nullptr || ops->handle_remote_message == nullptr) {
            return false;
        }
        return ops->handle_remote_message(context, type, data);
    }
};

struct MqttDisplayStreamPeerOps {
    bool (*start)(void* context, const MqttStreamStartConfig& config,
                  MqttStreamSignalingCallback on_signaling, MqttStreamStateCallback on_state,
                  MqttDisplayStreamControlCallback on_control) = nullptr;
    void (*stop)(void* context) = nullptr;
    bool (*handle_remote_message)(void* context, MqttStreamSignalType type,
                                  const std::vector<uint8_t>& data) = nullptr;
};

struct MqttDisplayStreamPeerBinding {
    void* context = nullptr;
    const MqttDisplayStreamPeerOps* ops = nullptr;

    constexpr MqttDisplayStreamPeerBinding() = default;
    constexpr MqttDisplayStreamPeerBinding(std::nullptr_t) {}
    constexpr MqttDisplayStreamPeerBinding(void* ctx, const MqttDisplayStreamPeerOps* table)
        : context(ctx), ops(table) {}

    template <typename Service,
              typename = std::enable_if_t<!std::is_same_v<std::decay_t<Service>, void> &&
                                          !std::is_same_v<std::decay_t<Service>,
                                                          MqttDisplayStreamPeerBinding>>>
    MqttDisplayStreamPeerBinding(Service* service)
        : MqttDisplayStreamPeerBinding(service == nullptr ? MqttDisplayStreamPeerBinding{}
                                                          : BindMqttDisplayStreamPeer(service)) {}

    explicit constexpr operator bool() const { return context != nullptr && ops != nullptr; }

    bool Start(const MqttStreamStartConfig& config, MqttStreamSignalingCallback on_signaling,
               MqttStreamStateCallback on_state,
               MqttDisplayStreamControlCallback on_control) const {
        if (context == nullptr || ops == nullptr || ops->start == nullptr) return false;
        return ops->start(context, config, std::move(on_signaling), std::move(on_state),
                          std::move(on_control));
    }

    void Stop() const {
        if (context != nullptr && ops != nullptr && ops->stop != nullptr) {
            ops->stop(context);
        }
    }

    bool HandleRemoteMessage(MqttStreamSignalType type, const std::vector<uint8_t>& data) const {
        if (context == nullptr || ops == nullptr || ops->handle_remote_message == nullptr) {
            return false;
        }
        return ops->handle_remote_message(context, type, data);
    }
};

}  // namespace rodakos
