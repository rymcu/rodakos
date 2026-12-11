#pragma once

// Pure value state and wire helpers of RodakRealtimeVoiceTransport. Nothing here locks or has
// static storage, and the cleanup state and sequencer never allocate; the transport guards every
// instance with its leaf mutex_.

#include "phone_os/device_cloud_config.h"
#include "phone_os/realtime_voice_contract.h"

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <esp_websocket_client.h>

#include <cJSON.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace rodakos {

// Detached-client cleanup progress. A channel may reopen only once every field is clear.
struct RealtimeVoiceCleanupState {
    bool closing = false;
    bool in_progress = false;
    bool inline_required = false;
    bool task_finished = false;
    TaskHandle_t task = nullptr;
    esp_websocket_client_handle_t client = nullptr;

    bool Pending() const {
        return closing || in_progress || inline_required || task_finished ||
               task != nullptr || client != nullptr;
    }
    void Reset() { *this = {}; }
};

// Uplink RAV1 sequence numbers. Zero is reserved by the canonical envelope, so the sequencer
// refuses to wrap instead of emitting a frame the peer must reject.
class RealtimeVoiceOutboundSequencer {
public:
    bool exhausted() const { return last_ == UINT32_MAX; }
    uint32_t last() const { return last_; }
    // Zero when exhausted.
    uint32_t Next() { return exhausted() ? 0 : ++last_; }
    void Reset() { last_ = 0; }

private:
    uint32_t last_ = 0;
};

// Writes the 12-byte RAV1 header: magic, big-endian sequence, big-endian payload size.
inline void EncodeRealtimeVoiceAudioHeader(uint8_t* header, uint32_t sequence,
                                           uint32_t payload_size) {
    std::memcpy(header, kRealtimeVoiceAudioMagic, 4);
    for (int i = 0; i < 4; ++i) {
        const int shift = 24 - 8 * i;
        header[4 + i] = static_cast<uint8_t>(sequence >> shift);
        header[8 + i] = static_cast<uint8_t>(payload_size >> shift);
    }
}

enum class RealtimeVoiceEpochParse {
    kOk,          // Absent (epoch zero) or an integer in [1, UINT32_MAX].
    kInvalid,     // Not a number, or out of range.
    kNotInteger,  // In range but fractional.
};

inline RealtimeVoiceEpochParse ParseRealtimeVoicePlaybackEpoch(const cJSON* value,
                                                               uint32_t& epoch) {
    epoch = 0;
    if (value == nullptr) {
        return RealtimeVoiceEpochParse::kOk;
    }
    if (!cJSON_IsNumber(value) || !(value->valuedouble >= 1 && value->valuedouble <= UINT32_MAX)) {
        return RealtimeVoiceEpochParse::kInvalid;
    }
    epoch = static_cast<uint32_t>(value->valuedouble);
    if (value->valuedouble != static_cast<double>(epoch)) {
        epoch = 0;
        return RealtimeVoiceEpochParse::kNotInteger;
    }
    return RealtimeVoiceEpochParse::kOk;
}

// A token that already names its scheme ("Bearer x", "Token x") is sent unchanged.
inline std::string RealtimeVoiceAuthorizationHeader(const std::string& access_token) {
    if (access_token.empty()) {
        return {};
    }
    return access_token.find(' ') == std::string::npos ? "Bearer " + access_token : access_token;
}

inline std::string FormatRealtimeVoiceHeaders(const std::string& authorization,
                                              const std::string& protocol_version,
                                              const std::string& device_id,
                                              const std::string& client_id) {
    std::string headers;
    if (!authorization.empty()) {
        headers += "Authorization: " + authorization + "\r\n";
    }
    headers += "Protocol-Version: " + protocol_version + "\r\n";
    headers += "Device-Id: " + device_id + "\r\n";
    headers += "Client-Id: " + client_id + "\r\n";
    return headers;
}

inline RealtimeVoiceDescriptor BuildRealtimeVoiceDescriptorFromConfig(
    const DeviceCloudConfig& config) {
    RealtimeVoiceDescriptor descriptor;
    descriptor.endpoint = config.realtime_voice_url;
    descriptor.protocol_version = config.realtime_voice_protocol_version;
    descriptor.downlink_sample_rate_hz = config.realtime_voice_downlink_sample_rate_hz;
    descriptor.downlink_frame_duration_ms = config.realtime_voice_downlink_frame_duration_ms;
    descriptor.max_audio_frame_bytes = config.realtime_voice_max_audio_frame_bytes;
    descriptor.max_control_bytes = config.realtime_voice_max_control_bytes;
    descriptor.vad_strategies = config.realtime_voice_vad_strategies;
    if (descriptor.vad_strategies.empty()) {
        descriptor.vad_strategies = {kRealtimeVoiceVadServerAuthoritative};
    }
    descriptor.preferred_vad_strategy = config.realtime_voice_preferred_vad_strategy;
    if (!IsRealtimeVoiceVadStrategy(descriptor.preferred_vad_strategy) ||
        std::find(descriptor.vad_strategies.begin(), descriptor.vad_strategies.end(),
                  descriptor.preferred_vad_strategy) == descriptor.vad_strategies.end()) {
        descriptor.preferred_vad_strategy = kRealtimeVoiceVadServerAuthoritative;
    }
    return descriptor;
}

