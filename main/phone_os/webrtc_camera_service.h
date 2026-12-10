#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <vector>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "esp_peer.h"
#include "phone_os/mqtt_stream_peer.h"
#include "phone_os/stream_lease.h"
#include "phone_os/task-retirement.h"
#include "phone_os/webrtc-peer-resources.h"

namespace rodakos {

class CameraService;

/**
 * Owns one ESP peer connection used to publish the camera as JPEG frames over
 * an ordered WebRTC data channel. Signalling is intentionally supplied by the
 * caller so this class can be used by MQTT, HTTP or a future Rodak gateway.
 */
class WebRtcCameraService {
public:
    using SignalingCallback =
        std::function<void(esp_peer_msg_type_t type, std::vector<uint8_t>&& payload)>;
    using StateCallback = std::function<void(esp_peer_state_t state)>;

    struct Config {
        int width = 320;
        int height = 240;
        uint8_t fps = 5;
        uint16_t chunk_size = 10000;
        esp_peer_role_t role = ESP_PEER_ROLE_CONTROLLING;
        // ICE + DTLS + SCTP must open the JPEG channel within this window, or the
        // session ends as CONNECT_FAILED and releases the peer and camera.
        uint32_t connect_timeout_ms = 20000;
        // Optional revocable stream. When set, the JPEG channel opens only while it is active.
        StreamLeasePtr stream_lease;
    };

    explicit WebRtcCameraService(CameraService* camera_service);
    ~WebRtcCameraService();

    WebRtcCameraService(const WebRtcCameraService&) = delete;
    WebRtcCameraService& operator=(const WebRtcCameraService&) = delete;

    // Starts preview, opens esp_peer, creates the JPEG channel and emits local SDP.
    bool Start(const Config& config, SignalingCallback on_signaling, StateCallback on_state = {});
    // From a callback of the Start in progress, Stop only records the cancel. Any other caller
    // waits until that Start generation has closed, its terminal callback has returned and its
    // callback targets and stream lease have been destroyed.
    void Stop();

    // Feed the SDP or trickled ICE candidate received from the remote peer.
    bool HandleRemoteMessage(esp_peer_msg_type_t type, const uint8_t* data, size_t size);
    bool HandleRemoteMessage(esp_peer_msg_type_t type, const std::vector<uint8_t>& data) {
        return HandleRemoteMessage(type, data.data(), data.size());
    }

    bool IsRunning() const;
    bool IsChannelOpen() const;

    // kIdle and kRunning equal IsRunning() once Start and Stop have settled. kUnsettled covers
    // Start setup and rollback, a requested stop and the terminal callback. An observation is
    // a snapshot only: kIdle proves no peer task retirement and reserves nothing against a
    // later Start.
    enum class LifecycleObservation : uint32_t { kIdle = 0, kUnsettled = 1, kRunning = 2 };
    // Takes no lock, so it answers while a Start, Stop or callback holds the service mutex.
    LifecycleObservation ObserveLifecycle() const;

private:
    static int OnPeerState(esp_peer_state_t state, void* ctx);
    static int OnPeerMessage(esp_peer_msg_t* message, void* ctx);
    static int OnChannelOpen(esp_peer_data_channel_info_t* channel, void* ctx);
    static int OnChannelClose(esp_peer_data_channel_info_t* channel, void* ctx);
    static void PeerTaskEntry(void* arg);

    void PeerTask();
    void RequestStop(esp_peer_state_t state);
    void FinishStop();
    void HandleJpeg(std::vector<uint8_t>&& jpeg, uint32_t sequence, int64_t timestamp_us);
    bool SendJpegChunks(const std::vector<uint8_t>& jpeg);
    void EmitState(esp_peer_state_t state);
    void EmitMessage(esp_peer_msg_t* message);
    // Both are called with mutex_ held.
    void MarkLifecycleUnsettled();
    void PublishCommittedLifecycle();

    // main.cc keeps this object in internal .bss. Members are ordered so the ESP32-S3 layout has
    // no padding and stays within the size asserted in webrtc_camera_service.cc.
    CameraService* camera_service_ = nullptr;
    // esp_peer_new_connection may synchronously emit the local SDP callback.
    mutable std::recursive_mutex mutex_;
    // Protect a borrowed peer handle against close while MQTT/JPEG sends finish.
    // The default esp_peer implementation is single-threaded: main_loop,
    // signalling, channel creation and data sends must not overlap close.
    // Recursive ownership is required because callbacks run inline from
    // main_loop and may create a data channel.
    std::recursive_mutex peer_api_mutex_;
    uint32_t connect_timeout_ms_ = 0;
    // esp_timer time at which an unopened channel ends the session; 0 once open.
    int64_t connect_deadline_us_ = 0;
    StreamLeasePtr stream_lease_;
    WebRtcPeerResources peer_resources_{};
    SignalingCallback signaling_callback_;
    StateCallback state_callback_;
    esp_peer_handle_t peer_ = nullptr;
    TaskRetirementOwner task_retirement_owner_;
    TaskRetirementTicket peer_retirement_;
    TaskHandle_t peer_task_ = nullptr;
    // Start generation placeholder: the task that runs Start, from its admission until this
    // generation publishes peer_task_ and peer_retirement_, or, after a cancel or a startup
    // failure, until its peer has closed, its terminal callback has returned and its callback
    // targets and lease have been destroyed. Until then peer_retirement_ is empty or names a
    // predecessor, so Stop must not join it or close the peer the SDK is still using.
    TaskHandle_t start_owner_ = nullptr;
    // Counts admitted Starts, so a waiting Stop leaves when its own generation's placeholder
    // clears, even if the same task admits the next Start at once.
    uint32_t start_generation_ = 0;
    esp_peer_state_t terminal_state_ = ESP_PEER_STATE_CLOSED;
    // Written only under mutex_ by release stores; read by ObserveLifecycle's acquire load
    // without it. No other atomic operation may touch it; see the asserts in ObserveLifecycle.
    std::atomic<uint32_t> lifecycle_{static_cast<uint32_t>(LifecycleObservation::kIdle)};
    uint16_t chunk_size_ = 0;
    // xTaskCreateWithCaps may schedule the task before publishing its output
    // handle. Keep the task parked until Start has stored the handle.
    bool peer_task_ready_ = false;
    bool closing_ = false;
    bool stop_requested_ = false;
    bool running_ = false;
    bool channel_open_ = false;
    bool channel_requested_ = false;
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

}  // namespace rodakos
