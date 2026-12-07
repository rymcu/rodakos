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
}
