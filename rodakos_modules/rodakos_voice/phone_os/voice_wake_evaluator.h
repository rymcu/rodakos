#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rodakos {

class VoiceDiagnosticAudioBuffer;

// Holds wake-word evaluation arguments, sample synthesis (dither + clip + echo mix),
// epoch fencing, and counters. VoiceAudioFrontend retains the lifecycle lock, MultiNet
// command/threshold restoration, and wake-frontend reset/re-arming.
class VoiceWakeEvaluator {
public:
    struct Config {
        bool through_frontend = false;
        bool mix_echo = false;
        int echo_gain_db = 0;
        int32_t echo_q12 = 0;
        unsigned threshold_permille = 0;
        size_t lead_ms = 0;
        size_t repeats = 1;
        size_t repeat_stride_ms = 0;
        std::string command;
    };

    struct Summary {
        bool command_override = false;
        unsigned threshold_permille = 0;
        size_t fed_samples = 0;
        size_t detections = 0;
        size_t timeouts = 0;
        size_t input_samples = 0;
        size_t mic1_clips = 0;
        size_t mic2_clips = 0;
        size_t reference_clips = 0;
    };

    static bool ParseArguments(const std::string& raw_arguments, size_t max_lead_ms,
                               Config& config, const char*& reject_reason);

    void Begin(const Config& config, bool command_override, uint32_t sample_rate);
    void ObserveTdm(const std::vector<int16_t>& samples);
    void FillSamples(const VoiceDiagnosticAudioBuffer& audio, std::vector<int16_t>& samples);
    void MixEcho(std::vector<int16_t>& samples, const std::vector<int16_t>& live) const;
    bool TakePendingOnset(size_t max_sample, size_t& index, size_t& onset_sample);
    void RecordTimeout() { ++summary_.timeouts; }
    void RecordDetection(bool matched) {
        if (matched) ++summary_.detections;
    }
    bool IsComplete(size_t clip_samples, size_t tail_samples) const {
        const size_t span_samples =
            lead_samples_ +
            (repeats_ > 1 ? (repeats_ - 1) * repeat_stride_samples_ : 0) +
            clip_samples;
        return summary_.fed_samples >= span_samples + tail_samples;
    }
    Summary End();

    bool active() const { return active_; }
    float threshold() const { return static_cast<float>(summary_.threshold_permille) / 1000.f; }
    bool through_frontend() const { return through_frontend_; }
    int32_t echo_q12() const { return echo_q12_; }
    uint32_t epoch() const { return epoch_; }
    size_t fed_samples() const { return summary_.fed_samples; }
    size_t repeats() const { return repeats_; }
    size_t detections() const { return summary_.detections; }
    size_t timeouts() const { return summary_.timeouts; }

private:
    bool active_ = false;
    bool through_frontend_ = false;
    // Gain of the live microphone added to the injected clip, Q12; 0 disables the echo mix.
    int32_t echo_q12_ = 0;
    // Advances whenever an evaluation starts or finishes.
    uint32_t epoch_ = 0;
    size_t lead_samples_ = 0;
    size_t repeats_ = 1;
    size_t repeat_stride_samples_ = 0;
    size_t next_onset_index_ = 0;
    uint32_t dither_ = 0;
    Summary summary_{};
};

}  // namespace rodakos
