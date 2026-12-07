#include "test_framework.h"
#include "phone_os/realtime_voice_transport_state.h"

#include <cJSON.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>
#include <vector>

using rodakos::RealtimeVoiceCleanupState;
using rodakos::RealtimeVoiceEpochParse;
using rodakos::RealtimeVoiceOutboundSequencer;
using rodakos::RealtimeVoiceSessionReady;

// Plain values: no lock, destructor or static guard rides along into the transport object.
static_assert(std::is_trivially_copyable_v<RealtimeVoiceCleanupState>);
static_assert(std::is_trivially_destructible_v<RealtimeVoiceCleanupState>);
static_assert(std::is_trivially_copyable_v<RealtimeVoiceOutboundSequencer>);
static_assert(std::is_trivially_destructible_v<RealtimeVoiceOutboundSequencer>);
static_assert(sizeof(RealtimeVoiceOutboundSequencer) == sizeof(uint32_t));

namespace {
std::string Ready(const std::string& patch_key = {}, const std::string& patch_value = {},
                  uint32_t generation = 7) {
    cJSON* root = cJSON_Parse(R"({"event":"session.ready","protocol":"rodak-realtime-voice",
        "protocolVersion":1,"transport":"websocket","sessionId":"s-1",
        "downlink":{"codec":"opus","channels":1,"sampleRateHz":24000,"frameDurationMs":60}})");
    cJSON_AddNumberToObject(root, "generation", generation);
    if (!patch_key.empty()) {
        cJSON* target = root;
        std::string key = patch_key;
        if (key.rfind("downlink.", 0) == 0) {
            target = cJSON_GetObjectItem(root, "downlink");
            key = key.substr(9);
        }
        cJSON_DeleteItemFromObject(target, key.c_str());
        if (patch_value != "<absent>") {
            cJSON_AddItemToObject(target, key.c_str(), cJSON_Parse(patch_value.c_str()));
        }
    }
    char* text = cJSON_PrintUnformatted(root);
    std::string value(text);
    cJSON_free(text);
    cJSON_Delete(root);
    return value;
}
bool ParseReady(const std::string& payload, RealtimeVoiceSessionReady& ready, std::string& error,
                const std::vector<std::string>& allowed = {}, uint32_t generation = 7) {
    const char* message = nullptr;
    const bool ok = rodakos::ParseRealtimeVoiceSessionReady(payload, generation, allowed, ready,
                                                            message);
    error = message == nullptr ? "" : message;
    return ok;
}
}  // namespace

RODAK_TEST("Cleanup state is pending while any single field is set") {
    RealtimeVoiceCleanupState state;
    RODAK_CHECK_FALSE(state.Pending());
    int marker = 0;
    for (int field = 0; field < 6; ++field) {
        state.Reset();
        switch (field) {
            case 0: state.closing = true; break;
            case 1: state.in_progress = true; break;
            case 2: state.inline_required = true; break;
            case 3: state.task_finished = true; break;
            case 4: state.task = &marker; break;
            default: state.client = &marker; break;
        }
        RODAK_CHECK(state.Pending());
    }
    state = {true, true, true, true, &marker, &marker};
    state.Reset();
    RODAK_CHECK_FALSE(state.Pending());
    RODAK_CHECK(state.task == nullptr && state.client == nullptr);
}

RODAK_TEST("Outbound sequencer starts at one and refuses to wrap past UINT32_MAX") {
    RealtimeVoiceOutboundSequencer sequencer;
    RODAK_CHECK_FALSE(sequencer.exhausted());
    RODAK_CHECK_EQ(sequencer.Next(), 1U);
    RODAK_CHECK_EQ(sequencer.Next(), 2U);
    RODAK_CHECK_EQ(sequencer.last(), 2U);
    sequencer.Reset();
    RODAK_CHECK_EQ(sequencer.Next(), 1U);
    // Jump next to the limit without four billion calls; the type is one trivially copyable word.
    const uint32_t near_limit = UINT32_MAX - 1;
    std::memcpy(static_cast<void*>(&sequencer), &near_limit, sizeof(near_limit));
    RODAK_CHECK_EQ(sequencer.last(), UINT32_MAX - 1);
    RODAK_CHECK_FALSE(sequencer.exhausted());
    RODAK_CHECK_EQ(sequencer.Next(), UINT32_MAX);
    RODAK_CHECK(sequencer.exhausted());
    RODAK_CHECK_EQ(sequencer.Next(), 0U);
    RODAK_CHECK_EQ(sequencer.last(), UINT32_MAX);
    sequencer.Reset();
    RODAK_CHECK_FALSE(sequencer.exhausted());
}

