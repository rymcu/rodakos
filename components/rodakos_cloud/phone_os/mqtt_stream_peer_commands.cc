#include "phone_os/mqtt_stream_handler.h"

#include <cJSON.h>
#include <esp_timer.h>
#include <mbedtls/base64.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

// Native camera/display peer control. rodakos_cloud builds this unit only for a recipe that
// binds stream peers; without it every stream command keeps its common checks and answers
// *_stream_unavailable from mqtt_stream_handler.cc.
namespace rodakos {
namespace {
std::string EncodeJson(cJSON* root) {
    char* text = cJSON_PrintUnformatted(root);
    if (text == nullptr) {
        return "{}";
    }
    std::string result(text);
    cJSON_free(text);
    return result;
}

const char* PeerMessageTypeName(MqttStreamSignalType type) {
    switch (type) {
        case MqttStreamSignalType::kSdp:
            return "sdp";
        case MqttStreamSignalType::kCandidate:
            return "candidate";
        default:
            return "unknown";
    }
}

const char* PeerStateName(MqttStreamPeerState state) {
    switch (state) {
        case MqttStreamPeerState::kNew:
            return "new";
        case MqttStreamPeerState::kConnecting:
            return "connecting";
        case MqttStreamPeerState::kConnected:
            return "connected";
        case MqttStreamPeerState::kDataChannelConnected:
            return "data-channel-connected";
        case MqttStreamPeerState::kDisconnected:
            return "disconnected";
        case MqttStreamPeerState::kFailed:
            return "failed";
        case MqttStreamPeerState::kClosed:
            return "closed";
        case MqttStreamPeerState::kUnknown:
            return "unknown";
    }
    return "unknown";
}

bool IsTerminalPeerState(MqttStreamPeerState state) {
    return state == MqttStreamPeerState::kClosed ||
           state == MqttStreamPeerState::kFailed ||
           state == MqttStreamPeerState::kDisconnected;
}

std::string EncodeBase64(const uint8_t* data, size_t size) {
    if (data == nullptr || size == 0) {
        return {};
    }
    // Mbed TLS includes the trailing NUL in the required destination capacity.
    std::string encoded(((size + 2) / 3) * 4 + 1, '\0');
    size_t output_size = 0;
    if (mbedtls_base64_encode(reinterpret_cast<unsigned char*>(encoded.data()), encoded.size(),
                              &output_size, data, size) != 0) {
        return {};
    }
    encoded.resize(output_size);
    return encoded;
}

std::vector<uint8_t> DecodeBase64(const char* data) {
    if (data == nullptr || *data == '\0') {
        return {};
    }
    const size_t input_size = std::strlen(data);
    std::vector<uint8_t> decoded((input_size / 4) * 3 + 3);
    size_t output_size = 0;
    if (mbedtls_base64_decode(decoded.data(), decoded.size(), &output_size,
                              reinterpret_cast<const unsigned char*>(data), input_size) != 0) {
        return {};
    }
    decoded.resize(output_size);
    return decoded;
}
}  // namespace

void MqttStreamHandler::SetCameraPeer(MqttCameraStreamPeerBinding peer) {
    camera_peer_ = peer;
}

void MqttStreamHandler::SetDisplayPeer(MqttDisplayStreamPeerBinding peer) {
    display_peer_ = peer;
}

void MqttStreamHandler::SetDisplayControlCallback(DisplayControlCallback callback) {
    display_control_callback_ = std::move(callback);
}

bool MqttStreamHandler::ExecutePeerCommand(const Request& request, const std::string& command,
                                           const std::string& command_no,
                                           const std::string&, const cJSON* json,
                                           const MqttCommandContext& context, cJSON* result,
                                           std::string& error_code,
                                           MqttCommandLedger::CompletionScope& completion_scope) {
    bool success = false;
    const bool display = request.display;
    const bool exact_stop = request.exact_stop;
    const std::string& session_id = request.session_id;
    const std::string& stop_start_command = request.stop_start_command;
    if (command == (display ? "display.stream.start" : "camera.stream.start")) {
        StreamLeasePtr lease;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (!transport_.IsCommandContextCurrentLocked(context) ||
                !transport_.IsEffectAuthorityActiveLocked()) {
                error_code = "command_scope_expired";
            } else if (camera_lease_ != nullptr || display_lease_ != nullptr) {
                error_code = (display ? "display_stream_busy" : "camera_stream_busy");
            } else if (next_stream_instance_nonce_ == std::numeric_limits<uint64_t>::max()) {
                error_code = "stream_instance_capacity_exceeded";
            } else {
                ++next_stream_instance_nonce_;
                lease = std::make_shared<StreamLease>(context.client_generation,
                    context.connection_epoch, next_stream_instance_nonce_, session_id, command_no);
                (display ? display_lease_ : camera_lease_) = lease;
                (display ? display_latest_nonce_ : camera_latest_nonce_) = lease->instance_nonce;
                (display ? display_closed_lease_ : camera_closed_lease_).reset();
            }
        }
        if (lease != nullptr) {
            auto publish_signal = [this, context, lease, display](const char* event,
                const char* type, const uint8_t* data, size_t size, bool terminal = false) {
                cJSON* signal = cJSON_CreateObject();
                cJSON_AddStringToObject(signal, "status", "ok");
                cJSON* stream_result = cJSON_CreateObject();
                cJSON* stream = cJSON_CreateObject();
                cJSON_AddStringToObject(stream, "sessionId", lease->session_id.c_str());
                cJSON_AddStringToObject(stream, "event", event);
                if (type != nullptr) cJSON_AddStringToObject(stream, "type", type);
                if (data != nullptr && size > 0) {
                    const std::string encoded = EncodeBase64(data, size);
                    if (!encoded.empty()) cJSON_AddStringToObject(stream, "data", encoded.c_str());
                }
                cJSON_AddItemToObject(stream_result, display ? "displayStream" : "cameraStream", stream);
                cJSON_AddItemToObject(signal, "result", stream_result);
                const std::string encoded = EncodeJson(signal);
                cJSON_Delete(signal);
                transport_.QueueStreamPublication(context, encoded, lease, terminal, display);
            };
            auto on_signaling = [publish_signal](MqttStreamSignalType type,
                                                 std::vector<uint8_t>&& data) {
                while (!data.empty() && data.back() == 0) data.pop_back();
                publish_signal("signal", PeerMessageTypeName(type), data.data(), data.size());
            };
            auto on_state = [this, publish_signal, lease](MqttStreamPeerState state) {
                const bool terminal = IsTerminalPeerState(state);
                if (terminal) RevokeStreamLease(lease);
                publish_signal("state", PeerStateName(state), nullptr, 0, terminal);
            };
            const auto configure = [json](MqttStreamStartConfig& config, int max_chunk_size) {
                config.chunk_size = static_cast<uint16_t>(max_chunk_size);
                const cJSON* width = cJSON_GetObjectItemCaseSensitive(json, "width");
                const cJSON* height = cJSON_GetObjectItemCaseSensitive(json, "height");
                const cJSON* fps = cJSON_GetObjectItemCaseSensitive(json, "fps");
                const cJSON* chunk_size = cJSON_GetObjectItemCaseSensitive(json, "chunkSize");
                if (cJSON_IsNumber(width)) config.width = std::clamp(width->valueint, 160, 1280);
                if (cJSON_IsNumber(height)) config.height = std::clamp(height->valueint, 120, 960);
                if (cJSON_IsNumber(fps)) config.fps =
                    static_cast<uint8_t>(std::clamp(fps->valueint, 1, 15));
                if (cJSON_IsNumber(chunk_size)) config.chunk_size =
                    static_cast<uint16_t>(std::clamp(chunk_size->valueint, 1024, max_chunk_size));
            };
            bool peer_started = false;
            if (display) {
                MqttStreamStartConfig config;
                configure(config, 20000);
                config.stream_lease = lease;
                auto on_control = [this, lease](const std::string& data, DisplayControlReply reply) {
                    static std::atomic<uint64_t> next_callback{0};
                    const uint64_t callback_no = next_callback.fetch_add(1, std::memory_order_relaxed) + 1;
                    const int64_t started_us = esp_timer_get_time();
                    bool current = false;
                    {
                        std::lock_guard<std::mutex> lock(state_mutex_);
                        const int64_t acquired_us = esp_timer_get_time();
                        current = IsStreamPublicationCurrentLocked(lease, false, true);
                        const int64_t checked_us = esp_timer_get_time();
                        if (!data.empty() && checked_us - started_us >= 100000 &&
                            !control_gate_timing_pending_ && checked_us >= control_gate_next_log_us_) {
                            // Peer callbacks retain the SDK API lock. Only snapshot here;
                            // the existing MQTT worker emits the bounded sample outside locks.
                            control_gate_timing_ = {
                                callback_no, lease->instance_nonce, started_us, acquired_us,
                                checked_us, current};
                            control_gate_timing_pending_ = true;
                            control_gate_next_log_us_ = checked_us + 5000000;
                        }
                    }
                    // Teardown belongs to its captured owner even after revocation.
                    // The UI compares that lease before clearing control state.
                    if (display_control_callback_ && (data.empty() || current)) {
                        display_control_callback_(lease, data, std::move(reply));
                    } else if (reply) {
                        reply(false, "stream_lease_expired");
                    }
                };
                peer_started = display_peer_.Start(config, std::move(on_signaling),
                    std::move(on_state), std::move(on_control));
            } else {
                MqttStreamStartConfig config;
                configure(config, 10000);
                config.stream_lease = lease;
                peer_started = camera_peer_.Start(
                    config, std::move(on_signaling), std::move(on_state));
            }
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                success = peer_started && IsStreamPublicationCurrentLocked(lease, false, display);
                if (success) {
                    lease->MarkStartAccepted();
                } else {
                    lease->Revoke();
                    stream_cleanup_pending_ = true;
                    error_code = peer_started ? "command_scope_expired" : (display ? "display_stream_start_failed" : "camera_stream_start_failed");
                }
            }
            if (success) {
                cJSON_AddStringToObject(result, "sessionId", session_id.c_str());
                cJSON_AddStringToObject(result, "startCommandNo", lease->start_command_no.c_str());
                cJSON_AddStringToObject(result, "transport", "webrtc-datachannel");
            }
        }
    } else if (command == (display ? "display.stream.stop" : "camera.stream.stop")) {
        StreamLeasePtr lease;
        StreamLeasePtr closed;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            const auto& current = display ? display_lease_ : camera_lease_;
            if (!transport_.IsCommandContextCurrentLocked(context) ||
                !transport_.IsEffectAuthorityActiveLocked()) {
                error_code = "command_scope_expired";
            } else if (current != nullptr && current->session_id == session_id &&
                       (!exact_stop || current->start_command_no == stop_start_command) &&
                       IsStreamPublicationCurrentLocked(current, false, display)) {
                lease = current;
                lease->Revoke();
                stream_cleanup_pending_ = true;
            } else if (exact_stop && (closed = FindClosedStreamLocked(display, session_id, stop_start_command))) {
                success = true;
            } else {
                error_code = (display ? "display_stream_not_found" : "camera_stream_not_found");
            }
        }
        if (lease != nullptr) {
            CleanupRevokedStreamsLocked();
            std::lock_guard<std::mutex> lock(state_mutex_);
            closed = FindClosedStreamLocked(display, session_id, lease->start_command_no);
            success = transport_.IsCommandContextCurrentLocked(context) && closed == lease;
            if (!success) error_code = "command_scope_expired";
        }
        if (success) {
            cJSON_AddStringToObject(result, "sessionId", session_id.c_str());
            cJSON_AddStringToObject(result, "startCommandNo", closed->start_command_no.c_str());
            cJSON_AddStringToObject(result, "stopOutcome", lease != nullptr ? "stopped" : "already_stopped");
            if (exact_stop) completion_scope = {
                context.client_generation, context.connection_epoch, closed->instance_nonce};
        }
    } else {
        const cJSON* type_json = cJSON_GetObjectItemCaseSensitive(json, "type");
        const cJSON* data_json = cJSON_GetObjectItemCaseSensitive(json, "data");
        MqttStreamSignalType message_type = MqttStreamSignalType::kNone;
        if (cJSON_IsString(type_json) && type_json->valuestring != nullptr) {
            if (std::strcmp(type_json->valuestring, "sdp") == 0) {
                message_type = MqttStreamSignalType::kSdp;
            } else if (std::strcmp(type_json->valuestring, "candidate") == 0) {
                message_type = MqttStreamSignalType::kCandidate;
            }
        }
        if (!cJSON_IsString(data_json) || data_json->valuestring == nullptr ||
            message_type == MqttStreamSignalType::kNone) {
            error_code = "invalid_signal";
        } else {
            std::vector<uint8_t> decoded = DecodeBase64(data_json->valuestring);
            if (decoded.empty()) {
                error_code = "invalid_signal_encoding";
            } else {
                StreamLeasePtr lease;
                {
                    std::lock_guard<std::mutex> lock(state_mutex_);
                    const auto& current = display ? display_lease_ : camera_lease_;
                    if (!transport_.IsCommandContextCurrentLocked(context) ||
                        !transport_.IsEffectAuthorityActiveLocked()) {
                        error_code = "command_scope_expired";
                    } else if (current != nullptr && current->session_id == session_id &&
                               IsStreamPublicationCurrentLocked(current, false, display)) {
                        lease = current;
                    } else {
                        error_code = (display ? "display_stream_not_found" : "camera_stream_not_found");
                    }
                }
                if (lease != nullptr) {
                    success = display ? display_peer_.HandleRemoteMessage(message_type, decoded)
                                      : camera_peer_.HandleRemoteMessage(message_type, decoded);
                    if (success) cJSON_AddStringToObject(result, "sessionId", session_id.c_str());
                    else error_code = (display ? "display_signal_rejected" : "camera_signal_rejected");
                }
            }
        }
    }
    return success;
}

}  // namespace rodakos
