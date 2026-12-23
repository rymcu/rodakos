#pragma once

#include "phone_os/voice_features.h"
#if RODAKOS_VOICE_HAS_WAKE_AEC
#include "phone_os/wake_echo_filter.h"
#endif

#include <cstddef>
#include <cstdint>
#include <vector>

namespace rodakos {

class WakeEchoOnset;

// Echo cancellation and gain in front of the wake recognizer. The conversation path has
// its own AFE; this one runs synchronously on the capture task between microphone reads,
// so both echo paths share the capture timeline and the existing wake task.
class VoiceWakeFrontend {
public:
    enum class SpeechBand : uint8_t { kNormal = 0, kMasked = 1, kRestored = 2 };

    enum class DualMicPolicy : uint8_t {
        kAdaptiveStrongEcho = 0,
        kAlwaysOnHeadroom = 1,
        kEspSrOnly = 2,
    };

    // Entering 24 dB headroom steps MIC3 reference gain to 0 dB, where Vol 60 playback
    // measures ~2,450 LSB RMS (~6.0e6 mean square) and Vol 80+ measures ~4,200+ LSB RMS
    // (~1.77e7). Keep quiet sub-1,580-RMS tails on full-band ESP-SR AEC while routing
    // active Vol 60+ 24 dB playback through WakeEchoFilter.
    static constexpr uint64_t kStrongDualReferenceEnergy = 2500000ULL;

    struct Stats {
        uint32_t aec_frames = 0;
        uint32_t dual_frames = 0;
        uint32_t dual_max_us = 0;
        uint32_t dual_fallbacks = 0;
        uint32_t recovered_frames = 0;
        // Frames passed through because the loopback carried no playback.
        uint32_t bypassed_frames = 0;
        uint32_t agc_blocks = 0;
        uint32_t failures = 0;
        uint64_t reference_energy = 0;
        // A silent gap can be hidden by the AEC tail even when no frame was bypassed.
        uint64_t quiet_reference_samples = 0;
        // Energy before and after the echo path. Near speech also contributes to these totals.
        uint64_t aec_in_energy = 0;
        uint64_t aec_out_energy = 0;
        // Wall time spent in Process(), including AEC and AGC.
        uint64_t process_us = 0;
        uint64_t processed_samples = 0;
        uint64_t nlms_us = 0;
        uint64_t fft_us = 0;
        uint64_t mask_us = 0;
        uint64_t hb_us = 0;
    };

    VoiceWakeFrontend() = default;
    ~VoiceWakeFrontend();
    VoiceWakeFrontend(const VoiceWakeFrontend&) = delete;
    VoiceWakeFrontend& operator=(const VoiceWakeFrontend&) = delete;

    // Either stage may be disabled. A stage that fails to create is skipped, not fatal.
    bool Start(bool aec, bool agc);
    void Stop();
    bool IsActive() const { return aec_ != nullptr || agc_ != nullptr; }
    bool aec_active() const { return aec_ != nullptr; }
    bool agc_active() const { return agc_ != nullptr; }

    void SetDualMicPolicy(DualMicPolicy policy) { dual_mic_policy_ = policy; }
    DualMicPolicy dual_mic_policy() const { return dual_mic_policy_; }

#if RODAKOS_VOICE_HAS_WAKE_AEC
    void SetFilterMode(WakeEchoFilter::Mode mode) { echo_filter_.SetMode(mode); }
    WakeEchoFilter::Mode filter_mode() const { return echo_filter_.mode(); }
#endif

    // The optional second mic shares the loopback's TDM stride. AEC and AGC
    // buffer whole blocks, so the output length can differ from the input.
    // When output_bands / output_pure_echo are non-null, each emitted sample receives
    // the exact SpeechBand and verified pure-echo flag of its originating AEC frame.
    void Process(const int16_t* microphone, size_t microphone_stride, const int16_t* reference,
                 size_t reference_stride, size_t count, std::vector<int16_t>& output,
                 const int16_t* other = nullptr, int gain_reduction_db = 0,
                 WakeEchoOnset* trial = nullptr,
                 std::vector<SpeechBand>* output_bands = nullptr,
                 std::vector<uint8_t>* output_pure_echo = nullptr);
    void Reset();
    Stats stats() const { return stats_; }
    SpeechBand speech_band() const { return last_emitted_band_; }
    size_t buffered_samples() const { return pending_.size() / 2 + agc_pending_.size(); }

private:
    void ApplyGain(int16_t* samples, size_t count);
#if RODAKOS_VOICE_HAS_WAKE_AEC
    bool CancelStrongPlayback(const int16_t* frame, const int16_t* other, size_t stride,
                              int gain_reduction_db);
#endif

    // ESP-SR declares afe_aec_handle_t as an anonymous-struct typedef, which cannot be
    // forward-declared; the .cc owns the real type.
    void* aec_ = nullptr;
    void* agc_ = nullptr;
    size_t aec_frame_ = 0;
    size_t aec_hangover_samples_ = 0;
    std::vector<int16_t> pending_;
    int16_t* aec_output_ = nullptr;
    std::vector<int16_t> agc_pending_;
    std::vector<SpeechBand> agc_pending_bands_;
    std::vector<uint8_t> agc_pending_pure_echo_;
    SpeechBand last_emitted_band_ = SpeechBand::kNormal;
    DualMicPolicy dual_mic_policy_ = DualMicPolicy::kAdaptiveStrongEcho;
    int last_gain_reduction_db_ = 0;
    size_t gain_settle_samples_ = 0;
    uint64_t prev_frame_in_energy_ = 0;
    uint64_t prev_mean_ref_energy_ = 0;
    uint64_t prev2_mean_ref_energy_ = 0;
    float echo_res_ratio_ = 0.f;
    uint32_t echo_ratio_frames_ = 0;
    bool echo_ratio_initialized_ = false;
#if RODAKOS_VOICE_HAS_WAKE_AEC
    WakeEchoFilter echo_filter_;
    bool strong_playback_ = false;
    size_t dual_hangover_samples_ = 0;
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    size_t restored_tail_samples_ = 0;
#endif
    unsigned slow_frames_ = 0;
#endif
    Stats stats_;
};

}  // namespace rodakos
