#include "phone_os/realtime_voice_contract.h"
#include "phone_os/voice_assistant_transport.h"

#include <cJSON.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace rodakos {

namespace {

std::string JsonToString(cJSON* root) {
    char* json = cJSON_PrintUnformatted(root);
    if (json == nullptr) {
        return "{}";
    }
    std::string result(json);
    cJSON_free(json);
    return result;
}

void AddAudio(cJSON* object, const char* name, int sample_rate, int channels,
              int frame_duration_ms) {
    cJSON* audio = cJSON_CreateObject();
    cJSON_AddStringToObject(audio, "codec", "opus");
    cJSON_AddNumberToObject(audio, "sampleRateHz", sample_rate);
    cJSON_AddNumberToObject(audio, "channels", channels);
    cJSON_AddNumberToObject(audio, "frameDurationMs", frame_duration_ms);
    cJSON_AddItemToObject(object, name, audio);
}

void AddEnvelope(cJSON* root, const char* event, const std::string& session_id) {
    cJSON_AddStringToObject(root, "event", event);
    if (std::strcmp(event, kRealtimeVoiceEventSessionOpen) != 0) {
        cJSON_AddStringToObject(root, "sessionId", session_id.c_str());
    }
}

}  // namespace

std::string BuildRealtimeVoiceSessionOpenMessage(const RealtimeVoiceDescriptor& descriptor,
                                                 bool supports_device_vad_epoch,
                                                 uint32_t generation,
                                                 uint32_t announce_seq,
                                                 bool request_caption) {
    // Generation zero is reserved for the not-established state.  Emitting a
    // session.open frame with zero would let a peer associate the handshake
    // with an invalid/stale transport lifecycle, so fail closed at the
    // contract boundary instead of relying on every caller to pre-validate.
    if (generation == 0) {
        return {};
    }
    cJSON* root = cJSON_CreateObject();
    AddEnvelope(root, kRealtimeVoiceEventSessionOpen, "");
    cJSON_AddStringToObject(root, "protocol", kRodakRealtimeVoiceProtocol);
    cJSON_AddNumberToObject(root, "protocolVersion", descriptor.protocol_version);
    cJSON_AddNumberToObject(root, "generation", generation);
    const std::vector<std::string> fallback_vad_strategies = {
        kRealtimeVoiceVadServerAuthoritative};
    const std::vector<std::string>& vad_strategy_list = descriptor.vad_strategies.empty()
                                                              ? fallback_vad_strategies
                                                              : descriptor.vad_strategies;
    const std::string& preferred_vad_strategy =
        IsRealtimeVoiceVadStrategy(descriptor.preferred_vad_strategy) &&
                std::find(vad_strategy_list.begin(), vad_strategy_list.end(),
                          descriptor.preferred_vad_strategy) != vad_strategy_list.end()
            ? descriptor.preferred_vad_strategy
            : vad_strategy_list.front();
    cJSON* vad_strategies = cJSON_CreateArray();
    for (const std::string& strategy : vad_strategy_list) {
        cJSON_AddItemToArray(vad_strategies, cJSON_CreateString(strategy.c_str()));
    }
    cJSON_AddItemToObject(root, "vadStrategies", vad_strategies);
    cJSON_AddStringToObject(root, "preferredVadStrategy",
                            preferred_vad_strategy.c_str());
    cJSON* features = cJSON_CreateObject();
    // 设备控制统一经 MQTT shadow 由 Rodak 下发；固件不提供 MCP 工具，显式宣告不支持。
    cJSON_AddBoolToObject(features, "mcp", false);
    // canonical gateway 会把该能力转发给现有 runtime adapter；统一使用
    // device_vad_epoch，避免设备 VAD 被静默降级为纯服务端 VAD。
    cJSON_AddNumberToObject(features, "device_vad_epoch",
                            supports_device_vad_epoch ? 1 : 0);
    if (announce_seq != 0) {
        // 服务端发起播报：只放音，不开麦；序号对应 MQTT voice.announce 命令里的 announceSeq。
        cJSON_AddBoolToObject(features, "announce", true);
        cJSON_AddNumberToObject(features, "announceSeq", announce_seq);
    } else {
        // 契约 §6.1：请服务端在决定回答时发 turn.accepted，并上报步骤 turn.progress 供 Home 页显示。
        // 不认识这些字段的旧服务端照常忽略。播报会话没有用户轮次，不宣告。
        cJSON_AddNumberToObject(features, "turn_accepted", 1);
        cJSON_AddNumberToObject(features, "turn_progress", 1);
    }
    if (request_caption) {
        // 契约 §6.2：只在描述符 features 含 output_caption 时请求，旧服务端不会收到这个字段。
        cJSON_AddNumberToObject(features, "output_caption", 1);
    }
    cJSON_AddItemToObject(root, "features", features);
    AddAudio(root, "uplink", descriptor.uplink_sample_rate_hz, descriptor.uplink_channels,
             descriptor.uplink_frame_duration_ms);
    AddAudio(root, "downlink", descriptor.downlink_sample_rate_hz, descriptor.downlink_channels,
             descriptor.downlink_frame_duration_ms);
    std::string message = JsonToString(root);
    cJSON_Delete(root);
    return message;
}

