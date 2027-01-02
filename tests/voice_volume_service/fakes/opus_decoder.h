#pragma once

#include <atomic>
#include <cstdint>
#include <vector>

namespace fake_opus_decoder {
inline int last_sample_rate = 0;
inline int last_duration_ms = 0;
inline int samples_per_byte = 960;
// Counts constructions so collaborator tests can see when the decoder is rebuilt.
inline int constructions = 0;
inline std::atomic<int> destructions{0};
}  // namespace fake_opus_decoder

// Each payload byte marks one frame. The decoder's buffer duration is an upper
// bound, not the duration of the packet it receives.
class OpusDecoderWrapper {
public:
    OpusDecoderWrapper(int sample_rate, int, int duration_ms) {
        fake_opus_decoder::last_sample_rate = sample_rate;
        fake_opus_decoder::last_duration_ms = duration_ms;
        ++fake_opus_decoder::constructions;
    }
    ~OpusDecoderWrapper() {
        ++fake_opus_decoder::destructions;
    }
    bool Decode(std::vector<uint8_t>&& payload, std::vector<int16_t>& pcm) {
        if (payload.empty()) return false;
        pcm.clear();
        for (const uint8_t marker : payload) {
            pcm.insert(pcm.end(), fake_opus_decoder::samples_per_byte, static_cast<int16_t>(marker));
        }
        return true;
    }
};