struct RealtimeVoiceSessionReady {
    std::string session_id;
    std::string vad_strategy;
    int sample_rate_hz = 0;
    int frame_duration_ms = 0;
};

inline bool IsRealtimeVoiceDownlinkSampleRate(int sample_rate_hz) {
    return sample_rate_hz == 8000 || sample_rate_hz == 12000 || sample_rate_hz == 16000 ||
           sample_rate_hz == 24000 || sample_rate_hz == 48000;
}

// Validates a session.ready for |generation|. An empty |allowed_vad_strategies| accepts any
// canonical strategy. On failure |error| names the rejection; every failure is a protocol error.
inline bool ParseRealtimeVoiceSessionReady(const std::string& payload, uint32_t generation,
                                           const std::vector<std::string>& allowed_vad_strategies,
                                           RealtimeVoiceSessionReady& ready,
                                           const char*& error) {
    error = nullptr;
    cJSON* root = cJSON_Parse(payload.c_str());
    if (root == nullptr) {
        error = "Invalid realtime voice session.ready event";
        return false;
    }
    const cJSON* event = cJSON_GetObjectItemCaseSensitive(root, "event");
    const cJSON* protocol = cJSON_GetObjectItemCaseSensitive(root, "protocol");
    const cJSON* protocol_version = cJSON_GetObjectItemCaseSensitive(root, "protocolVersion");
    const cJSON* generation_value = cJSON_GetObjectItemCaseSensitive(root, "generation");
    const cJSON* transport = cJSON_GetObjectItemCaseSensitive(root, "transport");
    const cJSON* vad_strategy = cJSON_GetObjectItemCaseSensitive(root, "vadStrategy");
    if (!cJSON_IsString(event) ||
        std::strcmp(event->valuestring, kRealtimeVoiceEventSessionReady) != 0 ||
        !cJSON_IsString(protocol) ||
        std::strcmp(protocol->valuestring, kRodakRealtimeVoiceProtocol) != 0 ||
        !cJSON_IsNumber(protocol_version) ||
        protocol_version->valuedouble != kRodakRealtimeVoiceProtocolVersion ||
        !cJSON_IsNumber(generation_value) || generation == 0 ||
        generation_value->valuedouble != static_cast<double>(generation) ||
        !cJSON_IsString(transport) ||
        std::strcmp(transport->valuestring, kRealtimeVoiceTransportWebSocket) != 0) {
        cJSON_Delete(root);
        error = "Unsupported realtime voice session.ready event";
        return false;
    }
    if (vad_strategy != nullptr &&
        (!cJSON_IsString(vad_strategy) || vad_strategy->valuestring == nullptr ||
         !IsRealtimeVoiceVadStrategy(vad_strategy->valuestring))) {
        cJSON_Delete(root);
        error = "Invalid realtime voice VAD strategy";
        return false;
    }

    const cJSON* session_id = cJSON_GetObjectItem(root, "sessionId");
    const cJSON* downlink = cJSON_GetObjectItem(root, "downlink");
    const bool downlink_object = cJSON_IsObject(downlink);
    const cJSON* format = downlink_object ? cJSON_GetObjectItem(downlink, "codec") : nullptr;
    const cJSON* channels = downlink_object ? cJSON_GetObjectItem(downlink, "channels") : nullptr;
    const cJSON* sample_rate =
        downlink_object ? cJSON_GetObjectItem(downlink, "sampleRateHz") : nullptr;
    const cJSON* frame_duration =
        downlink_object ? cJSON_GetObjectItem(downlink, "frameDurationMs") : nullptr;
    const bool valid_session = cJSON_IsString(session_id) && session_id->valuestring != nullptr &&
                               session_id->valuestring[0] != '\0';
    const bool valid_format = cJSON_IsString(format) && std::strcmp(format->valuestring, "opus") == 0;
    const bool valid_channels = cJSON_IsNumber(channels) && channels->valuedouble == 1;
    const int sample_rate_hz =
        cJSON_IsNumber(sample_rate) &&
                sample_rate->valuedouble == static_cast<double>(sample_rate->valueint)
            ? sample_rate->valueint
            : 0;
    const int frame_duration_ms =
        cJSON_IsNumber(frame_duration) &&
                frame_duration->valuedouble == static_cast<double>(frame_duration->valueint)
            ? frame_duration->valueint
            : 0;
    if (!valid_session || !valid_format || !valid_channels ||
        !IsRealtimeVoiceDownlinkSampleRate(sample_rate_hz) ||
        !IsSupportedRealtimeVoiceFrameDuration(frame_duration_ms)) {
        cJSON_Delete(root);
        error = "Invalid realtime voice session.ready parameters";
        return false;
    }

    std::string negotiated_vad_strategy =
        vad_strategy != nullptr ? vad_strategy->valuestring : kRealtimeVoiceVadServerAuthoritative;
    if (!allowed_vad_strategies.empty() &&
        std::find(allowed_vad_strategies.begin(), allowed_vad_strategies.end(),
                  negotiated_vad_strategy) == allowed_vad_strategies.end()) {
        cJSON_Delete(root);
        error = "Server selected an unsupported realtime voice VAD strategy";
        return false;
    }
    ready.session_id = session_id->valuestring;
    ready.vad_strategy = std::move(negotiated_vad_strategy);
    ready.sample_rate_hz = sample_rate_hz;
    ready.frame_duration_ms = frame_duration_ms;
    cJSON_Delete(root);
    return true;
}

}  // namespace rodakos
