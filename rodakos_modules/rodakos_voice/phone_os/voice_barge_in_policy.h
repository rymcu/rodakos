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
    const Stats& stats() const { return stats_; }

private:
    struct SpeechEvidence {
        uint32_t frame_end_ms = 0;
        uint16_t evidence_ms = 0;
        bool loud_residual = false;
        bool deep_residual = false;
        bool measured_clear = false;
    };
    struct PreOnsetFrame {
        uint32_t frame_end_ms = 0;
        uint16_t duration_ms = 0;
    };
    struct SpeechWindow {
        uint32_t duration_ms = 0;
        bool has_clear_frame = false;
        uint32_t non_deep_ms = 0;
        uint32_t clear_measured_ms = 0;
    };

    void ClearEvidence();
    void ClearSpeechEvidence();
    SpeechWindow RecentSpeechEvidence(uint32_t frame_end_ms) const;
    bool playing_ = false;
    bool fired_ = false;
    bool armed_ = false;
    bool armed_headroom_ = false;
    bool have_frame_ = false;
    uint32_t playback_start_ms_ = 0;
    uint32_t last_frame_ms_ = 0;
    uint32_t silence_ms_ = 0;
    uint32_t speech_ms_ = 0;
    uint32_t onset_ms_ = 0;
    // Covers the confirmation window for frames of 20 ms or longer; shorter frames can only
    // undercount evidence.
    std::array<SpeechEvidence, 18> evidence_{};
    size_t evidence_index_ = 0;
    // Retains up to 120 ms of contiguous clear 24 dB frames while ESP-SR vad_min_speech_ms holds
    // vad_speech=false at utterance onset.
    std::array<PreOnsetFrame, 2> pre_onset_{};
    size_t pre_onset_count_ = 0;
    Stats stats_;
};

}  // namespace rodakos
