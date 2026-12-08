#include "phone_os/mqtt_stream_handler.h"

#include "phone_os/mqtt_shadow_effects_handler.h"
#if !(defined(RODAKOS_HEADLESS) && RODAKOS_HEADLESS)
#include "phone_os/webrtc_camera_service.h"
#include "phone_os/webrtc_display_service.h"
#endif

#include <cJSON.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <mbedtls/base64.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

namespace rodakos {
namespace {
// Keeps the service tag so stream diagnostics read the same as before the split.
constexpr const char* TAG = "UnifiedMqtt";

bool HasCommandJsonNul(const std::string& json) {
    for (size_t i = 0; i < json.size(); ++i) {
        if (json[i] == '\0') return true;
        if (json[i] == '\\') {
            if (json.compare(i, 6, "\\u0000") == 0) return true;
            ++i;
        }
    }
    return false;
}

#if !(defined(RODAKOS_HEADLESS) && RODAKOS_HEADLESS)
std::string EncodeJson(cJSON* root) {
    char* text = cJSON_PrintUnformatted(root);
    if (text == nullptr) {
        return "{}";
    }
    std::string result(text);
    cJSON_free(text);
    return result;
}

const char* PeerMessageTypeName(esp_peer_msg_type_t type) {
    switch (type) {
        case ESP_PEER_MSG_TYPE_SDP:
            return "sdp";
        case ESP_PEER_MSG_TYPE_CANDIDATE:
            return "candidate";
        default:
            return "unknown";
    }
}

const char* PeerStateName(esp_peer_state_t state) {
    switch (state) {
        case ESP_PEER_STATE_NEW_CONNECTION:
            return "new";
        case ESP_PEER_STATE_CONNECTING:
            return "connecting";
        case ESP_PEER_STATE_CONNECTED:
            return "connected";
        case ESP_PEER_STATE_DATA_CHANNEL_CONNECTED:
            return "data-channel-connected";
        case ESP_PEER_STATE_DISCONNECTED:
        case ESP_PEER_STATE_DATA_CHANNEL_DISCONNECTED:
            return "disconnected";
        case ESP_PEER_STATE_CONNECT_FAILED:
            return "failed";
        case ESP_PEER_STATE_CLOSED:
        case ESP_PEER_STATE_DATA_CHANNEL_CLOSED:
            return "closed";
        default:
            return "unknown";
    }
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
#endif
}  // namespace

MqttStreamHandler::Request MqttStreamHandler::ParseRequest(const std::string& command,
                                                           const cJSON* request) {
    Request parsed;
    const bool camera_command = command == "camera.stream.start" ||
        command == "camera.stream.stop" || command == "camera.stream.signal";
    const bool display_command = command == "display.stream.start" ||
        command == "display.stream.stop" || command == "display.stream.signal";
    const bool stream_stop = command == "camera.stream.stop" || command == "display.stream.stop";
    parsed.stream = camera_command || display_command;
    parsed.display = display_command;
    const cJSON* start_command_json = cJSON_GetObjectItemCaseSensitive(request, "startCommandNo");
    parsed.exact_stop = stream_stop && start_command_json != nullptr;
    parsed.stop_start_command = cJSON_IsString(start_command_json) && start_command_json->valuestring != nullptr
        ? start_command_json->valuestring : std::string();
    const cJSON* session_json = cJSON_GetObjectItemCaseSensitive(request, "sessionId");
    parsed.session_id = cJSON_IsString(session_json) && session_json->valuestring != nullptr
        ? session_json->valuestring : std::string();
    return parsed;
}

void MqttStreamHandler::HandlePcStatus(const std::string& payload) {
    cJSON* root = cJSON_Parse(payload.c_str());
    if (!cJSON_IsObject(root)) {
        ESP_LOGW(TAG, "Ignoring invalid PC status payload");
        cJSON_Delete(root);
        return;
    }
    const cJSON* host = cJSON_GetObjectItemCaseSensitive(root, "host");
    const cJSON* cpu = cJSON_GetObjectItemCaseSensitive(root, "cpu");
    const cJSON* memory = cJSON_GetObjectItemCaseSensitive(root, "memory");
    const cJSON* host_name = cJSON_IsObject(host)
                                 ? cJSON_GetObjectItemCaseSensitive(host, "name")
                                 : nullptr;
    const cJSON* cpu_usage = cJSON_IsObject(cpu)
                                 ? cJSON_GetObjectItemCaseSensitive(cpu, "usagePercent")
                                 : nullptr;
    const cJSON* memory_usage = cJSON_IsObject(memory)
                                    ? cJSON_GetObjectItemCaseSensitive(memory, "usagePercent")
                                    : nullptr;
    ESP_LOGI(TAG, "PC status received: host=%s cpu=%.1f%% memory=%.1f%%",
             cJSON_IsString(host_name) && host_name->valuestring != nullptr
                 ? host_name->valuestring
                 : "unknown",
             cJSON_IsNumber(cpu_usage) ? cpu_usage->valuedouble : -1.0,
             cJSON_IsNumber(memory_usage) ? memory_usage->valuedouble : -1.0);
    cJSON_Delete(root);
}

bool MqttStreamHandler::IsStreamPublicationCurrentLocked(
    const StreamLeasePtr& lease, bool terminal, bool display) const {
    if (lease == nullptr) return true;
    if (!transport_.IsStreamScopeCurrentLocked(lease->client_generation, lease->connection_epoch))
        return false;
    if (terminal) {
        return lease->instance_nonce == (display ? display_latest_nonce_ : camera_latest_nonce_);
    }
    return lease->IsActive() && lease == (display ? display_lease_ : camera_lease_);
}

void MqttStreamHandler::OnConnectionEpochAdvancedLocked() {
    camera_closed_lease_.reset();
    display_closed_lease_.reset();
    if (camera_lease_ != nullptr) camera_lease_->Revoke();
    if (display_lease_ != nullptr) display_lease_->Revoke();
    stream_cleanup_pending_ = camera_lease_ != nullptr || display_lease_ != nullptr;
}

void MqttStreamHandler::ForgetClosedStreamsLocked() {
    camera_closed_lease_.reset();
    display_closed_lease_.reset();
}

bool MqttStreamHandler::TakeControlGateTimingLocked(ControlGateTiming& timing) {
    const bool pending = control_gate_timing_pending_;
    timing = control_gate_timing_;
    control_gate_timing_pending_ = false;
    return pending;
}

void MqttStreamHandler::RevokeStreamLease(const StreamLeasePtr& lease) {
    if (lease == nullptr) return;
    lease->Revoke();
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (lease == camera_lease_ || lease == display_lease_) stream_cleanup_pending_ = true;
}

StreamLeasePtr MqttStreamHandler::FindClosedStreamLocked(
    bool display, const std::string& session_id, const std::string& start_command_no) const {
    const auto& closed = display ? display_closed_lease_ : camera_closed_lease_;
    if (closed == nullptr ||
        !transport_.IsStreamScopeCurrentLocked(closed->client_generation, closed->connection_epoch) ||
        (display ? display_lease_ : camera_lease_) != nullptr ||
        !closed->WasStartAccepted() || closed->IsActive() || start_command_no.empty() ||
        closed->session_id != session_id || closed->start_command_no != start_command_no ||
        closed->instance_nonce != (display ? display_latest_nonce_ : camera_latest_nonce_)) return {};
    return closed;
}

void MqttStreamHandler::CleanupRevokedStreams() {
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!stream_cleanup_pending_) return;
    }
    std::lock_guard<std::mutex> operation_lock(stream_operation_mutex_);
    CleanupRevokedStreamsLocked();
}

