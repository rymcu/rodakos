#pragma once
#include <cstdint>
#include <functional>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include "phone_os/mqtt_stream_peer.h"
#include "phone_os/stream_lease.h"
enum esp_peer_msg_type_t { ESP_PEER_MSG_TYPE_NONE, ESP_PEER_MSG_TYPE_SDP, ESP_PEER_MSG_TYPE_CANDIDATE };
enum esp_peer_state_t {
    ESP_PEER_STATE_NEW_CONNECTION, ESP_PEER_STATE_CONNECTING, ESP_PEER_STATE_CONNECTED,
    ESP_PEER_STATE_DATA_CHANNEL_CONNECTED, ESP_PEER_STATE_DISCONNECTED, ESP_PEER_STATE_CONNECT_FAILED,
    ESP_PEER_STATE_CLOSED, ESP_PEER_STATE_DATA_CHANNEL_CLOSED, ESP_PEER_STATE_DATA_CHANNEL_DISCONNECTED
};
namespace fake_stream {
inline std::atomic<unsigned> live_peers{0};
inline std::atomic<unsigned> maximum_live_peers{0};
inline void ObserveMaximum(std::atomic<unsigned>& maximum, unsigned value) {
    unsigned previous = maximum.load();
    while (value > previous && !maximum.compare_exchange_weak(previous, value)) {}
}
inline void Reset() { live_peers = 0; maximum_live_peers = 0; }
}
namespace rodakos {
class WebRtcCameraService {
public:
    struct Config { int width = 320; int height = 240; uint8_t fps = 5; uint16_t chunk_size = 10000; uint32_t connect_timeout_ms = 20000; StreamLeasePtr stream_lease; };
    using SignalingCallback = std::function<void(esp_peer_msg_type_t, std::vector<uint8_t>&&)>;
    using StateCallback = std::function<void(esp_peer_state_t)>;
    struct Callbacks { SignalingCallback signal; StateCallback state; };
    bool start_result = false;
    bool remote_result = false;
    bool synchronous_signal = false;
    bool synchronous_state = false;
    bool synchronous_terminal_state = false;
    bool terminal_on_stop_thread = false;
    std::function<void()> before_start_return;
    std::function<void()> before_stop_return;
    std::function<void()> before_remote_return;
    std::atomic<unsigned> start_calls{0};
    std::atomic<unsigned> stop_calls{0};
    std::atomic<unsigned> remote_calls{0};
    std::atomic<unsigned> terminal_callback_returns{0};
    std::atomic<unsigned> operations_in_flight{0};
    std::atomic<unsigned> maximum_overlapping_operations{0};
    std::atomic<unsigned> live_instance{0};
    std::atomic<unsigned> last_remote_instance{0};
    std::atomic<bool> running{false};
    ~WebRtcCameraService() {
        if (running.exchange(false)) --fake_stream::live_peers;
    }
    bool Start(const Config& config, SignalingCallback signal, StateCallback state) {
        Operation operation(*this);
        Callbacks callbacks{std::move(signal), std::move(state)};
        {
            std::lock_guard<std::mutex> lock(callback_mutex_);
            callbacks_.push_back(callbacks);
            leases_.push_back(config.stream_lease);
        }
        const unsigned instance = ++start_calls;
        if (synchronous_signal) callbacks.signal(ESP_PEER_MSG_TYPE_SDP, {'v', '=', '0', '\r', '\n'});
        if (synchronous_state) callbacks.state(ESP_PEER_STATE_CONNECTED);
        if (synchronous_terminal_state) callbacks.state(ESP_PEER_STATE_CLOSED);
        if (before_start_return) before_start_return();
        if (start_result) {
            live_instance = instance;
            if (!running.exchange(true))
                fake_stream::ObserveMaximum(fake_stream::maximum_live_peers, ++fake_stream::live_peers);
        }
        return start_result;
    }
    void Stop() {
        Operation operation(*this);
        ++stop_calls;
        StateCallback terminal;
        {
            std::lock_guard<std::mutex> lock(callback_mutex_);
            if (terminal_on_stop_thread && !callbacks_.empty()) terminal = callbacks_.back().state;
        }
        if (terminal) {
            std::thread callback([&]() {
                terminal(ESP_PEER_STATE_CLOSED);
                ++terminal_callback_returns;
            });
            callback.join();
        }
        if (before_stop_return) before_stop_return();
        if (running.exchange(false)) --fake_stream::live_peers;
        live_instance = 0;
    }
    bool HandleRemoteMessage(esp_peer_msg_type_t, const std::vector<uint8_t>&) {
        Operation operation(*this);
        ++remote_calls;
        last_remote_instance = live_instance.load();
        if (before_remote_return) before_remote_return();
        return remote_result && running;
    }
    Callbacks SavedCallbacks(size_t index = 0) {
        std::lock_guard<std::mutex> lock(callback_mutex_);
        return callbacks_.at(index);
    }
    // The stream lease each Start received, in Start order.
    StreamLeasePtr SavedLease(size_t index = 0) {
        std::lock_guard<std::mutex> lock(callback_mutex_);
        return leases_.at(index);
    }
private:
    struct Operation {
        WebRtcCameraService& peer;
        explicit Operation(WebRtcCameraService& value) : peer(value) {
            fake_stream::ObserveMaximum(peer.maximum_overlapping_operations, ++peer.operations_in_flight);
        }
        ~Operation() { --peer.operations_in_flight; }
    };
    std::mutex callback_mutex_;
    std::vector<Callbacks> callbacks_;
    std::vector<StreamLeasePtr> leases_;
};

inline MqttStreamSignalType ToMqttStreamSignalType(esp_peer_msg_type_t type) {
    switch (type) {
        case ESP_PEER_MSG_TYPE_SDP:
            return MqttStreamSignalType::kSdp;
        case ESP_PEER_MSG_TYPE_CANDIDATE:
            return MqttStreamSignalType::kCandidate;
        default:
            return MqttStreamSignalType::kNone;
    }
}

inline esp_peer_msg_type_t ToEspPeerMsgType(MqttStreamSignalType type) {
    switch (type) {
        case MqttStreamSignalType::kSdp:
            return ESP_PEER_MSG_TYPE_SDP;
        case MqttStreamSignalType::kCandidate:
            return ESP_PEER_MSG_TYPE_CANDIDATE;
        default:
            return ESP_PEER_MSG_TYPE_NONE;
    }
}

inline MqttStreamPeerState ToMqttStreamPeerState(esp_peer_state_t state) {
    switch (state) {
        case ESP_PEER_STATE_NEW_CONNECTION:
            return MqttStreamPeerState::kNew;
        case ESP_PEER_STATE_CONNECTING:
            return MqttStreamPeerState::kConnecting;
        case ESP_PEER_STATE_CONNECTED:
            return MqttStreamPeerState::kConnected;
        case ESP_PEER_STATE_DATA_CHANNEL_CONNECTED:
            return MqttStreamPeerState::kDataChannelConnected;
        case ESP_PEER_STATE_DISCONNECTED:
        case ESP_PEER_STATE_DATA_CHANNEL_DISCONNECTED:
            return MqttStreamPeerState::kDisconnected;
        case ESP_PEER_STATE_CONNECT_FAILED:
            return MqttStreamPeerState::kFailed;
        case ESP_PEER_STATE_CLOSED:
        case ESP_PEER_STATE_DATA_CHANNEL_CLOSED:
            return MqttStreamPeerState::kClosed;
        default:
            return MqttStreamPeerState::kUnknown;
    }
}

inline MqttCameraStreamPeerBinding BindMqttCameraStreamPeer(WebRtcCameraService* peer) {
    if (peer == nullptr) return {};
    static const MqttCameraStreamPeerOps kOps{
        [](void* ctx, const MqttStreamStartConfig& start_cfg,
           MqttStreamSignalingCallback on_signaling, MqttStreamStateCallback on_state) {
            WebRtcCameraService::Config config;
            config.stream_lease = start_cfg.stream_lease;
            config.width = start_cfg.width;
            config.height = start_cfg.height;
            config.fps = start_cfg.fps;
            config.chunk_size = start_cfg.chunk_size;
            return static_cast<WebRtcCameraService*>(ctx)->Start(
                config,
                [signal = std::move(on_signaling)](esp_peer_msg_type_t type,
                                                   std::vector<uint8_t>&& data) {
                    if (signal) signal(ToMqttStreamSignalType(type), std::move(data));
                },
                [state = std::move(on_state)](esp_peer_state_t peer_state) {
                    if (state) state(ToMqttStreamPeerState(peer_state));
                });
        },
        [](void* ctx) { static_cast<WebRtcCameraService*>(ctx)->Stop(); },
        [](void* ctx, MqttStreamSignalType type, const std::vector<uint8_t>& data) {
            return static_cast<WebRtcCameraService*>(ctx)->HandleRemoteMessage(
                ToEspPeerMsgType(type), data);
        },
    };
    return {peer, &kOps};
}

}
