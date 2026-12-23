#include "phone_os/realtime_voice_contract.h"
#include "phone_os/voice_assistant_transport.h"

#include <cJSON.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string>
#include <utility>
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

bool ReadPositiveUint32(const cJSON* envelope, const char* name, uint32_t& output) {
    const cJSON* value = cJSON_GetObjectItemCaseSensitive(envelope, name);
    if (!cJSON_IsNumber(value) || !(value->valuedouble >= 1 && value->valuedouble <= UINT32_MAX)) {
        return false;
    }
    const uint32_t parsed = static_cast<uint32_t>(value->valuedouble);
    if (value->valuedouble != static_cast<double>(parsed)) {
        return false;
    }
    output = parsed;
    return true;
}

// cJSON passes raw string bytes through, so the label is checked here: no overlong forms,
// surrogates or values above U+10FFFF.
bool DecodeUtf8(const std::string& text, size_t& index, uint32_t& code_point) {
    const auto byte = [&](size_t at) { return static_cast<uint8_t>(text[at]); };
    const uint8_t lead = byte(index);
    size_t length = 0;
    uint32_t min = 0;
    if (lead < 0x80) {
        code_point = lead;
        ++index;
        return true;
    } else if ((lead & 0xE0) == 0xC0) {
        length = 2;
        code_point = lead & 0x1F;
        min = 0x80;
    } else if ((lead & 0xF0) == 0xE0) {
        length = 3;
        code_point = lead & 0x0F;
        min = 0x800;
    } else if ((lead & 0xF8) == 0xF0) {
        length = 4;
        code_point = lead & 0x07;
        min = 0x10000;
    } else {
        return false;
    }
    if (index + length > text.size()) return false;
    for (size_t offset = 1; offset < length; ++offset) {
        const uint8_t next = byte(index + offset);
        if ((next & 0xC0) != 0x80) return false;
        code_point = (code_point << 6) | (next & 0x3F);
    }
    if (code_point < min || code_point > 0x10FFFF ||
        (code_point >= 0xD800 && code_point <= 0xDFFF)) {
        return false;
    }
    index += length;
    return true;
}

// The whitespace of JavaScript String.prototype.trim(), which the contract checker applies.
bool IsJsWhitespace(uint32_t code_point) {
    switch (code_point) {
        case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x20:
        case 0xA0: case 0x1680: case 0x2028: case 0x2029: case 0x202F: case 0x205F:
        case 0x3000: case 0xFEFF:
            return true;
        default:
            return code_point >= 0x2000 && code_point <= 0x200A;
    }
}

// Decodes a display string, trims JavaScript whitespace and turns control characters into spaces
// so the text stays on the lines it was laid out for. max_bytes 0 means no byte limit.
bool ParseDisplayText(const std::string& raw, size_t max_code_points, size_t max_bytes,
                      std::string& label) {
    if (max_bytes != 0 && raw.size() > max_bytes) return false;
    struct Piece {
        size_t begin;
        size_t end;
        uint32_t code_point;
    };
    std::vector<Piece> pieces;
    for (size_t index = 0; index < raw.size();) {
        const size_t begin = index;
        uint32_t code_point = 0;
        if (!DecodeUtf8(raw, index, code_point)) return false;
        if (pieces.size() == max_code_points) return false;
        pieces.push_back({begin, index, code_point});
    }
    size_t first = 0;
    size_t last = pieces.size();
    while (first < last && IsJsWhitespace(pieces[first].code_point)) ++first;
    while (last > first && IsJsWhitespace(pieces[last - 1].code_point)) --last;
    if (first == last) return false;
    label.clear();
    for (size_t index = first; index < last; ++index) {
        const uint32_t code_point = pieces[index].code_point;
        if (code_point < 0x20 || (code_point >= 0x7F && code_point < 0xA0) ||
            code_point == 0x2028 || code_point == 0x2029) {
            label.push_back(' ');
        } else {
            label.append(raw, pieces[index].begin, pieces[index].end - pieces[index].begin);
        }
    }
    return true;
}

}  // namespace