void MqttStreamHandler::CleanupRevokedStreamsLocked() {
    // The operation lock keeps an old instance's Stop from reaching a newly
    // started peer. Never hold the MQTT state lock while Stop joins peer callbacks.
    for (const bool display : {false, true}) {
        StreamLeasePtr lease;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            const auto& current = display ? display_lease_ : camera_lease_;
            if (current != nullptr && !current->IsActive()) lease = current;
        }
        if (lease == nullptr) continue;
        bool stop_completed = false;
#if !(defined(RODAKOS_HEADLESS) && RODAKOS_HEADLESS)
        if (display) {
            if (web_rtc_display_service_ != nullptr) {
                web_rtc_display_service_->Stop();
                stop_completed = true;
            }
        } else if (web_rtc_camera_service_ != nullptr) {
            web_rtc_camera_service_->Stop();
            stop_completed = true;
        }
#endif
        std::lock_guard<std::mutex> lock(state_mutex_);
        auto& current = display ? display_lease_ : camera_lease_;
        if (current == lease) {
            // Only the completed native join is evidence; revocation/terminal
            // callbacks alone cannot make a delayed Stop successful.
            if (stop_completed && lease->WasStartAccepted() &&
                transport_.IsStreamScopeCurrentLocked(lease->client_generation, lease->connection_epoch) &&
                lease->instance_nonce == (display ? display_latest_nonce_ : camera_latest_nonce_)) {
                (display ? display_closed_lease_ : camera_closed_lease_) = lease;
            }
            current.reset();
        }
    }
    std::lock_guard<std::mutex> lock(state_mutex_);
    stream_cleanup_pending_ = (camera_lease_ != nullptr && !camera_lease_->IsActive()) ||
                              (display_lease_ != nullptr && !display_lease_->IsActive());
}

