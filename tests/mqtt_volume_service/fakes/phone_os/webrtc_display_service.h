#pragma once
#include "phone_os/webrtc_camera_service.h"
#include "phone_os/stream_lease.h"
#include <string>
namespace rodakos {
class WebRtcDisplayService : public WebRtcCameraService {
public:
    // stream_lease is the inherited Camera field, as in production; the base Start records it.
    struct Config : WebRtcCameraService::Config {};
    using ControlReply = std::function<void(bool, const char*)>;
    using ControlCallback = std::function<void(const std::string&, ControlReply)>;
    bool Start(const Config& config, SignalingCallback signal, StateCallback state, ControlCallback control) {
        {
            std::lock_guard<std::mutex> lock(control_mutex_);
            controls_.push_back(std::move(control));
        }
        return WebRtcCameraService::Start(config, std::move(signal), std::move(state));
    }
    ControlCallback SavedControl(size_t index = 0) {
        std::lock_guard<std::mutex> lock(control_mutex_);
        return controls_.at(index);
    }
private:
    std::mutex control_mutex_;
    std::vector<ControlCallback> controls_;
};

inline MqttDisplayStreamPeerBinding BindMqttDisplayStreamPeer(WebRtcDisplayService* peer) {
    if (peer == nullptr) return {};
    static const MqttDisplayStreamPeerOps kOps{
        [](void* ctx, const MqttStreamStartConfig& start_cfg,
           MqttStreamSignalingCallback on_signaling, MqttStreamStateCallback on_state,
           MqttDisplayStreamControlCallback on_control) {
            WebRtcDisplayService::Config config;
            config.stream_lease = start_cfg.stream_lease;
            config.width = start_cfg.width;
            config.height = start_cfg.height;
            config.fps = start_cfg.fps;
            config.chunk_size = start_cfg.chunk_size;
            return static_cast<WebRtcDisplayService*>(ctx)->Start(
                config,
                [signal = std::move(on_signaling)](esp_peer_msg_type_t type,
                                                   std::vector<uint8_t>&& data) {
                    if (signal) signal(ToMqttStreamSignalType(type), std::move(data));
                },
                [state = std::move(on_state)](esp_peer_state_t peer_state) {
                    if (state) state(ToMqttStreamPeerState(peer_state));
                },
                std::move(on_control));
        },
        [](void* ctx) { static_cast<WebRtcDisplayService*>(ctx)->Stop(); },
        [](void* ctx, MqttStreamSignalType type, const std::vector<uint8_t>& data) {
            return static_cast<WebRtcDisplayService*>(ctx)->HandleRemoteMessage(
                ToEspPeerMsgType(type), data);
        },
    };
    return {peer, &kOps};
}

}
