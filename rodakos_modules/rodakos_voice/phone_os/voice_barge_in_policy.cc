#include "phone_os/voice_barge_in_policy.h"

#include <algorithm>

namespace rodakos {
namespace {
constexpr uint32_t kSilenceRearmMs = 180;
// 180 ms let a burst of residual echo confirm an interruption on its own.
constexpr uint32_t kSpeechConfirmMs = 360;
// Speech may pass both energy gates in only three of six 60 ms frames.
constexpr uint32_t kSpeechEvidenceMs = 180;
// At high speaker levels the first echo burst can also pass three frames.
constexpr uint32_t kResidualEvidenceMs = 240;
// At 24 dB, nonlinear speaker harmonics can span four 60 ms residual frames at Vol 100.
constexpr uint32_t kHeadroomResidualEvidenceMs = 300;
// Verified low-attenuation near-end speech at 24 dB can confirm earlier to cut TTS masking.
constexpr uint32_t kHeadroomFastClearConfirmMs = 240;
constexpr uint32_t kHeadroomPairConfirmMs = 300;
constexpr uint32_t kNearCandidateMs = 120;
constexpr uint32_t kLowAttenuationMs = 60;
constexpr uint32_t kMaxPreOnsetMs = 120;
constexpr uint32_t kDeepResidualEvidenceMs = 360;
constexpr uint32_t kLoudInputPower = 4096U * 4096U;
constexpr uint64_t kResidualPowerRatio = 8;
constexpr uint64_t kMarginalResidualPowerRatio = 16;
constexpr uint64_t kDeepResidualPowerRatio = 48;
// AEC has only adapted to the wake chime when a reply starts, so the first echo
// passes through it at nearly full level.
constexpr uint32_t kPlaybackGraceMs = 400;
// A pause inside the barge-in utterance must not end it.
constexpr uint32_t kVadEndSilenceMs = 600;
constexpr uint32_t kTimestampToleranceMs = 30;
// On BigSmart, AEC+NS left injected near-end speech 4-29 dB (median 12 dB) below the
// microphone input, and residual echo mostly more than 18 dB below it. Output more than
// 15 dB below the input is treated as echo residual; -12 dB still rejected a third of
// the speech frames on hardware.
constexpr uint64_t kEchoResidualRatio = 32;
constexpr uint64_t kStrongSpeechEchoRatio = 96;
// Measured Vol 90 tails at 24 dB reached 2.87-2.90M with 19-35x
// attenuation. The corresponding far-field speech peaks stayed below 2.6M.
constexpr uint32_t kHeadroomEchoTailPower = 2600000;
constexpr uint32_t kHeadroomLoudInputPower = 3000000;
constexpr uint64_t kHeadroomResidualRatio = 5;
constexpr uint64_t kHeadroomStrongNearRatio = 4;
constexpr uint64_t kHeadroomStrongEchoRatio = 64;
// Latched 24 dB gain persists across TTS pauses while far-field speech stays 6 dB lower.
constexpr uint32_t kHeadroomQuietInputPower = 200000;
constexpr uint32_t kHeadroomQuietSpeechPower = 3072;
constexpr uint32_t kHeadroomSilencePower = kHeadroomQuietSpeechPower / 16;

// For one sinusoid the two samples at equal distances around x sum
// to 2*cos(w*lag)*x. Remove DC and estimate that coefficient from the
// frame so a change in pitch or microphone level needs no fixed notch.
uint32_t ToneEvidencePower(const int16_t* samples, size_t count, uint32_t pcm_power,
                           bool quiet_input) {
    constexpr size_t kLag = 4;
    int64_t sx = 0, sy = 0, xx = 0, yy = 0, xy = 0;
    for (size_t i = kLag; i < count - kLag; ++i) {
        const int32_t x = samples[i];
        const int32_t y = samples[i - kLag] + samples[i + kLag];
        sx += x;
        sy += y;
        xx += x * x;
        yy += static_cast<int64_t>(y) * y;
        xy += static_cast<int64_t>(x) * y;
    }
    // Normalize before squaring the covariance. For PCM16, xpower is
    // at most 2^30 and the accepted covariance is at most 1.875 times that.
    const int64_t n = static_cast<int64_t>(count - 2 * kLag);
    const int64_t xpower = (xx - sx * sx / n) / n;
    const int64_t covariance = (xy - sx * sy / n) / n;
    if (!xpower || covariance < xpower || 8 * covariance > 15 * xpower) return pcm_power;
    const int64_t ypower = (yy - sy * sy / n) / n;
    const auto residual = std::max<int64_t>(0, ypower - covariance * covariance / xpower);
    const auto speech_floor = quiet_input ? kHeadroomQuietSpeechPower :
        VoiceBargeInPolicy::EffectiveSpeechPower(VoiceBargeInPolicy::kMinimumSpeechPower, true);
    return residual < speech_floor && residual * (quiet_input ? 32 : 64) < xpower
        ? static_cast<uint32_t>(residual) : pcm_power;
}

struct FrameEnergy {
    bool quiet = false;
    bool echo = false;
    bool deep_residual = false;
    bool loud_residual = false;

