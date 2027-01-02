#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace rodakos {

enum class VoiceWidebandBypassState : uint8_t {
    kAfeProtected = 0,
    kTailHold = 1,
    kFadeToRaw = 2,
    kRawActive = 3,
};

// Pure, deterministic wideband conversation output mixer (no FreeRTOS or ESP-IDF APIs).
// Keeps VOIP AFE running continuously for echo cancellation, WebRTC VAD, and #110 decision
// evidence while restoring 16 kHz full-band (0-8 kHz) uplink PCM during verified quiet
// non-playback intervals.
class VoiceConversationOutputMixer {
public:
    static constexpr size_t kRingCapacity = 8192;  // 512 ms @ 16 kHz (16 KiB PCM)
    static constexpr size_t kRingMask = kRingCapacity - 1;
    static_assert((kRingCapacity & (kRingCapacity - 1)) == 0, "kRingCapacity must be power of two");

    struct Config {
        bool enabled = true;
        // Calibrated on BigSmart COM6 (AFE_TYPE_VC + AEC_MODE_VOIP_HIGH_PERF, vad_delay_ms=128):
        // Exact logical feed->fetch sample-index delay = 1536 samples (96.00 ms = 6 * 256,
        // <= 1 sample error across 3 windows, 0-sample drift).
        uint32_t alignment_delay_samples = 1536;
        uint32_t tail_hold_samples = 3840;      // 240 ms acoustic reverb tail holdoff
        uint32_t ref_quiet_min_samples = 1280;  // 80 ms contiguous quiet reference requirement
        uint32_t crossfade_samples = 192;       // 12 ms linear crossfade AFE -> Raw
        // BigSmart quiet MIC3(slot-1) floor measured at -92.3 dBFS (rms=0.8), playback ~-31 dBFS.
        float ref_quiet_enter_rms = 33.0f;      // -60 dBFS enter quiet threshold
        float ref_quiet_exit_rms = 66.0f;       // -54 dBFS exit quiet (+6 dB hysteresis)
        // 60 Hz first-order DC blocker at 16 kHz: R = exp(-2*pi*60/16000) = 0.9767.
        float dc_blocker_r = 0.9767f;
        float min_gain_match = 0.5f;            // -6 dB bound
        float max_gain_match = 2.0f;            // +6 dB bound
        float gain_smooth_alpha = 0.15f;
    };

    struct CaptureState {
        bool playback_pending = false;
        bool playback_active = false;
        bool adc_headroom = false;
        bool gain_settling = false;
    };

    struct Stats {
        uint32_t generation = 0;
        uint32_t stream_epoch = 0;
        uint64_t raw_sample_cursor = 0;
        uint64_t afe_sample_cursor = 0;
        uint32_t alignment_delay_samples = 0;
        bool alignment_valid = false;
        uint32_t ring_high_watermark = 0;
        uint32_t ring_overruns = 0;
        uint32_t fallback_frames = 0;
        VoiceWidebandBypassState state = VoiceWidebandBypassState::kAfeProtected;
        uint16_t raw_mix_q15 = 0;
        float reference_rms_dbfs = -100.0f;
        uint32_t reference_quiet_ms = 0;
        uint32_t tail_remaining_ms = 0;
        float gain_match_db = 0.0f;
        uint32_t clip_samples = 0;
        uint32_t source_switch_count = 0;
        uint32_t raw_active_frames = 0;
        uint32_t afe_protected_frames = 0;
    };

    VoiceConversationOutputMixer();
    explicit VoiceConversationOutputMixer(const Config& config);

    void SetEnabled(bool enabled);
    bool enabled() const { return config_.enabled; }
    const Config& config() const { return config_; }

    void Reset(uint32_t generation, uint32_t stream_epoch);
    void InvalidateContinuity();
    void SetPlaybackPending(bool pending);
    void SetPlaybackActive(bool active);

    // Pushes 1:1 raw microphone samples (after SelectMainMicrophone) and slot-1 reference
    // samples in CaptureTask sample order. Runs continuous DC blocking on the bypass copy.
    void PushRaw(const int16_t* raw_samples, const int16_t* ref_samples, size_t count,
                 const CaptureState& state);

    // Produces uplink PCM aligned to `afe_samples` (1:1 sample count, zero heap allocation).
    // Returns false only on invalid pointers or insufficient output capacity.
    bool Process(const int16_t* afe_samples, size_t count, bool vad_valid, bool vad_speech,
                 int16_t* output, size_t capacity);

    Stats GetStats() const;

private:
    void SetProtectedBit(size_t slot, bool value);
    bool GetProtectedBit(size_t slot) const;
    void TransitionToAfeProtected();
    int16_t ClampSample(float value);

    Config config_{};
    std::array<int16_t, kRingCapacity> raw_ring_{};
    std::array<uint8_t, kRingCapacity / 8> protected_bits_{};
    static_assert(sizeof(raw_ring_) + sizeof(protected_bits_) <= 24 * 1024,
                  "Steady-state mixer PCM+metadata budget must stay <= 24 KiB");

    uint32_t generation_ = 0;
    uint32_t stream_epoch_ = 0;
    uint64_t raw_write_cursor_ = 0;
    uint64_t afe_read_cursor_ = 0;
    bool alignment_valid_ = false;

    VoiceWidebandBypassState state_ = VoiceWidebandBypassState::kAfeProtected;
    uint32_t crossfade_pos_ = 0;
    uint16_t raw_mix_q15_ = 0;

    bool playback_pending_ = false;
    bool playback_active_ = false;
    bool adc_headroom_ = false;
    bool gain_settling_ = false;
    bool ref_valid_ = false;
    bool ref_quiet_ = false;
    float last_ref_rms_ = 0.0f;
    uint32_t ref_quiet_samples_ = 0;
    uint32_t tail_elapsed_samples_ = 0;

    float dc_prev_x_ = 0.0f;
    float dc_prev_y_ = 0.0f;
    bool dc_initialized_ = false;

    float gain_match_ = 1.0f;
    float applied_gain_ = 1.0f;

    uint32_t ring_high_watermark_ = 0;
    uint32_t ring_overruns_ = 0;
    uint32_t fallback_frames_ = 0;
    uint32_t clip_samples_ = 0;
    uint32_t source_switch_count_ = 0;
    uint32_t raw_active_frames_ = 0;
    uint32_t afe_protected_frames_ = 0;
};

}  // namespace rodakos