bool RealtimeVoiceSessionGate::Establish(uint32_t generation,
                                         const std::string& session_id) {
    if (generation == 0 || session_id.empty() || generation_ != 0 ||
        !session_id_.empty()) {
        return false;
    }
    generation_ = generation;
    session_id_ = session_id;
    playback_epoch_ = 0;
    audio_sequence_ = 0;
    accepted_turn_id_ = 0;
    progress_seq_ = 0;
    progress_open_ = false;
    output_active_ = false;
    caption_seq_ = 0;
    caption_last_audio_seq_ = 0;
    return true;
}

void RealtimeVoiceSessionGate::Clear() {
    generation_ = 0;
    session_id_.clear();
    playback_epoch_ = 0;
    audio_sequence_ = 0;
    accepted_turn_id_ = 0;
    progress_seq_ = 0;
    progress_open_ = false;
    output_active_ = false;
    caption_seq_ = 0;
    caption_last_audio_seq_ = 0;
}

bool RealtimeVoiceSessionGate::Matches(uint32_t generation,
                                       const std::string& session_id) const {
    return generation != 0 && generation_ == generation && !session_id_.empty() &&
           session_id_ == session_id;
}

bool RealtimeVoiceSessionGate::AcceptOutputStart(uint32_t generation,
                                                 uint32_t playback_epoch) {
    if (generation == 0 || generation_ != generation) return false;
    if (playback_epoch == 0 && this->playback_epoch_ != 0) return false;
    if (playback_epoch != 0 && playback_epoch <= playback_epoch_) return false;
    if (playback_epoch != 0) playback_epoch_ = playback_epoch;
    output_active_ = true;
    progress_open_ = false;
    caption_seq_ = 0;
    caption_last_audio_seq_ = 0;
    return true;
}

bool RealtimeVoiceSessionGate::AcceptOutputStop(uint32_t generation,
                                                uint32_t playback_epoch) {
    if (generation == 0 || generation_ != generation || !output_active_) return false;
    if (playback_epoch != 0 && playback_epoch != playback_epoch_) return false;
    output_active_ = false;
    return true;
}

bool RealtimeVoiceSessionGate::AcceptAudio(uint32_t generation, uint32_t sequence) {
    if (generation == 0 || generation_ != generation || !output_active_ || sequence == 0 ||
        sequence <= audio_sequence_) {
        return false;
    }
    audio_sequence_ = sequence;
    return true;
}

bool RealtimeVoiceSessionGate::AcceptTurnAccepted(uint32_t generation, uint32_t turn_id) {
    if (generation == 0 || generation_ != generation || turn_id == 0 ||
        turn_id <= accepted_turn_id_) {
        return false;
    }
    accepted_turn_id_ = turn_id;
    progress_seq_ = 0;
    progress_open_ = true;
    return true;
}

bool RealtimeVoiceSessionGate::AcceptTurnProgress(uint32_t generation, uint32_t turn_id,
                                                  uint32_t seq) {
    if (generation == 0 || generation_ != generation || !progress_open_ ||
        turn_id != accepted_turn_id_ || seq == 0 || seq <= progress_seq_) {
        return false;
    }
    progress_seq_ = seq;
    return true;
}

bool RealtimeVoiceSessionGate::AcceptCaption(uint32_t generation,
                                             const RealtimeVoiceCaption& caption) {
    if (generation == 0 || generation_ != generation || !output_active_ ||
        playback_epoch_ == 0 || caption.playback_epoch != playback_epoch_ ||
        caption.caption_seq == 0 || caption.caption_seq <= caption_seq_ ||
        caption.first_audio_seq == 0 || caption.first_audio_seq > caption.last_audio_seq ||
        caption.first_audio_seq <= caption_last_audio_seq_) {
        return false;
    }
    caption_seq_ = caption.caption_seq;
    caption_last_audio_seq_ = caption.last_audio_seq;
    return true;
}

