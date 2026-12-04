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
        std::string command;
    };

    struct Summary {
        bool command_override = false;
        unsigned threshold_permille = 0;
        size_t fed_samples = 0;
        size_t detections = 0;
        size_t timeouts = 0;
    };

    static bool ParseArguments(const std::string& raw_arguments, size_t max_lead_ms,
                               Config& config, const char*& reject_reason);

    void Begin(const Config& config, bool command_override, uint32_t sample_rate);
    void FillSamples(const VoiceDiagnosticAudioBuffer& audio, std::vector<int16_t>& samples);
    void MixEcho(std::vector<int16_t>& samples, const std::vector<int16_t>& live) const;
    void RecordTimeout() { ++timeouts_; }
    void RecordDetection(bool matched) {
        if (matched) ++detections_;
    }
    bool IsComplete(size_t clip_samples, size_t tail_samples) const {
        return fed_samples_ >= lead_samples_ + clip_samples + tail_samples;
    }
    Summary End();

    bool active() const { return active_; }
    bool through_frontend() const { return through_frontend_; }
    int32_t echo_q12() const { return echo_q12_; }
    uint32_t epoch() const { return epoch_; }
    size_t fed_samples() const { return fed_samples_; }
    size_t detections() const { return detections_; }
    size_t timeouts() const { return timeouts_; }

private:
    bool active_ = false;
    bool command_override_ = false;
    bool through_frontend_ = false;
    // Gain of the live microphone added to the injected clip, Q12; 0 disables the echo mix.
    int32_t echo_q12_ = 0;
    // Advances whenever an evaluation starts or finishes.
    uint32_t epoch_ = 0;
    unsigned threshold_permille_ = 0;
    size_t lead_samples_ = 0;
    size_t fed_samples_ = 0;
    uint32_t dither_ = 0;
    size_t detections_ = 0;
    size_t timeouts_ = 0;
};

}  // namespace rodakos
