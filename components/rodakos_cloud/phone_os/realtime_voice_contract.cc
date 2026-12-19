#include "phone_os/realtime_voice_contract.h"

#include <cJSON.h>

#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace rodakos {

bool IsBoundedRealtimeVoiceControlJson(const std::string& text, size_t max_depth) {
    if (text.find('\0') != std::string::npos) return false;
    size_t depth = 0;
    bool quoted = false;
    for (size_t index = 0; index < text.size(); ++index) {
        const char ch = text[index];
        if (quoted) {
            if (ch == '\\') {
                if (++index >= text.size()) return false;
                if (text[index] == 'u' && text.compare(index + 1, 4, "0000") == 0) return false;
            } else if (ch == '"') quoted = false;
            else if (static_cast<unsigned char>(ch) < 0x20) return false;
        } else if (ch == '"') quoted = true;
        else if (ch == '{' || ch == '[') { if (++depth > max_depth) return false; }
        else if (ch == '}' || ch == ']') {
            if (depth == 0) return false;
            --depth;
        }
    }
    return !quoted && depth == 0;
}

namespace {

const cJSON* ObjectItem(const cJSON* object, const char* name) {
    return object != nullptr && cJSON_IsObject(object)
               ? cJSON_GetObjectItemCaseSensitive(object, name)
               : nullptr;
}

bool ReadRequiredString(const cJSON* object, const char* name, std::string& output) {
    const cJSON* value = ObjectItem(object, name);
    if (!cJSON_IsString(value) || value->valuestring == nullptr || value->valuestring[0] == '\0') {
        return false;
    }
    output = value->valuestring;
    return true;
}

bool ReadInteger(const cJSON* object, const char* name, int& output, bool required) {
    const cJSON* value = ObjectItem(object, name);
    if (value == nullptr) {
        return !required;
    }
    if (!cJSON_IsNumber(value) || !std::isfinite(value->valuedouble) ||
        value->valuedouble != std::floor(value->valuedouble) ||
        value->valuedouble < static_cast<double>(INT_MIN) ||
        value->valuedouble > static_cast<double>(INT_MAX)) {
        return false;
    }
    output = static_cast<int>(value->valuedouble);
    return true;
}

bool ReadSize(const cJSON* object, const char* name, size_t& output, bool required) {
    const cJSON* value = ObjectItem(object, name);
    if (value == nullptr) {
        return !required;
    }
    if (!cJSON_IsNumber(value) || !std::isfinite(value->valuedouble) ||
        value->valuedouble != std::floor(value->valuedouble) || value->valuedouble < 1 ||
        value->valuedouble > static_cast<double>(std::numeric_limits<size_t>::max())) {
        return false;
    }
    output = static_cast<size_t>(value->valuedouble);
    return true;
}

std::string LowerAscii(std::string value) {
    for (char& character : value) {
        character = static_cast<char>(
            std::tolower(static_cast<unsigned char>(character)));
    }
    return value;
}

std::string NormalizeFieldName(const std::string& value) {
    std::string normalized;
    normalized.reserve(value.size());
    for (const char character : LowerAscii(value)) {
        if (character != '_' && character != '-' && character != '.') {
            normalized.push_back(character);
        }
    }
    return normalized;
}

bool IsLegacyFieldName(const char* value) {
    if (value == nullptr) {
        return false;
    }
    const std::string lower = LowerAscii(value);
    const std::string normalized = NormalizeFieldName(value);
    return normalized.find("xiaozhi") != std::string::npos ||
           lower == "websocket" || lower == "websocketurl" ||
           lower == "websocket_url" || lower == "wsurl" ||
           lower == "hello" || lower == "listen" ||
           lower == "listen:start" || lower == "listen:stop" ||
           lower == "listen:detect" || lower == "tts" ||
           lower == "goodbye" || lower == "type" ||
           lower == "session_id" || lower == "audio_params" ||
           lower == "auth_mode" || lower == "protocol_version" ||
           lower == "sample_rate" || lower == "frame_duration" ||
           normalized == "sessionid" || normalized == "audioparams" ||
           normalized == "listenstart" || normalized == "listenstop" ||
           normalized == "listendetect";
}

bool IsLegacyMarker(const std::string& value) {
    const std::string lower = LowerAscii(value);
    return lower.find("xiaozhi") != std::string::npos ||
           lower.find("/xiaozhi") != std::string::npos ||
           lower.find("websocket") != std::string::npos ||
           lower == "hello" || lower == "listen" ||
           lower.rfind("listen:", 0) == 0 || lower == "tts" ||
           lower.rfind("tts:", 0) == 0 || lower == "goodbye";
}

bool ContainsLegacyFields(const cJSON* value) {
    if (value == nullptr) {
        return false;
    }
    if (cJSON_IsArray(value)) {
        cJSON* child = nullptr;
        cJSON_ArrayForEach(child, value) {
            if (ContainsLegacyFields(child)) {
                return true;
            }
        }
        return false;
    }
    if (!cJSON_IsObject(value)) {
        return false;
    }
    cJSON* child = nullptr;
    cJSON_ArrayForEach(child, value) {
        if (IsLegacyFieldName(child->string) || ContainsLegacyFields(child)) {
            return true;
        }
    }
    return false;
}

bool IsValidEndpoint(const std::string& endpoint) {
    const bool secure = endpoint.rfind("wss://", 0) == 0;
    const size_t scheme_length = secure ? 6 : 5;
    if (!secure && endpoint.rfind("ws://", 0) != 0) {
        return false;
    }
    if (endpoint.size() <= scheme_length) {
        return false;
    }
    for (const unsigned char character : endpoint) {
        if (character <= 0x20 || character == '\\' || character == '@' ||
            character == '?' || character == '#') {
            return false;
        }
    }

    const size_t path_start = endpoint.find('/', scheme_length);
    if (path_start == std::string::npos || path_start == scheme_length) {
        return false;
    }
    const std::string authority = endpoint.substr(scheme_length, path_start - scheme_length);
    if (authority.empty()) {
        return false;
    }

    const auto valid_port = [](const std::string& port) {
        if (port.empty() || port.size() > 5 ||
            !std::all_of(port.begin(), port.end(), [](char character) {
                return character >= '0' && character <= '9';
            })) {
            return false;
        }
        int value = 0;
        for (const char character : port) {
            value = value * 10 + (character - '0');
        }
        return value >= 1 && value <= 65535;
    };

    if (authority.front() == '[') {
        const size_t closing = authority.find(']');
        if (closing <= 1 || closing == std::string::npos) {
            return false;
        }
        const std::string literal = authority.substr(1, closing - 1);
        if (literal.find(':') == std::string::npos ||
            !std::all_of(literal.begin(), literal.end(), [](char character) {
                return std::isxdigit(static_cast<unsigned char>(character)) != 0 ||
                       character == ':' || character == '.';
            })) {
            return false;
        }
        if (closing + 1 < authority.size() &&
            (authority[closing + 1] != ':' ||
             !valid_port(authority.substr(closing + 2)))) {
            return false;
        }
    } else {
        if (authority.find(':') != authority.rfind(':')) {
            return false;
        }
        const size_t colon = authority.find(':');
        if (colon == 0) {
            return false;
        }
        const std::string host = authority.substr(0, colon);
        if (host.empty() ||
            !std::all_of(host.begin(), host.end(), [](char character) {
                return std::isalnum(static_cast<unsigned char>(character)) != 0 ||
                       character == '.' || character == '-';
            })) {
            return false;
        }
        if (colon != std::string::npos && !valid_port(authority.substr(colon + 1))) {
            return false;
        }
    }

    const std::string lower = LowerAscii(endpoint);
    return lower.find("/xiaozhi") == std::string::npos &&
           lower.find("websocket") == std::string::npos;
}

bool ValidateStringArray(const cJSON* object, const char* name, bool required,
                         const char* const* allowed, size_t allowed_count,
                         std::vector<std::string>* output, bool reject_legacy_markers) {
    const cJSON* value = ObjectItem(object, name);
    if (value == nullptr) {
        return !required;
    }
    if (!cJSON_IsArray(value)) {
        return false;
    }
    if (cJSON_GetArraySize(value) > 32) {
        return false;
    }
    if (required && allowed != nullptr && cJSON_GetArraySize(value) == 0) {
        return false;
    }
    if (output != nullptr) {
        output->clear();
    }
    cJSON* child = nullptr;
    cJSON_ArrayForEach(child, value) {
        if (!cJSON_IsString(child) || child->valuestring == nullptr ||
            child->valuestring[0] == '\0' || std::strlen(child->valuestring) > 96 ||
            (reject_legacy_markers && IsLegacyMarker(child->valuestring))) {
            return false;
        }
        const std::string item = child->valuestring;
        if (allowed != nullptr &&
            std::find_if(allowed, allowed + allowed_count,
                         [&item](const char* candidate) { return item == candidate; }) ==
                allowed + allowed_count) {
            return false;
        }
        if (output != nullptr &&
            std::find(output->begin(), output->end(), item) != output->end()) {
            return false;
        }
        if (output != nullptr) {
            output->push_back(item);
        }
    }
    return true;
}

bool IsValidAudio(int sample_rate, int channels, int frame_duration_ms) {
    return (sample_rate == 8000 || sample_rate == 12000 || sample_rate == 16000 ||
            sample_rate == 24000 || sample_rate == 48000) &&
           channels == 1 &&
           IsSupportedRealtimeVoiceFrameDuration(frame_duration_ms);
}

bool IsKnownVadStrategy(const std::string& value) {
    return value == kRealtimeVoiceVadDeviceAuthoritative ||
           value == kRealtimeVoiceVadServerAuthoritative ||
           value == kRealtimeVoiceVadHybridFallback;
}

}  // namespace

