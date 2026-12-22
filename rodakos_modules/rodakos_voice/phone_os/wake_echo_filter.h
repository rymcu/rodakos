#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

namespace rodakos {

// Dual-microphone wake echo filter with delay-aligned complementary dual-band synthesis.
// Low band (0-4 kHz) runs half-rate dual-NLMS + inter-mic coherence mask; high band
// forms x_hb[n] = x_raw[n - D] - Upsample_raw(Decimate_mic(x_raw))[n] prior to NLMS so
// low-band echo cancellation never leaks back into the complementary upper band.
class WakeEchoFilter {
public:
    static constexpr size_t kHop = 128;
    // STFT/OLA context delay in 16 kHz samples. Cascaded half-band FIRs add 13 samples.
    static constexpr size_t kDelay = 4 * kHop;
    static constexpr size_t kHalfBandDelay = 13;
    static constexpr size_t kTotalDelay = kDelay + kHalfBandDelay;

    enum class Mode {
        kDualBandComplementary,
        kLowBandMaskOnly,
        kUnityReconstruction,
    };

    struct ProfileStats {
        uint64_t nlms_us = 0;
        uint64_t fft_us = 0;
        uint64_t mask_us = 0;
        uint64_t hb_us = 0;
        uint32_t hops = 0;
    };

    bool Init();
    void Stop();
    void Reset();

    void SetMode(Mode mode) { mode_ = mode; }
    Mode mode() const { return mode_; }

    ProfileStats profile_stats() const { return profile_; }
    void ResetProfileStats() { profile_ = {}; }
    float last_unity_max_error() const { return last_unity_max_error_; }
    float last_mean_mask() const { return last_mean_mask_; }
    float last_peak_mask() const { return last_peak_mask_; }
    float last_hb_gain() const { return last_hb_gain_; }

    // mr contains interleaved [selected microphone, MIC3]. The other mic
    // comes from the same read. Each successful call emits count samples.
    bool Process(const int16_t* mr, const int16_t* other, size_t stride,
                 size_t count, float input_scale, int16_t* output);

private:
    struct State;
    struct FreeState {
        void operator()(State* p) const;
    };
    std::unique_ptr<State, FreeState> state_;
    Mode mode_ = Mode::kDualBandComplementary;
    ProfileStats profile_{};
    float last_unity_max_error_ = 0.f;
    float last_mean_mask_ = 0.f;
    float last_peak_mask_ = 0.f;
    float last_hb_gain_ = 0.f;
};

}  // namespace rodakos