bool IsRealtimeVoiceMcpPayloadObject(const cJSON* envelope) {
    if (envelope == nullptr || !cJSON_IsObject(envelope)) {
        return false;
    }
    return cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(envelope, "payload"));
}

bool ParseRealtimeVoiceMcpInbound(const cJSON* envelope, uint32_t generation,
                                  const RealtimeVoiceSessionGate& session,
                                  VoiceInboundEvent& event, std::string& error) {
    event = {};
    error.clear();
    if (!IsRealtimeVoiceMcpPayloadObject(envelope)) {
        error = "canonical mcp payload must be an object";
        return false;
    }
    for (const cJSON* item = envelope->child; item != nullptr; item = item->next) {
        for (const cJSON* next = item->next; next != nullptr; next = next->next) {
            if (item->string == nullptr || next->string == nullptr ||
                std::strcmp(item->string, next->string) == 0) {
                error = "canonical mcp envelope has duplicate fields";
                return false;
            }
        }
    }
    const cJSON* event_name = cJSON_GetObjectItemCaseSensitive(envelope, "event");
    const cJSON* session_id = cJSON_GetObjectItemCaseSensitive(envelope, "sessionId");
    if (!cJSON_IsString(event_name) || event_name->valuestring == nullptr ||
        std::strcmp(event_name->valuestring, kRealtimeVoiceEventMcp) != 0 ||
        !cJSON_IsString(session_id) || session_id->valuestring == nullptr ||
        !session.Matches(generation, session_id->valuestring)) {
        error = "canonical mcp session or generation does not match";
        return false;
    }
    char* payload = cJSON_PrintUnformatted(
        cJSON_GetObjectItemCaseSensitive(envelope, "payload"));
    if (payload == nullptr) {
        error = "canonical mcp payload serialization failed";
        return false;
    }
    event.type = VoiceInboundEventType::kMcp;
    event.transport_generation = generation;
    event.payload = payload;
    cJSON_free(payload);
    return true;
}

bool ParseRealtimeVoiceTurnAccepted(const cJSON* envelope, uint32_t& turn_id,
                                    std::string& error) {
    turn_id = 0;
    error.clear();
    if (envelope == nullptr || !cJSON_IsObject(envelope)) {
        error = "canonical turn.accepted envelope must be an object";
        return false;
    }
    const cJSON* event = cJSON_GetObjectItemCaseSensitive(envelope, "event");
    if (!cJSON_IsString(event) || event->valuestring == nullptr ||
        std::strcmp(event->valuestring, kRealtimeVoiceEventTurnAccepted) != 0) {
        error = "canonical turn.accepted event is invalid";
        return false;
    }
    std::string session_id;
    if (!ReadRequiredString(envelope, "sessionId", session_id)) {
        error = "canonical turn.accepted sessionId is invalid";
        return false;
    }
    for (const cJSON* item = envelope->child; item != nullptr; item = item->next) {
        if (item->string == nullptr ||
            (std::strcmp(item->string, "event") != 0 &&
             std::strcmp(item->string, "sessionId") != 0 &&
             std::strcmp(item->string, "turnId") != 0)) {
            error = "canonical turn.accepted has an unknown field";
            return false;
        }
    }
    const cJSON* value = cJSON_GetObjectItemCaseSensitive(envelope, "turnId");
    if (!cJSON_IsNumber(value) || !(value->valuedouble >= 1 && value->valuedouble <= UINT32_MAX)) {
        error = "canonical turn.accepted turnId is invalid";
        return false;
    }
    const uint32_t parsed = static_cast<uint32_t>(value->valuedouble);
    if (value->valuedouble != static_cast<double>(parsed)) {
        error = "canonical turn.accepted turnId is invalid";
        return false;
    }
    turn_id = parsed;
    return true;
}