void MqttStreamHandler::StopStream(bool display) {
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        auto& lease = display ? display_lease_ : camera_lease_;
        if (lease != nullptr) {
            lease->Revoke();
            stream_cleanup_pending_ = true;
        }
    }
    std::lock_guard<std::mutex> operation_lock(stream_operation_mutex_);
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        auto& lease = display ? display_lease_ : camera_lease_;
        if (lease != nullptr) lease->Revoke();
    }
    CleanupRevokedStreamsLocked();
}

std::unique_lock<std::mutex> MqttStreamHandler::BeginCommand(const Request& request) {
    std::unique_lock<std::mutex> operation_lock(stream_operation_mutex_, std::defer_lock);
    if (request.stream) {
        operation_lock.lock();
        CleanupRevokedStreamsLocked();
    }
    return operation_lock;
}

void MqttStreamHandler::ScopeExactStopReplay(const Request& request, const MqttCommandContext& context,
                                             const MqttCommandLedger::CompletionScope& scope,
                                             std::string& acknowledgement) {
    cJSON* cached = cJSON_Parse(acknowledgement.c_str());
    const cJSON* status = cJSON_GetObjectItemCaseSensitive(cached, "status");
    if (cJSON_IsString(status) && std::strcmp(status->valuestring, "ok") == 0) {
        std::lock_guard<std::mutex> lock(state_mutex_);
        const auto closed = FindClosedStreamLocked(request.display, request.session_id,
                                                   request.stop_start_command);
        if (!transport_.IsCommandContextCurrentLocked(context) || closed == nullptr ||
            scope.client_generation != context.client_generation ||
            scope.connection_epoch != context.connection_epoch ||
            scope.stream_instance_nonce != closed->instance_nonce) {
            // Keep the frozen ledger result; an old success cannot be
            // reissued as current-scope completion of another instance.
            acknowledgement = std::string("{\"status\":\"error\",\"errorCode\":\"") +
                (request.display ? "display" : "camera") + "_stream_not_found\"}";
        }
    }
    cJSON_Delete(cached);
}

bool MqttStreamHandler::Execute(const Request& request, const std::string& command,
                                const std::string& command_no, const std::string& payload,
                                const cJSON* json, const MqttCommandContext& context,
                                cJSON* result, std::string& error_code,
                                MqttCommandLedger::CompletionScope& completion_scope) {
    bool success = false;
    const bool display = request.display;
    const bool exact_stop = request.exact_stop;
    const std::string& session_id = request.session_id;
    const std::string& stop_start_command = request.stop_start_command;
    const std::string prefix = display ? "display" : "camera";
    bool admitted = false;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        admitted = transport_.IsCommandContextCurrentLocked(context) &&
                   transport_.IsEffectAuthorityActiveLocked();
    }
    if (!admitted) {
        error_code = "command_scope_expired";
    } else if (display ? web_rtc_display_service_ == nullptr : web_rtc_camera_service_ == nullptr) {
        error_code = prefix + "_stream_unavailable";
    } else if (!cJSON_IsObject(json)) {
        error_code = "invalid_payload";
    } else if (!HasUniqueMqttJsonKeys(json) || HasCommandJsonNul(payload)) {
        error_code = "invalid_payload";
    } else if (session_id.empty()) {
        error_code = "missing_session_id";
    } else if (exact_stop && (stop_start_command.empty() ||
               stop_start_command.size() > MqttCommandLedger::kMaxCommandNoBytes)) {
        error_code = "invalid_start_command_no";
    }
