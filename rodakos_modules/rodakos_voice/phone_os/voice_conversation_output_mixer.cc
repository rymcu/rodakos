#include "phone_os/voice_conversation_output_mixer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rodakos {
namespace {
constexpr uint32_t kMaxCounterSamples = 16000U * 60U;  // 60 s saturation cap
constexpr float kMinGainMatchSpeechRms = 184.0f;       // ~-45 dBFS
constexpr float kGainMatchClipPeak = 31000.0f;
constexpr float kMaxGainStepPerSample = 0.0005f;
}  // namespace

VoiceConversationOutputMixer::VoiceConversationOutputMixer() : VoiceConversationOutputMixer(Config{}) {}

VoiceConversationOutputMixer::VoiceConversationOutputMixer(const Config& config) : config_(config) {
    Reset(0, 0);
}

void VoiceConversationOutputMixer::SetEnabled(bool enabled) {
    if (config_.enabled == enabled) return;
    config_.enabled = enabled;
    if (!enabled) {
        TransitionToAfeProtected();
    }
}

void VoiceConversationOutputMixer::Reset(uint32_t generation, uint32_t stream_epoch) {
    generation_ = generation;
    stream_epoch_ = stream_epoch;
    raw_write_cursor_ = 0;
    afe_read_cursor_ = 0;
    alignment_valid_ = true;
    state_ = VoiceWidebandBypassState::kAfeProtected;
    crossfade_pos_ = 0;
    raw_mix_q15_ = 0;
    playback_pending_ = false;
    playback_active_ = false;
    adc_headroom_ = false;
    gain_settling_ = false;
    ref_valid_ = false;
    ref_quiet_ = false;
    last_ref_rms_ = 0.0f;
    ref_quiet_samples_ = 0;
    tail_elapsed_samples_ = 0;
    dc_prev_x_ = 0.0f;
    dc_prev_y_ = 0.0f;
    dc_initialized_ = false;
    gain_match_ = 1.0f;
    applied_gain_ = 1.0f;
    ring_high_watermark_ = 0;
    ring_overruns_ = 0;
    fallback_frames_ = 0;
    clip_samples_ = 0;
    source_switch_count_ = 0;
    raw_active_frames_ = 0;
    afe_protected_frames_ = 0;
    protected_bits_.fill(0xFFU);
}

void VoiceConversationOutputMixer::InvalidateContinuity() {
    alignment_valid_ = false;
    TransitionToAfeProtected();
    tail_elapsed_samples_ = 0;
    ref_quiet_samples_ = 0;
    ref_quiet_ = false;
    dc_initialized_ = false;
    dc_prev_x_ = 0.0f;
    dc_prev_y_ = 0.0f;
    gain_match_ = 1.0f;
    applied_gain_ = 1.0f;
}

void VoiceConversationOutputMixer::SetPlaybackPending(bool pending) {
    playback_pending_ = pending;
    if (pending) {
        tail_elapsed_samples_ = 0;
        ref_quiet_samples_ = 0;
        TransitionToAfeProtected();
    }
}

void VoiceConversationOutputMixer::SetPlaybackActive(bool active) {
    playback_active_ = active;
    if (active) {
        tail_elapsed_samples_ = 0;
        ref_quiet_samples_ = 0;
        TransitionToAfeProtected();
    }
}

void VoiceConversationOutputMixer::SetProtectedBit(size_t slot, bool value) {
    const size_t byte_idx = slot >> 3;
    const uint8_t mask = static_cast<uint8_t>(1U << (slot & 7U));
    if (value) {
        protected_bits_[byte_idx] |= mask;
    } else {
        protected_bits_[byte_idx] &= static_cast<uint8_t>(~mask);
    }
}

bool VoiceConversationOutputMixer::GetProtectedBit(size_t slot) const {
    const size_t byte_idx = slot >> 3;
    const uint8_t mask = static_cast<uint8_t>(1U << (slot & 7U));
    return (protected_bits_[byte_idx] & mask) != 0;
}

void VoiceConversationOutputMixer::TransitionToAfeProtected() {
    if (state_ == VoiceWidebandBypassState::kFadeToRaw ||
        state_ == VoiceWidebandBypassState::kRawActive) {
        ++source_switch_count_;
    }
    state_ = VoiceWidebandBypassState::kAfeProtected;
    crossfade_pos_ = 0;
    raw_mix_q15_ = 0;
}

int16_t VoiceConversationOutputMixer::ClampSample(float value) {
    if (value > 32767.0f) {
        ++clip_samples_;
        return 32767;
    }
    if (value < -32768.0f) {
        ++clip_samples_;
        return -32768;
    }
    return static_cast<int16_t>(std::lrintf(value));
}