bool ParseRealtimeVoiceTurnProgress(const cJSON* envelope, RealtimeVoiceTurnProgress& progress,
                                    std::string& error) {
    progress = {};
    error.clear();
    if (envelope == nullptr || !cJSON_IsObject(envelope)) {
        error = "canonical turn.progress envelope must be an object";
        return false;
    }
    const cJSON* event = cJSON_GetObjectItemCaseSensitive(envelope, "event");
    if (!cJSON_IsString(event) || event->valuestring == nullptr ||
        std::strcmp(event->valuestring, kRealtimeVoiceEventTurnProgress) != 0) {
        error = "canonical turn.progress event is invalid";
        return false;
    }
    std::string session_id;
    if (!ReadRequiredString(envelope, "sessionId", session_id)) {
        error = "canonical turn.progress sessionId is invalid";
        return false;
    }
    for (const cJSON* item = envelope->child; item != nullptr; item = item->next) {
        if (item->string == nullptr ||
            (std::strcmp(item->string, "event") != 0 &&
             std::strcmp(item->string, "sessionId") != 0 &&
             std::strcmp(item->string, "turnId") != 0 &&
             std::strcmp(item->string, "seq") != 0 &&
             std::strcmp(item->string, "stage") != 0 &&
             std::strcmp(item->string, "label") != 0)) {
            error = "canonical turn.progress has an unknown field";
            return false;
        }
    }
    RealtimeVoiceTurnProgress parsed;
    if (!ReadPositiveUint32(envelope, "turnId", parsed.turn_id)) {
        error = "canonical turn.progress turnId is invalid";
        return false;
    }
    if (!ReadPositiveUint32(envelope, "seq", parsed.seq)) {
        error = "canonical turn.progress seq is invalid";
        return false;
    }
    const cJSON* stage = cJSON_GetObjectItemCaseSensitive(envelope, "stage");
    if (cJSON_IsString(stage) && stage->valuestring != nullptr) {
        if (std::strcmp(stage->valuestring, "thinking") == 0) {
            parsed.stage = VoiceTurnStage::kThinking;
        } else if (std::strcmp(stage->valuestring, "tool") == 0) {
            parsed.stage = VoiceTurnStage::kTool;
        } else if (std::strcmp(stage->valuestring, "composing") == 0) {
            parsed.stage = VoiceTurnStage::kComposing;
        }
    }
    if (parsed.stage == VoiceTurnStage::kNone) {
        error = "canonical turn.progress stage is invalid";
        return false;
    }
    const cJSON* label = cJSON_GetObjectItemCaseSensitive(envelope, "label");
    if (label != nullptr &&
        (!cJSON_IsString(label) || label->valuestring == nullptr ||
         !ParseDisplayText(label->valuestring, kRealtimeVoiceTurnProgressLabelMaxCodePoints, 0,
                           parsed.label))) {
        error = "canonical turn.progress label is invalid";
        return false;
    }
    progress = std::move(parsed);
    return true;
}

bool ParseRealtimeVoiceCaption(const cJSON* envelope, RealtimeVoiceCaption& caption,
                               std::string& error) {
    caption = {};
    error.clear();
    if (envelope == nullptr || !cJSON_IsObject(envelope)) {
        error = "canonical output.caption envelope must be an object";
        return false;
    }
    const cJSON* event = cJSON_GetObjectItemCaseSensitive(envelope, "event");
    if (!cJSON_IsString(event) || event->valuestring == nullptr ||
        std::strcmp(event->valuestring, kRealtimeVoiceEventOutputCaption) != 0) {
        error = "canonical output.caption event is invalid";
        return false;
    }
    std::string session_id;
    if (!ReadRequiredString(envelope, "sessionId", session_id)) {
        error = "canonical output.caption sessionId is invalid";
        return false;
    }
    static constexpr const char* kFields[] = {"event", "sessionId", "playbackEpoch", "captionSeq",
                                              "firstAudioSeq", "lastAudioSeq", "text"};
    for (const cJSON* item = envelope->child; item != nullptr; item = item->next) {
        const bool known = item->string != nullptr &&
            std::any_of(std::begin(kFields), std::end(kFields),
                        [&](const char* name) { return std::strcmp(item->string, name) == 0; });
        if (!known) {
            error = "canonical output.caption has an unknown field";
            return false;
        }
    }
    RealtimeVoiceCaption parsed;
    if (!ReadPositiveUint32(envelope, "playbackEpoch", parsed.playback_epoch) ||
        !ReadPositiveUint32(envelope, "captionSeq", parsed.caption_seq) ||
        !ReadPositiveUint32(envelope, "firstAudioSeq", parsed.first_audio_seq) ||
        !ReadPositiveUint32(envelope, "lastAudioSeq", parsed.last_audio_seq) ||
        parsed.first_audio_seq > parsed.last_audio_seq) {
        error = "canonical output.caption sequence fields are invalid";
        return false;
    }
    const cJSON* text = cJSON_GetObjectItemCaseSensitive(envelope, "text");
    if (!cJSON_IsString(text) || text->valuestring == nullptr ||
        !ParseDisplayText(text->valuestring, kRealtimeVoiceCaptionMaxCodePoints,
                          kRealtimeVoiceCaptionMaxUtf8Bytes, parsed.text)) {
        error = "canonical output.caption text is invalid";
        return false;
    }
    caption = std::move(parsed);
    return true;
}