std::string BuildRealtimeVoiceInputMessage(const char* event,
                                           const std::string& session_id,
                                           const std::string& mode) {
    if (event == nullptr || session_id.empty() ||
        (std::strcmp(event, kRealtimeVoiceEventInputStart) != 0 &&
         std::strcmp(event, kRealtimeVoiceEventInputStop) != 0) ||
        (!mode.empty() && mode != "auto-stop" && mode != "manual-stop" &&
         mode != "realtime")) {
        return {};
    }
    cJSON* root = cJSON_CreateObject();
    AddEnvelope(root, event != nullptr ? event : "", session_id);
    if (!mode.empty()) {
        cJSON_AddStringToObject(root, "mode", mode.c_str());
    }
    std::string message = JsonToString(root);
    cJSON_Delete(root);
    return message;
}

std::string BuildRealtimeVoiceWakeMessage(const std::string& session_id,
                                          const std::string& wake_word) {
    if (session_id.empty() || wake_word.empty()) {
        return {};
    }
    cJSON* root = cJSON_CreateObject();
    AddEnvelope(root, kRealtimeVoiceEventWakeDetected, session_id);
    cJSON_AddStringToObject(root, "text", wake_word.c_str());
    std::string message = JsonToString(root);
    cJSON_Delete(root);
    return message;
}

std::string BuildRealtimeVoicePlaybackAbortMessage(const std::string& session_id,
                                                   VoiceAbortReason reason,
                                                   uint32_t playback_epoch) {
    if (session_id.empty()) {
        return {};
    }
    const char* wire_reason = nullptr;
    switch (reason) {
        case VoiceAbortReason::kNone:
            wire_reason = "user";
            break;
        case VoiceAbortReason::kWakeWordDetected:
            wire_reason = "wake-word";
            break;
        case VoiceAbortReason::kVadDetected:
            // Rodak uses this reason to preserve the active capture during barge-in.
            wire_reason = "vad_detected";
            break;
        default:
            return {};
    }
    cJSON* root = cJSON_CreateObject();
    AddEnvelope(root, kRealtimeVoiceEventPlaybackAbort, session_id);
    cJSON_AddStringToObject(root, "reason", wire_reason);
    if (playback_epoch != 0) {
        cJSON_AddNumberToObject(root, "playbackEpoch", playback_epoch);
    }
    std::string message = JsonToString(root);
    cJSON_Delete(root);
    return message;
}

std::string BuildRealtimeVoiceVadMessage(const std::string& session_id,
                                         const char* state,
                                         const char* source,
                                         uint32_t sequence,
                                         uint32_t trigger_ms,
                                         uint32_t playback_epoch) {
    if (session_id.empty() || state == nullptr || source == nullptr || state[0] == '\0' ||
        source[0] == '\0' ||
        (std::strcmp(state, "start") != 0 && std::strcmp(state, "end") != 0) ||
        sequence == 0) {
        return {};
    }
    cJSON* root = cJSON_CreateObject();
    AddEnvelope(root, kRealtimeVoiceEventVad, session_id);
    cJSON_AddStringToObject(root, "state", state != nullptr ? state : "");
    cJSON_AddStringToObject(root, "source", source != nullptr ? source : "device");
    cJSON_AddNumberToObject(root, "sequence", sequence);
    cJSON_AddNumberToObject(root, "triggerMs", trigger_ms);
    if (playback_epoch != 0) {
        cJSON_AddNumberToObject(root, "playbackEpoch", playback_epoch);
    }
    std::string message = JsonToString(root);
    cJSON_Delete(root);
    return message;
}

std::string BuildRealtimeVoiceMcpMessage(const std::string& session_id,
                                          const std::string& payload) {
    cJSON* payload_json = cJSON_Parse(payload.c_str());
    if (!cJSON_IsObject(payload_json)) {
        cJSON_Delete(payload_json);
        return {};
    }

    cJSON* root = cJSON_CreateObject();
    AddEnvelope(root, kRealtimeVoiceEventMcp, session_id);
    cJSON_AddItemToObject(root, "payload", payload_json);
    std::string message = JsonToString(root);
    cJSON_Delete(root);
    return message;
}

}  // namespace rodakos
