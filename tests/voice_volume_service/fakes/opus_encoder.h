#pragma once

#include <cstdint>
#include <atomic>
#include <functional>
#include <vector>

namespace fake_opus_encoder {
inline int constructions = 0;
inline int last_sample_rate = 0;
inline int last_channels = 0;
inline int last_duration_ms = 0;
inline int last_complexity = -1;
// Off by default so service tests keep sending no uplink audio; collaborator tests turn it on
// to see a packet: one byte holding the sample count.
inline bool emit_payload = false;
inline std::atomic<unsigned> encoded{0};
}  // namespace fake_opus_encoder

class OpusEncoderWrapper {
public:
    OpusEncoderWrapper(int sample_rate, int channels, int duration_ms) {
        ++fake_opus_encoder::constructions;
        fake_opus_encoder::last_sample_rate = sample_rate;
        fake_opus_encoder::last_channels = channels;
        fake_opus_encoder::last_duration_ms = duration_ms;
    }
    void SetComplexity(int complexity) { fake_opus_encoder::last_complexity = complexity; }
    void Encode(std::vector<int16_t>&& pcm,
                const std::function<void(std::vector<uint8_t>&&)>& handler) {
        if (!fake_opus_encoder::emit_payload) return;
        ++fake_opus_encoder::encoded;
        handler(std::vector<uint8_t>{static_cast<uint8_t>(pcm.size())});
    }
};