#if !(defined(RODAKOS_HEADLESS) && RODAKOS_HEADLESS)
    else if (command == prefix + ".stream.start") {
        StreamLeasePtr lease;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (!transport_.IsCommandContextCurrentLocked(context) ||
                !transport_.IsEffectAuthorityActiveLocked()) {
                error_code = "command_scope_expired";
            } else if (camera_lease_ != nullptr || display_lease_ != nullptr) {
                error_code = prefix + "_stream_busy";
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
                cJSON* result = cJSON_CreateObject();
                cJSON* stream = cJSON_CreateObject();
                cJSON_AddStringToObject(stream, "sessionId", lease->session_id.c_str());
                cJSON_AddStringToObject(stream, "event", event);
                if (type != nullptr) cJSON_AddStringToObject(stream, "type", type);
                if (data != nullptr && size > 0) {
                    const std::string encoded = EncodeBase64(data, size);
                    if (!encoded.empty()) cJSON_AddStringToObject(stream, "data", encoded.c_str());
                }
                cJSON_AddItemToObject(result, display ? "displayStream" : "cameraStream", stream);
                cJSON_AddItemToObject(signal, "result", result);
                const std::string encoded = EncodeJson(signal);
                cJSON_Delete(signal);
                transport_.QueueStreamPublication(context, encoded, lease, terminal, display);
            };
            auto on_signaling = [publish_signal](esp_peer_msg_type_t type,
                                                 std::vector<uint8_t>&& data) {
                while (!data.empty() && data.back() == 0) data.pop_back();
                publish_signal("signal", PeerMessageTypeName(type), data.data(), data.size());
            };
            auto on_state = [this, publish_signal, lease](esp_peer_state_t state) {
                const bool terminal = state == ESP_PEER_STATE_CLOSED ||
                    state == ESP_PEER_STATE_CONNECT_FAILED || state == ESP_PEER_STATE_DISCONNECTED ||
                    state == ESP_PEER_STATE_DATA_CHANNEL_CLOSED ||
                    state == ESP_PEER_STATE_DATA_CHANNEL_DISCONNECTED;
                if (terminal) RevokeStreamLease(lease);
                publish_signal("state", PeerStateName(state), nullptr, 0, terminal);
            };
            const auto configure = [json](auto& config, int max_chunk_size) {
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
                WebRtcDisplayService::Config config;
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
                peer_started = web_rtc_display_service_->Start(config, std::move(on_signaling),
                    std::move(on_state), std::move(on_control));
            } else {
                WebRtcCameraService::Config config;
                configure(config, 10000);
                config.stream_lease = lease;
                peer_started = web_rtc_camera_service_->Start(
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
                    error_code = peer_started ? "command_scope_expired" : prefix + "_stream_start_failed";
                }
            }
            if (success) {
                cJSON_AddStringToObject(result, "sessionId", session_id.c_str());
                cJSON_AddStringToObject(result, "startCommandNo", lease->start_command_no.c_str());
                cJSON_AddStringToObject(result, "transport", "webrtc-datachannel");
            }
        }
    } else if (command == prefix + ".stream.stop") {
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
                error_code = prefix + "_stream_not_found";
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
        esp_peer_msg_type_t message_type = ESP_PEER_MSG_TYPE_NONE;
        if (cJSON_IsString(type_json) && type_json->valuestring != nullptr) {
            if (std::strcmp(type_json->valuestring, "sdp") == 0) message_type = ESP_PEER_MSG_TYPE_SDP;
            else if (std::strcmp(type_json->valuestring, "candidate") == 0) {
                message_type = ESP_PEER_MSG_TYPE_CANDIDATE;
            }
        }
        if (!cJSON_IsString(data_json) || data_json->valuestring == nullptr ||
            message_type == ESP_PEER_MSG_TYPE_NONE) {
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
                        error_code = prefix + "_stream_not_found";
                    }
                }
                if (lease != nullptr) {
                    success = display ? web_rtc_display_service_->HandleRemoteMessage(message_type, decoded)
                                      : web_rtc_camera_service_->HandleRemoteMessage(message_type, decoded);
                    if (success) cJSON_AddStringToObject(result, "sessionId", session_id.c_str());
                    else error_code = prefix + "_signal_rejected";
                }
            }
        }
    }
#endif
    // A disconnect or terminal callback may have invalidated an admitted
    // operation. Finish its own peer before the next command can start one.
    CleanupRevokedStreamsLocked();
    return success;
}

}  // namespace rodakos