    bool passed() const { return !quiet && !echo; }
    bool measured_clear(uint32_t input_power) const {
        return passed() && !loud_residual && input_power != 0;
    }
};

FrameEnergy ClassifyFrame(uint32_t pcm_power, uint32_t input_power, bool adc_headroom,
                          bool allow_quiet_headroom = false) {
    FrameEnergy energy;
    // WebRTC VAD also labels low-level residual playback as speech after AEC.
    // Require AC energy; DC offset must not turn a quiet frame into speech.
    uint32_t minimum_speech_power = VoiceBargeInPolicy::EffectiveSpeechPower(
        VoiceBargeInPolicy::kMinimumSpeechPower, adc_headroom);
    if (allow_quiet_headroom && adc_headroom && input_power != 0 &&
        input_power <= kHeadroomQuietInputPower &&
        static_cast<uint64_t>(pcm_power) * kMarginalResidualPowerRatio > input_power) {
        minimum_speech_power = kHeadroomQuietSpeechPower;
    }
    energy.quiet = pcm_power < minimum_speech_power;
    const bool below_strong_speech =
        pcm_power < VoiceBargeInPolicy::EffectiveSpeechPower(
                        VoiceBargeInPolicy::kStrongSpeechPower, adc_headroom);
    const uint64_t strong_ratio =
        adc_headroom ? kHeadroomStrongEchoRatio : kStrongSpeechEchoRatio;
    const uint64_t allowed_ratio = below_strong_speech ? kEchoResidualRatio : strong_ratio;
    energy.echo = !energy.quiet && input_power != 0 &&
                  static_cast<uint64_t>(pcm_power) * allowed_ratio < input_power;
    const uint32_t loud_input = adc_headroom ? kHeadroomLoudInputPower : kLoudInputPower;
    const uint64_t residual_ratio =
        adc_headroom ? kHeadroomResidualRatio : kResidualPowerRatio;
    energy.deep_residual =
        (adc_headroom || pcm_power < VoiceBargeInPolicy::kVeryStrongSpeechPower) &&
        input_power != 0 &&
        static_cast<uint64_t>(pcm_power) * kDeepResidualPowerRatio <= input_power;
    energy.loud_residual =
        energy.deep_residual ||
        (input_power >= loud_input &&
         static_cast<uint64_t>(pcm_power) * residual_ratio <= input_power) ||
        ((below_strong_speech || (adc_headroom && input_power >= kHeadroomEchoTailPower)) &&
         input_power != 0 &&
         static_cast<uint64_t>(pcm_power) * kMarginalResidualPowerRatio <= input_power);
    return energy;
}
}

void VoiceVadEndPolicy::Reset() {
    pending_ = false;
    have_frame_ = false;
    silence_ms_ = 0;
}

void VoiceVadEndPolicy::Start(uint32_t timestamp_ms) {
    Reset();
    pending_ = true;
    started_ms_ = timestamp_ms;
}

bool VoiceVadEndPolicy::Observe(uint32_t frame_end_ms, uint32_t duration_ms,
                                bool vad_valid, bool vad_speech) {
    if (!pending_) return false;
    if (!vad_valid || duration_ms == 0 || duration_ms > 120 ||
        static_cast<int32_t>(frame_end_ms - started_ms_) < static_cast<int32_t>(duration_ms)) {
        have_frame_ = false;
        silence_ms_ = 0;
        return false;
    }
    if (have_frame_) {
        const int32_t delta = static_cast<int32_t>(frame_end_ms - last_frame_ms_);
        if (delta <= 0 ||
            delta > static_cast<int32_t>(duration_ms + kTimestampToleranceMs)) {
            silence_ms_ = 0;
        }
    }
    have_frame_ = true;
    last_frame_ms_ = frame_end_ms;
    silence_ms_ = vad_speech ? 0 : silence_ms_ + duration_ms;
    if (silence_ms_ < kVadEndSilenceMs) return false;
    Reset();
    return true;
}

void VoicePlaybackEpochPolicy::Reset() {
    current_epoch_ = 0;
    interrupted_epoch_ = 0;
}

bool VoicePlaybackEpochPolicy::IsStale(uint32_t epoch) const {
    return (interrupted_epoch_ != 0 && epoch <= interrupted_epoch_) ||
           (current_epoch_ != 0 && epoch < current_epoch_);
}

bool VoicePlaybackEpochPolicy::AcceptStart(uint32_t epoch) {
    if (IsStale(epoch)) return false;
    current_epoch_ = epoch;
    return true;
}

bool VoicePlaybackEpochPolicy::AcceptAudioOrStop(uint32_t epoch) const {
    return !IsStale(epoch) && epoch == current_epoch_;
}

bool VoicePlaybackEpochPolicy::AcceptStop(uint32_t epoch) const {
    if (epoch == 0) {
        return !IsStale(current_epoch_);
    }
    return AcceptAudioOrStop(epoch);
}

void VoicePlaybackEpochPolicy::Interrupt() {
    interrupted_epoch_ = current_epoch_;
}

void VoiceBargeInPolicy::ClearEvidence() {
    armed_ = false;
    armed_headroom_ = false;
    have_frame_ = false;
    silence_ms_ = 0;
    speech_ms_ = 0;
    pre_onset_count_ = 0;
    ClearSpeechEvidence();
}

void VoiceBargeInPolicy::ClearSpeechEvidence() {
    early_duck_requested_ = false;
    stable_headroom_ms_ = 0;
    awaiting_post_echo_evidence_ = false;
    evidence_.fill({});
    evidence_index_ = 0;
}

VoiceBargeInPolicy::SpeechWindow VoiceBargeInPolicy::RecentSpeechEvidence(
    uint32_t frame_end_ms) const {
    SpeechWindow window;
    for (const auto& entry : evidence_) {
        if (entry.evidence_ms != 0 &&
            static_cast<int32_t>(frame_end_ms - entry.frame_end_ms) <
                static_cast<int32_t>(kSpeechConfirmMs)) {
            window.duration_ms += entry.evidence_ms;
            if (entry.residual == Residual::kNone) window.has_clear_frame = true;
            if (entry.strong_measured) window.has_strong_measurement = true;
            if (entry.residual != Residual::kDeep) window.non_deep_ms += entry.evidence_ms;
            if (entry.clarity != Clarity::kNone) window.clear_measured_ms += entry.evidence_ms;
            if (entry.clarity >= Clarity::kNearCandidate) {
                window.near_candidate_ms += entry.evidence_ms;
            }
            if (entry.clarity >= Clarity::kLowAttenuation) {
                window.low_attenuation_ms += entry.evidence_ms;
            }
        }
    }
    return window;
}

void VoiceBargeInPolicy::Reset() {
    playing_ = false;
    fired_ = false;
    stats_ = {};
    ClearEvidence();
}

void VoiceBargeInPolicy::StartPlayback(uint32_t timestamp_ms) {
    Reset();
    playing_ = true;
    playback_start_ms_ = timestamp_ms;
}

void VoiceBargeInPolicy::StopPlayback() {
    Reset();
}

uint32_t VoiceBargeInPolicy::CalculatePcmPower(const int16_t* samples, size_t count) {
    if (samples == nullptr || count == 0 || count > 16000) return 0;
    int64_t sum = 0;
    int64_t squares = 0;
    for (size_t i = 0; i < count; ++i) {
        const int64_t sample = samples[i];
        sum += sample;
        squares += sample * sample;
    }
    const int64_t n = static_cast<int64_t>(count);
    return static_cast<uint32_t>((squares - sum * sum / n) / n);
}

uint32_t VoiceBargeInPolicy::HeadroomEvidencePower(const int16_t* samples, size_t count,
                                                   uint32_t pcm_power, uint32_t input_power) {
    // A 50 Hz vibration reached both mics during playback pauses. The AFE
    // preserved it and VAD stayed positive across the confirmation window.
    constexpr size_t kStride = 16;  // 1 ms at 16 kHz
    constexpr int kWindow = 2 * kStride;
    if (!samples || count < 320 || count > 16000 || count % kStride != 0 ||
        pcm_power < kHeadroomQuietSpeechPower) return pcm_power;

    if (input_power) {
        const auto tone_power = ToneEvidencePower(samples, count, pcm_power,
                                                  input_power <= kHeadroomQuietInputPower);
        if (tone_power != pcm_power) return tone_power;
    }

    // A narrow 1.85 kHz residual survived the AFE on the Vol 90 count.
    // [2, -3, 2] has a zero at cos(w) = 3/4 and unity DC gain. Reserve
    // the test for attenuated frames within 3 dB of the loud-input gate.
    if (input_power >= kHeadroomLoudInputPower / 2 &&
        static_cast<uint64_t>(pcm_power) * kResidualPowerRatio <= input_power &&
        pcm_power >= EffectiveSpeechPower(kMinimumSpeechPower, true)) {
        int64_t sum = 0;
        int64_t squares = 0;
        for (size_t i = 2; i < count; ++i) {
            const int32_t y = 2 * (samples[i] + samples[i - 2]) - 3 * samples[i - 1];
            sum += y;
            squares += static_cast<int64_t>(y) * y;
        }
        const auto n = static_cast<int64_t>(count - 2);
        const int64_t residual = (squares - sum * sum / n) / n;
        // A lower harmonic can coexist with the resonance. At 16x attenuation
        // a further 3x loss puts the remainder in the deep residual range.
        // Keep strong independent speech at its original power.
        const bool mixed_ringing =
            static_cast<uint64_t>(pcm_power) * kMarginalResidualPowerRatio <= input_power &&
            residual < EffectiveSpeechPower(kStrongSpeechPower, true) && residual * 3 < pcm_power;
        if (residual * 8 < pcm_power || mixed_ringing) return static_cast<uint32_t>(residual);
    }

    // Compare 2 ms AC power with whole-frame power. Overlap by half a
    // window so a step at a boundary cannot hide the high-frequency energy.
    // Keep full credit for voiced harmonics and any independently audible
    // detail. Each window contributes N * sum(x^2) - sum(x)^2.
    const int64_t scale = kWindow * kWindow * (static_cast<int64_t>(count / kStride) - 1);
    const int64_t frame_energy = scale * pcm_power;
    // At 67 Hz, slope alone accounted for 6-9% of the frame power on COM6.
    // Extend the fit only for strong frames outside quiet playback pauses.
    const bool strong_input = input_power > kHeadroomQuietInputPower &&
        pcm_power >= EffectiveSpeechPower(kStrongSpeechPower, true);
    int64_t previous_sum = 0, previous_squares = 0, energy = 0;
    for (size_t i = 0; i < count; i += kStride) {
        int32_t sum = 0;
        int64_t squares = 0;
        for (size_t j = i; j < i + kStride; ++j) {
            const int32_t x = samples[j];
            sum += x;
            squares += x * x;
        }
        if (i) {
            const int64_t both = previous_sum + sum;
            energy += kWindow * (previous_squares + squares) - both * both;
            if (strong_input ? energy * 12 >= frame_energy : energy * 40 >= frame_energy * 3) {
                return pcm_power;
            }
        }
        previous_sum = sum;
        previous_squares = squares;
    }
    if (energy < scale * kHeadroomQuietSpeechPower) return static_cast<uint32_t>(energy / scale);
    if (!strong_input && energy * 20 >= frame_energy) return pcm_power;

    // Remove a local straight line to distinguish low-frequency slope
    // from speech harmonics.
    // The centered weights 2*j-(N-1) have squared norm N*(N*N-1)/3.
    constexpr int64_t kSlopeScale = (kWindow * kWindow - 1) / 3;
    // Even at full scale the moment is at most 2^24. The sum of 999
    // squared moments and the scaled window energy each fit in int64_t.
    int64_t detail = energy * kSlopeScale;
    for (size_t end = kWindow; end <= count; end += kStride) {
        int32_t moment = 0;
        for (int j = 0; j < kWindow; ++j) {
            moment += (2 * j - (kWindow - 1)) * samples[end - kWindow + j];
        }
        detail -= static_cast<int64_t>(moment) * moment;
    }
    const auto power = static_cast<uint32_t>(detail / (scale * kSlopeScale));
    if (strong_input && power < EffectiveSpeechPower(kMinimumSpeechPower, true) &&
        static_cast<uint64_t>(power) * 100 < pcm_power) return power;
    return power < kHeadroomSilencePower ? power : pcm_power;
}

bool VoiceBargeInPolicy::Observe(uint32_t frame_end_ms, uint32_t duration_ms,
                                 bool vad_valid, bool vad_speech, uint32_t pcm_power,
                                 uint32_t input_power, uint32_t& onset_ms, bool adc_headroom,
                                 bool gain_transition) {
    if (!playing_ || fired_) {
        return false;
    }
    // Compare modular device-clock differences so a millis rollover is harmless.
    if (!vad_valid || duration_ms == 0 || duration_ms > 120 ||
        static_cast<int32_t>(frame_end_ms - playback_start_ms_) <
            static_cast<int32_t>(duration_ms + kPlaybackGraceMs)) {
        ClearEvidence();
        return false;
    }
    if (have_frame_) {
        const int32_t delta = static_cast<int32_t>(frame_end_ms - last_frame_ms_);
        if (delta <= 0 ||
            delta > static_cast<int32_t>(duration_ms + kTimestampToleranceMs)) {
            ClearEvidence();
        }
    }
    have_frame_ = true;
    last_frame_ms_ = frame_end_ms;
    if (!vad_speech) {
        if (speech_ms_ != 0) pre_onset_count_ = 0;
        speech_ms_ = 0;
        ClearSpeechEvidence();
        silence_ms_ = std::min(kSilenceRearmMs, silence_ms_ + duration_ms);
        armed_ = silence_ms_ >= kSilenceRearmMs;
        // The frame completing the initial silence belongs exclusively to arming.
        if (armed_headroom_ && adc_headroom && !gain_transition &&
            ClassifyFrame(pcm_power, input_power, true).measured_clear(input_power)) {
            if (pre_onset_count_ > 0) {
                const auto last = pre_onset_[pre_onset_count_ - 1];
                // Power was measured over whole frames, so keep only a whole-frame suffix.
                pre_onset_count_ = last.duration_ms + duration_ms <= kMaxPreOnsetMs ? 1 : 0;
                if (pre_onset_count_) pre_onset_[0] = last;
            }
            pre_onset_[pre_onset_count_++] = {frame_end_ms, static_cast<uint8_t>(duration_ms)};
        } else {
            pre_onset_count_ = 0;
        }
        if (armed_) armed_headroom_ = true;
        return false;
    }
    stats_.vad_speech_ms += duration_ms;
    if (!adc_headroom || gain_transition) stable_headroom_ms_ = 0;
    const bool is_armed = armed_ || (adc_headroom && armed_headroom_);
    if (gain_transition) {
        early_duck_requested_ = false;
        stats_.transition_exempted_ms += duration_ms;
        silence_ms_ = 0;
        pre_onset_count_ = 0;
        if (!is_armed) {
            return false;
        }
        if (speech_ms_ == 0) {
            onset_ms_ = frame_end_ms - duration_ms;
        }
        speech_ms_ += duration_ms;
        evidence_[evidence_index_] = {frame_end_ms};
        evidence_index_ = (evidence_index_ + 1) % evidence_.size();
        return false;
    }

    const FrameEnergy energy = ClassifyFrame(pcm_power, input_power, adc_headroom, true);
    if (energy.quiet) stats_.quiet_rejected_ms += duration_ms;
    if (energy.echo) stats_.echo_rejected_ms += duration_ms;

    silence_ms_ = 0;
    if (!is_armed) {
        early_duck_requested_ = false;
        pre_onset_count_ = 0;
        return false;
    }
    const bool passed = energy.passed();
    if (speech_ms_ == 0 || (passed && RecentSpeechEvidence(frame_end_ms).duration_ms == 0)) {
        onset_ms_ = frame_end_ms - duration_ms;
    }
    // A delayed VAD edge can start with a quiet frame. Wait for independent clear
    // speech in this run before crediting either the prefix time or its energy.
    if (!adc_headroom) pre_onset_count_ = 0;
    if (pre_onset_count_ > 0 && energy.measured_clear(input_power)) {
        bool have_prefix = false;
        for (size_t i = 0; i < pre_onset_count_; ++i) {
            const auto& frame = pre_onset_[i];
            if (frame_end_ms - frame.frame_end_ms >= kSpeechConfirmMs) continue;
            if (!have_prefix) onset_ms_ = frame.frame_end_ms - frame.duration_ms;
            have_prefix = true;
            speech_ms_ += frame.duration_ms;
            evidence_[evidence_index_] = {frame.frame_end_ms, frame.duration_ms, Residual::kNone,
                                          Clarity::kMeasured};
            evidence_index_ = (evidence_index_ + 1) % evidence_.size();
        }
        pre_onset_count_ = 0;
    }
    speech_ms_ += duration_ms;
    if (adc_headroom) {
        stable_headroom_ms_ = std::min(kSpeechConfirmMs, stable_headroom_ms_ + duration_ms);
    }
    Clarity clarity = Clarity::kNone;
    if (energy.measured_clear(input_power)) {
        clarity = Clarity::kMeasured;
        if (adc_headroom && input_power >= kLoudInputPower &&
            input_power <= static_cast<uint64_t>(pcm_power) * 2) {
            clarity = Clarity::kLoudPeak;
        } else if (adc_headroom && input_power < kHeadroomLoudInputPower &&
                   input_power < static_cast<uint64_t>(pcm_power) * kEchoResidualRatio) {
            // Near the normal 24 dB floor the ratio can fall below 8x
            // during a playback pause. Require a tighter ratio within
            // 3 dB of that floor, while retaining quiet syllables as support.
            constexpr uint32_t floor = EffectiveSpeechPower(kMinimumSpeechPower, true);
            const uint64_t ratio = pcm_power < 2 * floor ? kHeadroomStrongNearRatio
                                                         : kResidualPowerRatio;
            const bool low_attenuation = pcm_power >= floor &&
                input_power < static_cast<uint64_t>(pcm_power) * ratio;
            clarity = low_attenuation ? Clarity::kLowAttenuation : Clarity::kNearCandidate;
            if (low_attenuation && pcm_power >= EffectiveSpeechPower(kStrongSpeechPower, true) &&
                input_power < static_cast<uint64_t>(pcm_power) * kHeadroomStrongNearRatio) {
                clarity = Clarity::kStrongNear;
            }
        }
    }
    // The next loudspeaker burst can mask the sixth 60 ms frame. Shorten
    // the sparse path only for adjacent low-loss frames, one within 6 dB.
    const auto& previous = evidence_[(evidence_index_ + evidence_.size() - 1) % evidence_.size()];
    const bool clear_pair = stable_headroom_ms_ >= kHeadroomPairConfirmMs &&
        previous.clarity >= Clarity::kLowAttenuation && clarity >= Clarity::kLowAttenuation &&
        (previous.clarity == Clarity::kStrongNear || clarity == Clarity::kStrongNear) &&
        previous.evidence_ms + duration_ms >= kNearCandidateMs;
    // Speech energy dips between syllables, and AEC/NS cut it further during playback,
    // so the energy gates need only part of the recent VAD run, not every frame.
    const auto residual = energy.deep_residual ? Residual::kDeep :
                          energy.loud_residual ? Residual::kLoud : Residual::kNone;
    const bool strong_measured = adc_headroom && clarity != Clarity::kNone &&
        pcm_power >= EffectiveSpeechPower(kStrongSpeechPower, true);
    evidence_[evidence_index_] = {frame_end_ms, static_cast<uint8_t>(passed ? duration_ms : 0),
                                  residual, clarity, strong_measured};
    evidence_index_ = (evidence_index_ + 1) % evidence_.size();
    const auto window = RecentSpeechEvidence(frame_end_ms);
    // A similar drop in both powers is not reliable evidence for the
    // early shortcut. Preserve soft syllables after a full VAD run.
    constexpr uint32_t normal_floor = EffectiveSpeechPower(kMinimumSpeechPower, true);
    const bool near_quiet_floor = input_power != 0 && input_power <= kHeadroomQuietInputPower &&
        (pcm_power < 2 * kHeadroomQuietSpeechPower ||
         (input_power < normal_floor && pcm_power < normal_floor && speech_ms_ < kSpeechConfirmMs));
    // Below the loud-input boundary ClassifyFrame already requires at
    // least 16x attenuation for a residual. Requiring 32x again here
    // lets a strong harmonic complete a short window on its own tail.
    const bool marginal_residual = energy.loud_residual && pcm_power >= kHeadroomQuietSpeechPower &&
        (input_power < kHeadroomLoudInputPower ||
         pcm_power < EffectiveSpeechPower(kStrongSpeechPower, true) ||
         static_cast<uint64_t>(pcm_power) * kEchoResidualRatio <= input_power);
    const bool unsupported_tail = window.low_attenuation_ms == 0 &&
                                  (near_quiet_floor || marginal_residual);
    // A single peak within 3 dB of a very loud input can promote unrelated
    // echo into a short confirmation. Its immediate decay is not a second syllable.
    const bool previous_peak = previous.clarity == Clarity::kLoudPeak;
    const bool isolated_peak = clarity == Clarity::kLoudPeak &&
        (!previous_peak || previous.evidence_ms + duration_ms < kNearCandidateMs);
    const bool peak_decay = previous_peak && input_power != 0 &&
        static_cast<uint64_t>(pcm_power) * kResidualPowerRatio <= input_power;
    if (!adc_headroom) {
        awaiting_post_echo_evidence_ = false;
    } else if ((isolated_peak || peak_decay) && window.low_attenuation_ms == 0 &&
               window.clear_measured_ms < kSpeechEvidenceMs &&
               window.duration_ms < kDeepResidualEvidenceMs) {
        awaiting_post_echo_evidence_ = true;
    } else if (passed) {
        // Four fading frames can pass the reduced floor during a pause.
        // Keep a weak syllable with less than 6 dB attenuation eligible
        // even when the preceding speech did not reach the strong floor.
        const bool weak_finish = pcm_power < normal_floor &&
            static_cast<uint64_t>(pcm_power) * kHeadroomStrongNearRatio <= input_power &&
            speech_ms_ < kSpeechConfirmMs && !window.has_strong_measurement;
        awaiting_post_echo_evidence_ = (unsupported_tail || weak_finish) &&
            window.non_deep_ms < kHeadroomResidualEvidenceMs &&
            window.duration_ms < kDeepResidualEvidenceMs;
    } else if (energy.echo || input_power >= kHeadroomEchoTailPower || unsupported_tail ||
               (input_power != 0 && pcm_power < kHeadroomSilencePower)) {
        awaiting_post_echo_evidence_ = true;
    }
    if (awaiting_post_echo_evidence_) {
        early_duck_requested_ = false;
        return false;
    }
    constexpr uint32_t kEarlyDuckClearMs = 60;
    early_duck_requested_ =
        !energy.echo && window.clear_measured_ms >= kEarlyDuckClearMs;
    // A single less attenuated syllable must not promote deep 24 dB echo
    // into the shorter window. Independent speech can still interrupt over it.
    const bool fast_clear = adc_headroom && speech_ms_ >= kHeadroomFastClearConfirmMs &&
                            window.clear_measured_ms >= kSpeechEvidenceMs;
    // Two separated syllables can survive AEC in a sustained VAD run. Require a
    // fresh second measurement, never a VAD-negative prefix or a quiet tail.
    const bool sparse_clear =
        (stable_headroom_ms_ >= kSpeechConfirmMs || clear_pair) && clarity >= Clarity::kNearCandidate &&
        window.near_candidate_ms >= kNearCandidateMs && window.near_candidate_ms > duration_ms &&
        window.low_attenuation_ms >= kLowAttenuationMs;
    const bool strong_headroom_clear =
        window.low_attenuation_ms != 0 || window.clear_measured_ms >= kNearCandidateMs;
    const uint32_t headroom_required_ms =
        (strong_headroom_clear || clarity != Clarity::kNone)
            ? kSpeechEvidenceMs
            : kHeadroomResidualEvidenceMs;
    const bool headroom_non_deep =
        adc_headroom && speech_ms_ >= kSpeechConfirmMs &&
        window.non_deep_ms >= headroom_required_ms &&
        (strong_headroom_clear || passed);
    const bool exclude_deep = fast_clear || sparse_clear || headroom_non_deep;
    const uint32_t normal_required_ms =
        window.has_clear_frame ? kSpeechEvidenceMs : kResidualEvidenceMs;
    const bool normal_pass = !adc_headroom && speech_ms_ >= kSpeechConfirmMs &&
                             window.non_deep_ms > 0 && window.duration_ms >= normal_required_ms;
    const bool full_deep =
        speech_ms_ >= kSpeechConfirmMs && window.duration_ms >= kDeepResidualEvidenceMs;
    if (!exclude_deep && !normal_pass && !full_deep) {
        return false;
    }
    uint32_t earliest_window_pass_ms = frame_end_ms;
    for (const auto& entry : evidence_) {
        if (entry.evidence_ms == 0 || (exclude_deep && entry.residual == Residual::kDeep) ||
            static_cast<int32_t>(frame_end_ms - entry.frame_end_ms) >=
                static_cast<int32_t>(kSpeechConfirmMs)) {
            continue;
        }
        const uint32_t pass_start_ms = entry.frame_end_ms - entry.evidence_ms;
        if (static_cast<int32_t>(earliest_window_pass_ms - pass_start_ms) > 0) {
            earliest_window_pass_ms = pass_start_ms;
        }
    }
    if (static_cast<int32_t>(earliest_window_pass_ms - onset_ms_) > 0) {
        onset_ms_ = earliest_window_pass_ms;
    }
    stats_.window_pass_ms = window.duration_ms;
    stats_.window_clear_ms = window.clear_measured_ms;
    stats_.window_low_loss_ms = window.low_attenuation_ms;
    fired_ = true;
    early_duck_requested_ = false;
    onset_ms = onset_ms_;
    return true;
}

}  // namespace rodakos