bool ParseRealtimeVoiceDescriptor(const cJSON* value,
                                  RealtimeVoiceDescriptor& descriptor,
                                  std::string& error) {
    if (!cJSON_IsObject(value)) {
        error = "realtimeVoice descriptor must be an object";
        return false;
    }

    if (ContainsLegacyFields(value)) {
        error = "legacy realtime voice fields are not accepted";
        return false;
    }

    RealtimeVoiceDescriptor parsed;
    std::string schema;
    std::string protocol;
    std::string transport;
    if (!ReadRequiredString(value, "schema", schema) ||
        !ReadRequiredString(value, "protocol", protocol) ||
        !ReadRequiredString(value, "transport", transport) ||
        !ReadRequiredString(value, "endpoint", parsed.endpoint) ||
        !ReadRequiredString(value, "authMode", parsed.auth_mode) ||
        !ReadInteger(value, "protocolVersion", parsed.protocol_version, true)) {
        error = "incomplete realtime voice descriptor";
        return false;
    }

    if (schema != kRodakRealtimeVoiceSchema ||
        protocol != kRodakRealtimeVoiceProtocol ||
        parsed.protocol_version != kRodakRealtimeVoiceProtocolVersion ||
        transport != kRealtimeVoiceTransportWebSocket ||
        parsed.auth_mode != kRealtimeVoiceAuthModeDeviceToken ||
        !IsValidEndpoint(parsed.endpoint)) {
        error = "unsupported realtime voice descriptor";
        return false;
    }

    const cJSON* uplink = ObjectItem(value, "uplink");
    const cJSON* downlink = ObjectItem(value, "downlink");
    std::string uplink_codec;
    std::string downlink_codec;
    if (!ReadRequiredString(uplink, "codec", uplink_codec) ||
        !ReadRequiredString(downlink, "codec", downlink_codec) ||
        !ReadInteger(uplink, "sampleRateHz", parsed.uplink_sample_rate_hz, true) ||
        !ReadInteger(uplink, "channels", parsed.uplink_channels, true) ||
        !ReadInteger(uplink, "frameDurationMs", parsed.uplink_frame_duration_ms, true) ||
        !ReadInteger(downlink, "sampleRateHz", parsed.downlink_sample_rate_hz, true) ||
        !ReadInteger(downlink, "channels", parsed.downlink_channels, true) ||
        !ReadInteger(downlink, "frameDurationMs", parsed.downlink_frame_duration_ms, true)) {
        error = "invalid realtime voice audio descriptor";
        return false;
    }
    if (uplink_codec != "opus" || downlink_codec != "opus" ||
        !IsValidAudio(parsed.uplink_sample_rate_hz, parsed.uplink_channels,
                      parsed.uplink_frame_duration_ms) ||
        !IsValidAudio(parsed.downlink_sample_rate_hz, parsed.downlink_channels,
                      parsed.downlink_frame_duration_ms)) {
        error = "invalid realtime voice audio descriptor";
        return false;
    }
    if (parsed.uplink_sample_rate_hz != 16000 ||
        parsed.uplink_frame_duration_ms != 60) {
        error = "unsupported realtime voice uplink format";
        return false;
    }

    const cJSON* limits = ObjectItem(value, "limits");
    if (!ReadSize(limits, "maxAudioFrameBytes", parsed.max_audio_frame_bytes, true) ||
        !ReadSize(limits, "maxControlBytes", parsed.max_control_bytes, true)) {
        error = "invalid realtime voice limits";
        return false;
    }
    if (parsed.max_audio_frame_bytes > 64 * 1024 ||
        parsed.max_control_bytes > 256 * 1024) {
        error = "realtime voice limits are too large";
        return false;
    }

    static constexpr const char* kCapabilities[] = {
        "session", "audio-input", "audio-output", "speech-boundaries",
        "interrupt", "assistant-events", "mcp"};
    static constexpr const char* kEvents[] = {
        kRealtimeVoiceEventSessionOpen, kRealtimeVoiceEventSessionReady,
        kRealtimeVoiceEventInputStart, kRealtimeVoiceEventInputStop,
        kRealtimeVoiceEventWakeDetected, kRealtimeVoiceEventPlaybackAbort,
        kRealtimeVoiceEventVad, kRealtimeVoiceEventOutputStart,
        kRealtimeVoiceEventOutputStop, kRealtimeVoiceEventSessionEnd,
        kRealtimeVoiceEventMcp, kRealtimeVoiceEventError};
    if (!ValidateStringArray(value, "features", true, nullptr, 0,
                             &parsed.features, true) ||
        !ValidateStringArray(value, "capabilities", true, kCapabilities,
                             sizeof(kCapabilities) / sizeof(kCapabilities[0]),
                             nullptr, true) ||
        !ValidateStringArray(value, "events", true, kEvents,
                             sizeof(kEvents) / sizeof(kEvents[0]), nullptr, true)) {
        error = "invalid realtime voice capability descriptor";
        return false;
    }

    const cJSON* vad_strategies = ObjectItem(value, "vadStrategies");
    if (vad_strategies == nullptr) {
        // Descriptors issued before VAD negotiation are safe only when the
        // server remains authoritative. Device VAD must never be inferred.
        parsed.vad_strategies = {kRealtimeVoiceVadServerAuthoritative};
        parsed.preferred_vad_strategy = kRealtimeVoiceVadServerAuthoritative;
    } else {
        static constexpr const char* kVadStrategies[] = {
            kRealtimeVoiceVadDeviceAuthoritative,
            kRealtimeVoiceVadServerAuthoritative,
            kRealtimeVoiceVadHybridFallback};
        if (!ValidateStringArray(value, "vadStrategies", true, kVadStrategies,
                                 sizeof(kVadStrategies) / sizeof(kVadStrategies[0]),
                                 &parsed.vad_strategies, false)) {
            error = "invalid realtime voice VAD strategies";
            return false;
        }
        const cJSON* preferred = ObjectItem(value, "preferredVadStrategy");
        if (preferred == nullptr) {
            parsed.preferred_vad_strategy = parsed.vad_strategies.front();
        } else if (!cJSON_IsString(preferred) || preferred->valuestring == nullptr ||
                   !IsKnownVadStrategy(preferred->valuestring) ||
                   std::find(parsed.vad_strategies.begin(), parsed.vad_strategies.end(),
                             preferred->valuestring) == parsed.vad_strategies.end()) {
            error = "invalid preferred realtime voice VAD strategy";
            return false;
        } else {
            parsed.preferred_vad_strategy = preferred->valuestring;
        }
    }

    descriptor = parsed;
    return true;
}

bool IsRealtimeVoiceVadStrategy(const std::string& value) {
    return IsKnownVadStrategy(value);
}

bool IsSupportedRealtimeVoiceFrameDuration(int frame_duration_ms) {
    return frame_duration_ms == 5 || frame_duration_ms == 10 || frame_duration_ms == 20 ||
           frame_duration_ms == 40 || frame_duration_ms == 60;
}

bool RealtimeVoiceDescriptorOffersCaption(const std::vector<std::string>& features) {
    return std::find(features.begin(), features.end(), kRealtimeVoiceFeatureOutputCaption) !=
           features.end();
}

}  // namespace rodakos