RODAK_TEST("RAV1 header encodes magic, sequence and payload size big-endian") {
    uint8_t header[rodakos::kRealtimeVoiceAudioHeaderBytes] = {};
    rodakos::EncodeRealtimeVoiceAudioHeader(header, 0x01020304U, 0xA0B0C0D0U);
    const uint8_t expected[] = {'R', 'A', 'V', '1', 1, 2, 3, 4, 0xA0, 0xB0, 0xC0, 0xD0};
    RODAK_CHECK(std::memcmp(header, expected, sizeof(expected)) == 0);
    rodakos::EncodeRealtimeVoiceAudioHeader(header, UINT32_MAX, 0);
    const uint8_t edge[] = {'R', 'A', 'V', '1', 0xFF, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0};
    RODAK_CHECK(std::memcmp(header, edge, sizeof(edge)) == 0);
}

RODAK_TEST("Playback epoch parse accepts absence and integers in range only") {
    uint32_t epoch = 99;
    RODAK_CHECK(rodakos::ParseRealtimeVoicePlaybackEpoch(nullptr, epoch) == RealtimeVoiceEpochParse::kOk);
    RODAK_CHECK_EQ(epoch, 0U);
    const struct { const char* json; RealtimeVoiceEpochParse result; uint32_t epoch; } cases[] = {
        {"1", RealtimeVoiceEpochParse::kOk, 1},
        {"4294967295", RealtimeVoiceEpochParse::kOk, UINT32_MAX},
        {"0", RealtimeVoiceEpochParse::kInvalid, 0},
        {"-1", RealtimeVoiceEpochParse::kInvalid, 0},
        {"4294967296", RealtimeVoiceEpochParse::kInvalid, 0},
        {"\"3\"", RealtimeVoiceEpochParse::kInvalid, 0},
        {"null", RealtimeVoiceEpochParse::kInvalid, 0},
        {"1.5", RealtimeVoiceEpochParse::kNotInteger, 0},
    };
    for (const auto& c : cases) {
        cJSON* value = cJSON_Parse(c.json);
        RODAK_CHECK(value != nullptr);
        epoch = 99;
        RODAK_CHECK(rodakos::ParseRealtimeVoicePlaybackEpoch(value, epoch) == c.result);
        RODAK_CHECK_EQ(epoch, c.epoch);
        cJSON_Delete(value);
    }
}

RODAK_TEST("Authorization and handshake headers keep the established wire format") {
    RODAK_CHECK_EQ(rodakos::RealtimeVoiceAuthorizationHeader(""), std::string());
    RODAK_CHECK_EQ(rodakos::RealtimeVoiceAuthorizationHeader("abc"), std::string("Bearer abc"));
    RODAK_CHECK_EQ(rodakos::RealtimeVoiceAuthorizationHeader("Token abc"), std::string("Token abc"));
    RODAK_CHECK_EQ(rodakos::FormatRealtimeVoiceHeaders("Bearer t", "1", "aa:bb", "c-1"),
                   std::string("Authorization: Bearer t\r\nProtocol-Version: 1\r\n"
                               "Device-Id: aa:bb\r\nClient-Id: c-1\r\n"));
    RODAK_CHECK_EQ(rodakos::FormatRealtimeVoiceHeaders("", "2", "d", ""),
                   std::string("Protocol-Version: 2\r\nDevice-Id: d\r\nClient-Id: \r\n"));
}