void VoiceConversationOutputMixer::PushRaw(const int16_t* raw_samples, const int16_t* ref_samples,
                                           size_t count, const CaptureState& state) {
    if (raw_samples == nullptr || count == 0) return;

    playback_pending_ = state.playback_pending;
    playback_active_ = state.playback_active;
    adc_headroom_ = state.adc_headroom;
    gain_settling_ = state.gain_settling;

    if (ref_samples != nullptr) {
        ref_valid_ = true;
        double sum = 0.0;
        for (size_t i = 0; i < count; ++i) {
            sum += static_cast<double>(ref_samples[i]);
        }
        const double mean = sum / static_cast<double>(count);
        double sq = 0.0;
        for (size_t i = 0; i < count; ++i) {
            const double ac = static_cast<double>(ref_samples[i]) - mean;
            sq += ac * ac;
        }
        last_ref_rms_ = static_cast<float>(std::sqrt(sq / static_cast<double>(count)));
        if (ref_quiet_) {
            if (last_ref_rms_ >= config_.ref_quiet_exit_rms) {
                ref_quiet_ = false;
            }
        } else {
            if (last_ref_rms_ <= config_.ref_quiet_enter_rms) {
                ref_quiet_ = true;
            }
        }
    } else {
        ref_valid_ = false;
        ref_quiet_ = false;
        last_ref_rms_ = 32768.0f;
    }

    const bool playback_busy = state.playback_pending || state.playback_active;
    if (playback_busy) {
        tail_elapsed_samples_ = 0;
        ref_quiet_samples_ = 0;
        TransitionToAfeProtected();
    } else {
        tail_elapsed_samples_ = static_cast<uint32_t>(
            std::min<uint64_t>(kMaxCounterSamples, tail_elapsed_samples_ + count));
        if (ref_valid_ && ref_quiet_) {
            ref_quiet_samples_ = static_cast<uint32_t>(
                std::min<uint64_t>(kMaxCounterSamples, ref_quiet_samples_ + count));
        } else {
            ref_quiet_samples_ = 0;
            TransitionToAfeProtected();
        }
    }

    const bool sample_protected =
        playback_busy || state.gain_settling || !ref_valid_ || !ref_quiet_;

    const float r = config_.dc_blocker_r;
    const float norm = 0.5f * (1.0f + r);
    if (!dc_initialized_) {
        dc_prev_x_ = static_cast<float>(raw_samples[0]);
        dc_prev_y_ = 0.0f;
        dc_initialized_ = true;
    }

    for (size_t i = 0; i < count; ++i) {
        const float x = static_cast<float>(raw_samples[i]);
        const float y = norm * (x - dc_prev_x_) + r * dc_prev_y_;
        dc_prev_x_ = x;
        dc_prev_y_ = y;
        const size_t slot = static_cast<size_t>(raw_write_cursor_ & kRingMask);
        raw_ring_[slot] = ClampSample(y);
        SetProtectedBit(slot, sample_protected);
        ++raw_write_cursor_;
    }

    if (raw_write_cursor_ >= afe_read_cursor_) {
        const uint64_t buffered = raw_write_cursor_ - afe_read_cursor_;
        if (buffered > kRingCapacity) {
            ++ring_overruns_;
        }
        ring_high_watermark_ = std::max<uint32_t>(
            ring_high_watermark_, static_cast<uint32_t>(std::min<uint64_t>(buffered, kRingCapacity)));
    }
}

