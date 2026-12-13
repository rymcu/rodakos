#include "phone_os/mqtt_stream_handler.h"

#include "phone_os/mqtt_shadow_effects_handler.h"

#include <cJSON.h>
#include <esp_log.h>

#include <cstring>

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
        if (display) {
            if (display_peer_) {
                display_peer_.Stop();
                stop_completed = true;
            }
        } else if (camera_peer_) {
            camera_peer_.Stop();
            stop_completed = true;
        }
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
    bool admitted = false;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        admitted = transport_.IsCommandContextCurrentLocked(context) &&
                   transport_.IsEffectAuthorityActiveLocked();
    }
    if (!admitted) {
        error_code = "command_scope_expired";
    } else if (display ? !display_peer_ : !camera_peer_) {
        error_code = (display ? "display_stream_unavailable" : "camera_stream_unavailable");
    } else if (!cJSON_IsObject(json)) {
        error_code = "invalid_payload";
    } else if (!HasUniqueMqttJsonKeys(json) || HasCommandJsonNul(payload)) {
        error_code = "invalid_payload";
    } else if (session_id.empty()) {
        error_code = "missing_session_id";
    } else if (exact_stop && (stop_start_command.empty() ||
               stop_start_command.size() > MqttCommandLedger::kMaxCommandNoBytes)) {
        error_code = "invalid_start_command_no";
    } else {
#if defined(RODAKOS_CLOUD_STREAM_PEERS)
        success = ExecutePeerCommand(request, command, command_no, payload, json, context,
                                     result, error_code, completion_scope);
#else
        // Unreachable: without the peer unit no peer can be bound, and the check above answers.
        static_cast<void>(command);
        static_cast<void>(command_no);
        static_cast<void>(result);
        static_cast<void>(completion_scope);
        error_code = (display ? "display_stream_unavailable" : "camera_stream_unavailable");
#endif
    }
    // A disconnect or terminal callback may have invalidated an admitted
    // operation. Finish its own peer before the next command can start one.
    CleanupRevokedStreamsLocked();
    return success;
}

}  // namespace rodakos