RODAK_TEST("Descriptor from config defaults and repairs the VAD strategy list") {
    rodakos::DeviceCloudConfig config;
    config.realtime_voice_url = "wss://voice.example/v";
    config.realtime_voice_protocol_version = 1;
    config.realtime_voice_max_audio_frame_bytes = 4096;
    config.realtime_voice_preferred_vad_strategy = "device-authoritative";
    auto descriptor = rodakos::BuildRealtimeVoiceDescriptorFromConfig(config);
    RODAK_CHECK_EQ(descriptor.endpoint, config.realtime_voice_url);
    RODAK_CHECK_EQ(descriptor.max_audio_frame_bytes, 4096U);
    RODAK_CHECK_EQ(descriptor.vad_strategies,
                   std::vector<std::string>{rodakos::kRealtimeVoiceVadServerAuthoritative});
    // The preferred strategy is not offered, so it falls back.
    RODAK_CHECK_EQ(descriptor.preferred_vad_strategy,
                   std::string(rodakos::kRealtimeVoiceVadServerAuthoritative));
    config.realtime_voice_vad_strategies = {"server-authoritative", "device-authoritative"};
    descriptor = rodakos::BuildRealtimeVoiceDescriptorFromConfig(config);
    RODAK_CHECK_EQ(descriptor.preferred_vad_strategy, std::string("device-authoritative"));
    config.realtime_voice_preferred_vad_strategy = "unknown";
    descriptor = rodakos::BuildRealtimeVoiceDescriptorFromConfig(config);
    RODAK_CHECK_EQ(descriptor.preferred_vad_strategy,
                   std::string(rodakos::kRealtimeVoiceVadServerAuthoritative));
}

RODAK_TEST("session.ready parse accepts the canonical event and every supported rate") {
    RealtimeVoiceSessionReady ready;
    std::string error;
    RODAK_CHECK(ParseReady(Ready(), ready, error));
    RODAK_CHECK(error.empty());
    RODAK_CHECK_EQ(ready.session_id, std::string("s-1"));
    RODAK_CHECK_EQ(ready.vad_strategy, std::string(rodakos::kRealtimeVoiceVadServerAuthoritative));
    RODAK_CHECK_EQ(ready.sample_rate_hz, 24000);
    RODAK_CHECK_EQ(ready.frame_duration_ms, 60);
    for (int rate : {8000, 12000, 16000, 24000, 48000}) {
        RODAK_CHECK(ParseReady(Ready("downlink.sampleRateHz", std::to_string(rate)), ready, error));
        RODAK_CHECK_EQ(ready.sample_rate_hz, rate);
    }
    RODAK_CHECK(ParseReady(Ready("vadStrategy", "\"device-authoritative\""), ready, error,
                           {"server-authoritative", "device-authoritative"}));
    RODAK_CHECK_EQ(ready.vad_strategy, std::string("device-authoritative"));
}

RODAK_TEST("session.ready parse names each rejection without touching the output") {
    const std::string unsupported = "Unsupported realtime voice session.ready event";
    const std::string parameters = "Invalid realtime voice session.ready parameters";
    const struct { std::string payload; std::string error; uint32_t generation; } cases[] = {
        {"{", "Invalid realtime voice session.ready event", 7},
        {Ready("event", "\"output.start\""), unsupported, 7},
        {Ready("protocol", "\"other\""), unsupported, 7},
        {Ready("protocolVersion", "2"), unsupported, 7},
        {Ready("transport", "\"mqtt\""), unsupported, 7},
        {Ready(), unsupported, 8},
        {Ready({}, {}, 0), unsupported, 0},
        {Ready("vadStrategy", "\"nonsense\""), "Invalid realtime voice VAD strategy", 7},
        {Ready("vadStrategy", "3"), "Invalid realtime voice VAD strategy", 7},
        {Ready("sessionId", "\"\""), parameters, 7},
        {Ready("downlink.codec", "\"pcm\""), parameters, 7},
        {Ready("downlink.channels", "2"), parameters, 7},
        {Ready("downlink.sampleRateHz", "44100"), parameters, 7},
        {Ready("downlink.sampleRateHz", "24000.5"), parameters, 7},
        {Ready("downlink.frameDurationMs", "7"), parameters, 7},
        {Ready("downlink", "<absent>"), parameters, 7},
    };
    for (const auto& c : cases) {
        RealtimeVoiceSessionReady ready;
        ready.session_id = "kept";
        std::string error;
        RODAK_CHECK_FALSE(ParseReady(c.payload, ready, error, {}, c.generation));
        RODAK_CHECK_EQ(error, c.error);
        RODAK_CHECK_EQ(ready.session_id, std::string("kept"));
    }
    RealtimeVoiceSessionReady ready;
    std::string error;
    RODAK_CHECK_FALSE(ParseReady(Ready("vadStrategy", "\"device-authoritative\""), ready, error,
                                 {"server-authoritative"}));
    RODAK_CHECK_EQ(error, std::string("Server selected an unsupported realtime voice VAD strategy"));
}