bool ParseRealtimeVoiceOutputStartCaption(const cJSON* envelope, std::string& text) {
    text.clear();
    const cJSON* value = cJSON_GetObjectItemCaseSensitive(envelope, "text");
    if (!cJSON_IsString(value) || value->valuestring == nullptr) return false;
    return ParseDisplayText(value->valuestring, kRealtimeVoiceCaptionMaxCodePoints,
                            kRealtimeVoiceCaptionMaxUtf8Bytes, text);
}

bool ParseRealtimeVoiceServerError(const cJSON* envelope,
                                   RealtimeVoiceServerError& server_error,
                                   std::string& error) {
    server_error = {};
    error.clear();
    if (envelope == nullptr || !cJSON_IsObject(envelope)) {
        error = "canonical server error envelope must be an object";
        return false;
    }

    const cJSON* event = cJSON_GetObjectItemCaseSensitive(envelope, "event");
    if (!cJSON_IsString(event) || event->valuestring == nullptr ||
        std::strcmp(event->valuestring, kRealtimeVoiceEventError) != 0) {
        error = "canonical server error event is invalid";
        return false;
    }

    RealtimeVoiceServerError parsed;
    const cJSON* retryable = cJSON_GetObjectItemCaseSensitive(envelope, "retryable");
    if (!ReadRequiredString(envelope, "code", parsed.code) ||
        !ReadRequiredString(envelope, "message", parsed.message) ||
        !cJSON_IsBool(retryable)) {
        error = "canonical server error payload is invalid";
        return false;
    }
    parsed.retryable = cJSON_IsTrue(retryable);
    server_error = std::move(parsed);
    return true;
}

bool ValidateRealtimeVoiceServerControlPayload(const cJSON* envelope,
                                               std::string& error) {
    error.clear();
    if (envelope == nullptr || !cJSON_IsObject(envelope)) {
        error = "canonical control envelope must be an object";
        return false;
    }
    const cJSON* event = cJSON_GetObjectItemCaseSensitive(envelope, "event");
    if (!cJSON_IsString(event) || event->valuestring == nullptr) {
        error = "canonical control event is missing";
        return false;
    }
    const std::string event_name = event->valuestring;
    auto optional_string = [&](const char* key) {
        const cJSON* value = cJSON_GetObjectItemCaseSensitive(envelope, key);
        return value == nullptr || (cJSON_IsString(value) && value->valuestring != nullptr &&
                                    value->valuestring[0] != '\0');
    };
    if (event_name == kRealtimeVoiceEventOutputStart && !optional_string("text")) {
        error = "canonical output.start text is invalid";
        return false;
    }
    if ((event_name == kRealtimeVoiceEventOutputStop ||
         event_name == kRealtimeVoiceEventSessionEnd) && !optional_string("reason")) {
        error = "canonical control reason is invalid";
        return false;
    }
    if (event_name == kRealtimeVoiceEventMcp && !IsRealtimeVoiceMcpPayloadObject(envelope)) {
        error = "canonical mcp payload must be an object";
        return false;
    }
    if (event_name == kRealtimeVoiceEventError) {
        RealtimeVoiceServerError server_error;
        if (!ParseRealtimeVoiceServerError(envelope, server_error, error)) {
            return false;
        }
    }
    if (event_name == kRealtimeVoiceEventTurnAccepted) {
        uint32_t turn_id = 0;
        if (!ParseRealtimeVoiceTurnAccepted(envelope, turn_id, error)) {
            return false;
        }
    }
    if (event_name == kRealtimeVoiceEventTurnProgress) {
        RealtimeVoiceTurnProgress progress;
        if (!ParseRealtimeVoiceTurnProgress(envelope, progress, error)) {
            return false;
        }
    }
    if (event_name == kRealtimeVoiceEventOutputCaption) {
        RealtimeVoiceCaption caption;
        if (!ParseRealtimeVoiceCaption(envelope, caption, error)) {
            return false;
        }
    }
    return true;
}

