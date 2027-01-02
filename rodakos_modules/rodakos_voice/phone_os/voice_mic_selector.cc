#include "phone_os/voice_mic_selector.h"

#include <algorithm>

namespace rodakos {
namespace {
constexpr int64_t kMinSwitchPower = 4000;
constexpr int64_t kSpeechLockPower = 25000;
constexpr int kSwitchFrames = 5;
// Same playback test as the wake AEC: loopback AC power above 1024 (about -60 dBFS).
constexpr int64_t kReferenceActivePower = 1024;
// Switching changes the echo path under a converged AEC, and the residual burst that
// follows can pass as near-end speech. Keep the microphone until the echo tail has gone.
constexpr size_t kPlaybackHoldSamples = 16000;
// Switch before the ES7210 saturates. A single transient sample is insufficient.
constexpr size_t kHeadroomSamples = 4;
// The ADC and RX DMA may still return samples from the old gain for the next reads.
constexpr size_t kWakeGainSettleSamples = 1024;
constexpr int kMicOverloadPeak = 30000;
// Sustained -16.2 dBFS main-mic RMS during strong active speaker reference drives
// 14 dB speech/music crest peaks into nonlinear ES7210/enclosure compression at 30 dB.
constexpr int64_t kMicOverloadPower = 24000000;
constexpr int kSustainedReferenceLevel = 1024;
// Require sustained active playback loopback (-30 dBFS RMS across >=1/8 of the block)
// before treating main-mic near-full-scale peaks as acoustic overload, so neither a
// few transient reference glitches nor loud human speech during quiet playback triggers
// headroom reduction.
constexpr int64_t kStrongReferencePower = 1024 * 1024;

int64_t AcPower(int64_t sum, int64_t squares, int64_t count) {
    return (squares - sum * sum / count) / count;
}

int64_t SmoothedPower(int64_t previous, int64_t raw, int64_t filtered) {
    // A rejected read invalidates the bias pulse that preceded it. Otherwise
    // the average alone can satisfy the five-read switch threshold.
    if (raw >= kMinSwitchPower && !filtered) return 0;
    return (previous * 7 + filtered * 3) / 10;
}

// The two-sample sum rejects interference near one quarter of the 16 kHz
// sampling rate. A local mean also removes bias drift within a 20 ms read.
// Keep the unfiltered levels for ADC headroom and playback hold.
int64_t SelectionPower(const int16_t* slot, size_t frames, int64_t power) {
    constexpr size_t kWindow = 16;
    constexpr size_t kLag = 2;
    constexpr size_t kStride = VoiceMicSelector::kChannels;
    if (power < kMinSwitchPower || frames % kWindow != 0) return power;
    int64_t squares = 0;
    int64_t means = 0;
    for (size_t i = 0; i < frames; i += kWindow) {
        int32_t sum = 0;
        for (size_t j = 0; j < kWindow - kLag; ++j) {
            const int32_t sample = slot[(i + j) * kStride] + slot[(i + j + kLag) * kStride];
            sum += sample;
            squares += static_cast<int64_t>(sample) * sample;
        }
        means += static_cast<int64_t>(sum) * sum;
    }
    constexpr int64_t kSamples = kWindow - kLag;
    const auto count = static_cast<int64_t>(frames / kWindow) * kSamples;
    const int64_t local = (squares - means / kSamples) / (4 * count);
    return local * 20 < power ? 0 : std::min(power, 2 * local);
}
}

void VoiceMicSelector::Reset() {
    selected_mic_ = 2;
    ResetSession();
}

void VoiceMicSelector::ResetSession() {
    switch_frames_ = 0;
    mic1_power_ = 0;
    mic2_power_ = 0;
    speech_lock_ = false;
    hold_samples_ = 0;
    needs_adc_headroom_ = false;
    wake_gain_reduction_db_ = 0;
    wake_settle_samples_ = 0;
}

void VoiceMicSelector::Update(const int16_t* tdm, size_t frames, int headroom_level) {
    if (tdm == nullptr || frames == 0) return;
    int64_t sum1 = 0, sum2 = 0, sum_ref = 0;
    int64_t sq1 = 0, sq2 = 0, sq_ref = 0;
    size_t high_reference_samples = 0;
    size_t sustained_reference_samples = 0;
    size_t high_mic_samples = 0;
    for (size_t i = 0; i < frames; ++i) {
        const int64_t a = tdm[i * kChannels];
        const int64_t r = tdm[i * kChannels + 1];
        const int64_t b = tdm[i * kChannels + 2];
        if (r >= headroom_level || r <= -headroom_level) ++high_reference_samples;
        if (r >= kSustainedReferenceLevel || r <= -kSustainedReferenceLevel) {
            ++sustained_reference_samples;
        }
        if (a >= kMicOverloadPeak || a <= -kMicOverloadPeak ||
            b >= kMicOverloadPeak || b <= -kMicOverloadPeak) {
            ++high_mic_samples;
        }
        sum1 += a;
        sum_ref += r;
        sum2 += b;
        sq1 += a * a;
        sq_ref += r * r;
        sq2 += b * b;
    }
    const int64_t n = static_cast<int64_t>(frames);
    const int64_t block_power1 = AcPower(sum1, sq1, n);
    const int64_t block_power2 = AcPower(sum2, sq2, n);
    const int64_t reference_power = AcPower(sum_ref, sq_ref, n);
    const bool playing = reference_power >= kReferenceActivePower;
    const auto first = playing ? block_power1 : SelectionPower(tdm, frames, block_power1);
    const auto second = playing ? block_power2 : SelectionPower(tdm + 2, frames, block_power2);
    mic1_power_ = SmoothedPower(mic1_power_, block_power1, first);
    mic2_power_ = SmoothedPower(mic2_power_, block_power2, second);
    if (playing) {
        hold_samples_ = kPlaybackHoldSamples;
    } else {
        hold_samples_ -= std::min(hold_samples_, frames);
    }
    if (hold_samples_ > 0) {
        // On BigSmart either physical mic can saturate before MIC3 crosses its
        // reference trip point. Share the first 6 dB step (30 -> 24 dB) with
        // Conversation; keep the second step (24 -> 18 dB) wake-only.
        const bool mic_peak = high_mic_samples >= 2;
        const bool mic_high_rms = std::max(block_power1, block_power2) >= kMicOverloadPower;
        const bool sustained_strong_reference =
            reference_power >= kStrongReferencePower &&
            sustained_reference_samples >= std::max<size_t>(kHeadroomSamples, frames / 8);
        needs_adc_headroom_ = needs_adc_headroom_ ||
                              high_reference_samples >= kHeadroomSamples ||
                              ((mic_peak || mic_high_rms) && sustained_strong_reference);
        if (!wake_gain_reduction_db_ && needs_adc_headroom_) {
            wake_gain_reduction_db_ = 6;
            wake_settle_samples_ = kWakeGainSettleSamples;
        } else if (wake_settle_samples_ != 0) {
            wake_settle_samples_ -= std::min(wake_settle_samples_, frames);
        } else if (playing && wake_gain_reduction_db_ == 6 && mic_peak) {
            wake_gain_reduction_db_ = 12;
        }
        switch_frames_ = 0;
        return;
    }
    needs_adc_headroom_ = false;
    wake_gain_reduction_db_ = 0;
    wake_settle_samples_ = 0;
    if (speech_lock_) {
        if (std::max(mic1_power_, mic2_power_) < kSpeechLockPower) {
            speech_lock_ = false;
            switch_frames_ = 0;
        }
        return;
    }
    const int64_t current = selected_mic_ == 1 ? mic1_power_ : mic2_power_;
    const int64_t other = selected_mic_ == 1 ? mic2_power_ : mic1_power_;
    if (other >= kMinSwitchPower && other > current * 2) {
        if (++switch_frames_ >= kSwitchFrames) {
            selected_mic_ = selected_mic_ == 1 ? 2 : 1;
            switch_frames_ = 0;
            speech_lock_ = true;
        }
    } else {
        switch_frames_ = 0;
        // Only lock when the currently selected mic already leads; locking while the
        // unselected mic is ramping up traps the whole utterance on the weaker channel.
        if (current >= other && current > kSpeechLockPower) speech_lock_ = true;
    }
}

}  // namespace rodakos