bool VoiceConversationOutputMixer::Process(const int16_t* afe_samples, size_t count,
                                           bool vad_valid, bool vad_speech,
                                           int16_t* output, size_t capacity) {
    if (afe_samples == nullptr || output == nullptr || count == 0 || capacity < count) {
        return false;
    }

    const uint64_t afe_start = afe_read_cursor_;
    afe_read_cursor_ += count;

    const auto emit_afe_only = [&](bool count_fallback) {
        if (count_fallback) ++fallback_frames_;
        ++afe_protected_frames_;
        raw_mix_q15_ = 0;
        if (output != afe_samples) {
            std::memcpy(output, afe_samples, count * sizeof(int16_t));
        }
    };

    if (!config_.enabled) {
        TransitionToAfeProtected();
        emit_afe_only(false);
        return true;
    }

    if (!alignment_valid_ || afe_start < config_.alignment_delay_samples) {
        TransitionToAfeProtected();
        emit_afe_only(!alignment_valid_);
        return true;
    }

    const uint64_t raw_start = afe_start - config_.alignment_delay_samples;
    const uint64_t raw_end = raw_start + count;
    if (raw_end > raw_write_cursor_ || (raw_write_cursor_ - raw_start) > kRingCapacity) {
        TransitionToAfeProtected();
        emit_afe_only(true);
        return true;
    }

    bool window_protected = false;
    for (size_t i = 0; i < count; ++i) {
        const size_t slot = static_cast<size_t>((raw_start + i) & kRingMask);
        if (GetProtectedBit(slot)) {
            window_protected = true;
            break;
        }
    }

    const bool live_inhibited = playback_pending_ || playback_active_ || !ref_valid_ || !ref_quiet_;
    if (live_inhibited || window_protected) {
        TransitionToAfeProtected();
        emit_afe_only(false);
        return true;
    }

    const bool tail_ready = tail_elapsed_samples_ >= config_.tail_hold_samples &&
                            ref_quiet_samples_ >= config_.ref_quiet_min_samples;

    if (state_ == VoiceWidebandBypassState::kAfeProtected) {
        state_ = VoiceWidebandBypassState::kTailHold;
    }
    if (state_ == VoiceWidebandBypassState::kTailHold && tail_ready && !gain_settling_) {
        state_ = VoiceWidebandBypassState::kFadeToRaw;
        crossfade_pos_ = 0;
        ++source_switch_count_;
    }

    // Update bounded gain match only on verified quiet non-playback speech without clipping.
    if (vad_valid && vad_speech && !gain_settling_) {
        double afe_sq = 0.0;
        double raw_sq = 0.0;
        float max_abs = 0.0f;
        for (size_t i = 0; i < count; ++i) {
            const float a = static_cast<float>(afe_samples[i]);
            const float r = static_cast<float>(raw_ring_[static_cast<size_t>((raw_start + i) & kRingMask)]);
            afe_sq += static_cast<double>(a) * a;
            raw_sq += static_cast<double>(r) * r;
            max_abs = std::max(max_abs, std::max(std::fabs(a), std::fabs(r)));
        }
        const float afe_rms = static_cast<float>(std::sqrt(afe_sq / static_cast<double>(count)));
        const float raw_rms = static_cast<float>(std::sqrt(raw_sq / static_cast<double>(count)));
        if (afe_rms >= kMinGainMatchSpeechRms && raw_rms >= kMinGainMatchSpeechRms &&
            max_abs < kGainMatchClipPeak) {
            const float ratio = std::clamp(afe_rms / raw_rms,
                                           config_.min_gain_match, config_.max_gain_match);
            gain_match_ += config_.gain_smooth_alpha * (ratio - gain_match_);
        }
    }

    if (state_ == VoiceWidebandBypassState::kAfeProtected ||
        state_ == VoiceWidebandBypassState::kTailHold) {
        emit_afe_only(false);
        return true;
    }

    ++raw_active_frames_;
    const uint32_t fade_len = std::max<uint32_t>(1U, config_.crossfade_samples);
    float last_w = 1.0f;
    for (size_t i = 0; i < count; ++i) {
        const float diff = gain_match_ - applied_gain_;
        if (diff > kMaxGainStepPerSample) {
            applied_gain_ += kMaxGainStepPerSample;
        } else if (diff < -kMaxGainStepPerSample) {
            applied_gain_ -= kMaxGainStepPerSample;
        } else {
            applied_gain_ = gain_match_;
        }

        const size_t slot = static_cast<size_t>((raw_start + i) & kRingMask);
        const float raw_val = static_cast<float>(raw_ring_[slot]) * applied_gain_;
        if (state_ == VoiceWidebandBypassState::kFadeToRaw) {
            const float w = std::min(1.0f, static_cast<float>(crossfade_pos_ + 1U) /
                                               static_cast<float>(fade_len));
            last_w = w;
            const float mixed = (1.0f - w) * static_cast<float>(afe_samples[i]) + w * raw_val;
            output[i] = ClampSample(mixed);
            ++crossfade_pos_;
            if (crossfade_pos_ >= fade_len) {
                state_ = VoiceWidebandBypassState::kRawActive;
            }
        } else {
            last_w = 1.0f;
            output[i] = ClampSample(raw_val);
        }
    }
    raw_mix_q15_ = static_cast<uint16_t>(std::lrintf(last_w * 32767.0f));
    return true;
}

VoiceConversationOutputMixer::Stats VoiceConversationOutputMixer::GetStats() const {
    Stats stats{};
    stats.generation = generation_;
    stats.stream_epoch = stream_epoch_;
    stats.raw_sample_cursor = raw_write_cursor_;
    stats.afe_sample_cursor = afe_read_cursor_;
    stats.alignment_delay_samples = config_.alignment_delay_samples;
    stats.alignment_valid = alignment_valid_;
    stats.ring_high_watermark = ring_high_watermark_;
    stats.ring_overruns = ring_overruns_;
    stats.fallback_frames = fallback_frames_;
    stats.state = state_;
    stats.raw_mix_q15 = raw_mix_q15_;
    stats.reference_rms_dbfs =
        last_ref_rms_ > 0.0f ? 20.0f * std::log10(last_ref_rms_ / 32768.0f) : -100.0f;
    stats.reference_quiet_ms = ref_quiet_samples_ / 16U;
    stats.tail_remaining_ms =
        tail_elapsed_samples_ >= config_.tail_hold_samples
            ? 0U
            : (config_.tail_hold_samples - tail_elapsed_samples_ + 15U) / 16U;
    stats.gain_match_db = 20.0f * std::log10(std::max(0.01f, applied_gain_));
    stats.clip_samples = clip_samples_;
    stats.source_switch_count = source_switch_count_;
    stats.raw_active_frames = raw_active_frames_;
    stats.afe_protected_frames = afe_protected_frames_;
    return stats;
}

}  // namespace rodakos