bool ParseRealtimeVoiceAudioFrame(const uint8_t* data,
                                  size_t size,
                                  size_t max_payload_size,
                                  RealtimeVoiceAudioFrame& frame,
                                  std::string& error) {
    frame = {};
    error.clear();
    if (data == nullptr || size < kRealtimeVoiceAudioHeaderBytes) {
        error = "RAV1 frame is shorter than its header";
        return false;
    }
    if (std::memcmp(data, kRealtimeVoiceAudioMagic, 4) != 0) {
        error = "RAV1 frame has an invalid magic";
        return false;
    }
    const uint32_t sequence = (static_cast<uint32_t>(data[4]) << 24) |
                              (static_cast<uint32_t>(data[5]) << 16) |
                              (static_cast<uint32_t>(data[6]) << 8) |
                              static_cast<uint32_t>(data[7]);
    const uint32_t payload_size = (static_cast<uint32_t>(data[8]) << 24) |
                                  (static_cast<uint32_t>(data[9]) << 16) |
                                  (static_cast<uint32_t>(data[10]) << 8) |
                                  static_cast<uint32_t>(data[11]);
    if (sequence == 0) {
        error = "RAV1 frame sequence must be non-zero";
        return false;
    }
    if (payload_size == 0 || payload_size != size - kRealtimeVoiceAudioHeaderBytes) {
        error = "RAV1 frame payload length does not match the envelope";
        return false;
    }
    if (static_cast<size_t>(payload_size) > max_payload_size) {
        error = "RAV1 frame payload exceeds the negotiated limit";
        return false;
    }
    frame.sequence = sequence;
    frame.payload = data + kRealtimeVoiceAudioHeaderBytes;
    frame.payload_size = payload_size;
    return true;
}

std::string BuildRealtimeVoiceSessionOpenMessage(const RealtimeVoiceDescriptor& descriptor,
                                                 bool supports_device_vad_epoch,
                                                 uint32_t generation,
                                                 uint32_t announce_seq,
                                                 bool request_caption) {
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
    cJSON_AddBoolToObject(features, "mcp", false);
    cJSON_AddNumberToObject(features, "device_vad_epoch",
                            supports_device_vad_epoch ? 1 : 0);
    if (announce_seq != 0) {
        cJSON_AddBoolToObject(features, "announce", true);
        cJSON_AddNumberToObject(features, "announceSeq", announce_seq);
    } else {
        cJSON_AddNumberToObject(features, "turn_accepted", 1);
        cJSON_AddNumberToObject(features, "turn_progress", 1);
    }
    if (request_caption) {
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

std::string BuildRealtimeVoiceSessionEndMessage(const std::string& session_id) {
    if (session_id.empty()) return {};
    cJSON* root = cJSON_CreateObject();
    AddEnvelope(root, kRealtimeVoiceEventSessionEnd, session_id);
    cJSON_AddStringToObject(root, "reason", "local-stop");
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
