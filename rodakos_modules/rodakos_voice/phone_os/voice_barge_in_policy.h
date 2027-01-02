#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace rodakos {

class VoiceVadEndPolicy {
public:
    void Reset();
    void Start(uint32_t timestamp_ms);
    bool Observe(uint32_t frame_end_ms, uint32_t duration_ms,
                 bool vad_valid, bool vad_speech);
    bool pending() const { return pending_; }

private:
    bool pending_ = false;
    bool have_frame_ = false;
    uint32_t started_ms_ = 0;
    uint32_t last_frame_ms_ = 0;
    uint32_t silence_ms_ = 0;
};

class VoicePlaybackEpochPolicy {
public:
    void Reset();
    bool AcceptStart(uint32_t epoch);
    bool AcceptAudioOrStop(uint32_t epoch) const;
    bool AcceptStop(uint32_t epoch) const;
    void Interrupt();
    uint32_t current_epoch() const { return current_epoch_; }

private:
    bool IsStale(uint32_t epoch) const;
    uint32_t current_epoch_ = 0;
    uint32_t interrupted_epoch_ = 0;
};

class VoiceBargeInPolicy {
public:
    // Frames the VAD labelled speech during one playback, split by the gate that rejected them.
    // Field logs use these to tune the gates against real echo.
    struct Stats {
        uint32_t vad_speech_ms = 0;
        uint32_t quiet_rejected_ms = 0;
        uint32_t echo_rejected_ms = 0;
        uint32_t transition_exempted_ms = 0;
        // Totals for the confirming window, independent of the per-reply counters.
        uint32_t window_pass_ms = 0;
        uint32_t window_clear_ms = 0;
        uint32_t window_low_loss_ms = 0;
    };

    static constexpr uint32_t kMinimumSpeechPower = 256 * 256;
    static constexpr uint32_t kMinimumListeningSpeechPower = 128 * 128;
    // At high speaker volume the raw microphone is dominated by acoustic echo before AEC.
    // Strong post-AEC speech (-36 dBFS, 4x the floor) gets a wider echo allowance
    // so real human double-talk is not rejected when the speaker is loud.
    static constexpr uint32_t kStrongSpeechPower = 512 * 512;
    static constexpr uint32_t kVeryStrongSpeechPower = 1024 * 1024;

    // Loud playback lowers the ES7210 microphone gain from 30 dB to 24 dB, which cuts
    // every digital power by 6 dB (1/4). The ratios are dimensionless, but the
    // louder speaker produces more nonlinear echo downstream of the reference.
    static constexpr uint32_t EffectiveSpeechPower(uint32_t base_power, bool adc_headroom) {
        return adc_headroom ? (base_power >> 2) : base_power;
    }

    static uint32_t CalculatePcmPower(const int16_t* samples, size_t count);
    static uint32_t HeadroomEvidencePower(const int16_t* samples, size_t count, uint32_t pcm_power,
                                          uint32_t input_power = 0);
    void Reset();
    void StartPlayback(uint32_t timestamp_ms);
    void StopPlayback();
    // input_power is the microphone power before echo cancellation; 0 means unknown.
    // adc_headroom marks a frame captured at the reduced 24 dB microphone gain.
    // gain_transition exempts local barge-in confirmation across analog gain transitions
    // without disarming the policy or interrupting PCM/VAD uplink.
    bool Observe(uint32_t frame_end_ms, uint32_t duration_ms, bool vad_valid, bool vad_speech,
                 uint32_t pcm_power, uint32_t input_power, uint32_t& onset_ms,
                 bool adc_headroom = false, bool gain_transition = false);
    bool early_duck_requested() const { return early_duck_requested_; }
    const Stats& stats() const { return stats_; }

private:
    enum class Clarity : uint8_t {
        kNone, kLoudPeak, kMeasured, kNearCandidate, kLowAttenuation, kStrongNear,
    };
    enum class Residual : uint8_t { kNone, kLoud, kDeep };
    struct SpeechEvidence {
        uint32_t frame_end_ms = 0;
        uint8_t evidence_ms = 0;
        Residual residual = Residual::kNone;
        Clarity clarity = Clarity::kNone;
        bool strong_measured = false;
    };
    static_assert(sizeof(SpeechEvidence) == 8);
    struct PreOnsetFrame {
        uint32_t frame_end_ms = 0;
        uint8_t duration_ms = 0;
    };
    struct SpeechWindow {
        uint32_t duration_ms = 0;
        bool has_clear_frame = false;
        bool has_strong_measurement = false;
        uint32_t non_deep_ms = 0;
        uint32_t clear_measured_ms = 0;
        uint32_t near_candidate_ms = 0;
        uint32_t low_attenuation_ms = 0;
    };

    void ClearEvidence();
    void ClearSpeechEvidence();
    SpeechWindow RecentSpeechEvidence(uint32_t frame_end_ms) const;
    bool playing_ = false;
    bool fired_ = false;
    bool early_duck_requested_ = false;
    bool armed_ = false;
    bool armed_headroom_ = false;
    bool have_frame_ = false;
    bool awaiting_post_echo_evidence_ = false;
    uint32_t playback_start_ms_ = 0;
    uint32_t last_frame_ms_ = 0;
    uint32_t silence_ms_ = 0;
    uint32_t speech_ms_ = 0;
    uint32_t stable_headroom_ms_ = 0;
    uint32_t onset_ms_ = 0;
    // Prefix frames are inserted late and can outlive newer entries in the ring.
    // Leave room for all 360 ms of 20 ms speech frames even after the prefix expires.
    static constexpr size_t kMaxPreOnsetFrames = 2;
    std::array<SpeechEvidence, 18 + kMaxPreOnsetFrames> evidence_{};
    size_t evidence_index_ = 0;
    // Retains up to 120 ms of contiguous clear 24 dB frames while ESP-SR vad_min_speech_ms holds
    // vad_speech=false at utterance onset.
    std::array<PreOnsetFrame, kMaxPreOnsetFrames> pre_onset_{};
    size_t pre_onset_count_ = 0;
    Stats stats_;
};

}  // namespace rodakos
