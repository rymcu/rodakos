#include "phone_os/voice_wake_evaluator.h"

#include "phone_os/voice_diagnostic_audio_buffer.h"

#include <algorithm>
#include <climits>
#include <cmath>

namespace rodakos {
namespace {
constexpr size_t kMaxContinuousRepeats = 32;
constexpr size_t kMinContinuousStrideMs = 1000;
constexpr size_t kMaxContinuousStrideMs = 10000;
constexpr size_t kMaxContinuousSpanMs = 60000;

bool ParseLeadSpec(const std::string& token, size_t max_lead_ms, size_t& lead_ms,
                   size_t& repeats, size_t& repeat_stride_ms) {
    repeats = 1;
    repeat_stride_ms = 0;
    const size_t x_pos = token.find('x');
    if (x_pos == std::string::npos) {
        return VoiceDiagnosticAudioBuffer::ParseCount(token, lead_ms) && lead_ms <= max_lead_ms;
    }
    const size_t at_pos = token.find('@', x_pos + 1);
    if (at_pos == std::string::npos) {
        return false;
    }
    if (!VoiceDiagnosticAudioBuffer::ParseCount(token.substr(0, x_pos), lead_ms) ||
        !VoiceDiagnosticAudioBuffer::ParseCount(token.substr(x_pos + 1, at_pos - x_pos - 1),
                                                repeats) ||
        !VoiceDiagnosticAudioBuffer::ParseCount(token.substr(at_pos + 1), repeat_stride_ms)) {
        return false;
    }
    if (lead_ms > max_lead_ms || repeats < 2 || repeats > kMaxContinuousRepeats ||
        repeat_stride_ms < kMinContinuousStrideMs ||
        repeat_stride_ms > kMaxContinuousStrideMs) {
        return false;
    }
    return lead_ms + (repeats - 1) * repeat_stride_ms <= kMaxContinuousSpanMs;
}
}  // namespace

bool VoiceWakeEvaluator::ParseArguments(const std::string& raw_arguments, size_t max_lead_ms,
                                        Config& config, const char*& reject_reason) {
    config = {};
    reject_reason = nullptr;
    // A leading '+' routes the clip through the wake AEC/AGC frontend instead of straight
    // to MultiNet, so the same clips measure both paths. A following `~<db>~` adds the live
    // microphone to the injected clip at that gain, so the real speaker echo picked up while
    // `wake_echo` plays reaches both paths.
    std::string arguments = raw_arguments;
    config.through_frontend = !arguments.empty() && arguments.front() == '+';
    if (config.through_frontend) arguments.erase(0, 1);

    if (!arguments.empty() && arguments.front() == '~') {
        const size_t close = arguments.find('~', 1);
        const std::string gain =
            close == std::string::npos ? std::string() : arguments.substr(1, close - 1);
        const bool negative = !gain.empty() && gain.front() == '-';
        size_t magnitude = 0;
        if (close == std::string::npos ||
            !VoiceDiagnosticAudioBuffer::ParseCount(negative ? gain.substr(1) : gain, magnitude) ||
            magnitude > 30) {
            reject_reason = "invalid echo gain";
            return false;
        }
        config.mix_echo = true;
        config.echo_gain_db =
            negative ? -static_cast<int>(magnitude) : static_cast<int>(magnitude);
        // Above +24 dB the Q12 factor exceeds what the int16 echo mix was sized for.
        if (config.echo_gain_db > 24) {
            reject_reason = "echo gain above 24 dB";
            return false;
        }
        config.echo_q12 = static_cast<int32_t>(
            std::lround(4096.0 * std::pow(10.0, config.echo_gain_db / 20.0)));
        arguments.erase(0, close + 1);
    }

    const size_t first = arguments.find(' ');
    const size_t second = first == std::string::npos ? first : arguments.find(' ', first + 1);
    size_t threshold_permille = 0;
    size_t lead_ms = 0;
    size_t repeats = 1;
    size_t repeat_stride_ms = 0;
    if (first == std::string::npos ||
        !VoiceDiagnosticAudioBuffer::ParseCount(arguments.substr(0, first), threshold_permille) ||
        !ParseLeadSpec(arguments.substr(first + 1, second == std::string::npos
                                                       ? std::string::npos
                                                       : second - first - 1),
                       max_lead_ms, lead_ms, repeats, repeat_stride_ms) ||
        threshold_permille == 0 || threshold_permille > 999) {
        reject_reason = "invalid arguments";
        return false;
    }

    const std::string command =
        second == std::string::npos ? std::string() : arguments.substr(second + 1);
    if (command.size() > 128) {
        reject_reason = "command too long";
        return false;
    }

    config.threshold_permille = static_cast<unsigned>(threshold_permille);
    config.lead_ms = lead_ms;
    config.repeats = repeats;
    config.repeat_stride_ms = repeat_stride_ms;
    config.command = command;
    return true;
}

void VoiceWakeEvaluator::Begin(const Config& config, bool command_override, uint32_t sample_rate) {
    active_ = true;
    ++epoch_;
    through_frontend_ = config.through_frontend;
    echo_q12_ = config.echo_q12;
    summary_ = {};
    summary_.command_override = command_override;
    summary_.threshold_permille = config.threshold_permille;
    lead_samples_ = config.lead_ms * (sample_rate / 1000);
    repeats_ = std::max<size_t>(1, config.repeats);
    repeat_stride_samples_ = config.repeat_stride_ms * (sample_rate / 1000);
    next_onset_index_ = 0;
    dither_ = 0x2545F491U;
}

void VoiceWakeEvaluator::ObserveTdm(const std::vector<int16_t>& samples) {
    // Count physical samples before any USB injection, using the same limit
    // as analyze_aec_diagnostics.py. MIC3 is the second TDM slot.
    const auto clipped = [](int16_t v) { return v >= 32760 || v <= -32760; };
    for (size_t i = 0; i + 3 < samples.size(); i += 4) {
        ++summary_.input_samples;
        summary_.mic1_clips += clipped(samples[i]);
        summary_.reference_clips += clipped(samples[i + 1]);
        summary_.mic2_clips += clipped(samples[i + 2]);
    }
}

void VoiceWakeEvaluator::FillSamples(const VoiceDiagnosticAudioBuffer& audio,
                                     std::vector<int16_t>& samples) {
    const size_t lead = lead_samples_;
    const int16_t* const clip = audio.data();
    const size_t clip_samples = audio.sample_count();
    for (auto& sample : samples) {
        const size_t position = summary_.fed_samples++;
        bool use_clip = false;
        size_t clip_offset = 0;
        if (position >= lead) {
            const size_t rel = position - lead;
            if (repeats_ <= 1 || repeat_stride_samples_ == 0) {
                if (rel < clip_samples) {
                    use_clip = true;
                    clip_offset = rel;
                }
            } else {
                const size_t idx = rel / repeat_stride_samples_;
                const size_t rem = rel % repeat_stride_samples_;
                if (idx < repeats_ && rem < clip_samples) {
                    use_clip = true;
                    clip_offset = rem;
                }
            }
        }
        if (use_clip) {
            sample = clip[clip_offset];
        } else {
            // Digital silence is not a microphone signal; keep a few LSBs of noise.
            dither_ = dither_ * 1664525U + 1013904223U;
            sample = static_cast<int16_t>(static_cast<int32_t>(dither_ >> 28) - 8);
        }
    }
}

bool VoiceWakeEvaluator::TakePendingOnset(size_t max_sample, size_t& index, size_t& onset_sample) {
    if (!active_ || next_onset_index_ >= repeats_) {
        return false;
    }
    const size_t expected =
        lead_samples_ + (repeats_ > 1 ? next_onset_index_ * repeat_stride_samples_ : 0);
    if (max_sample <= expected) {
        return false;
    }
    index = next_onset_index_++;
    onset_sample = expected;
    return true;
}

void VoiceWakeEvaluator::MixEcho(std::vector<int16_t>& samples,
                                 const std::vector<int16_t>& live) const {
    if (echo_q12_ == 0) return;
    const size_t count = std::min(samples.size(), live.size());
    for (size_t i = 0; i < count; ++i) {
        const int64_t echo = (static_cast<int64_t>(live[i]) * echo_q12_) >> 12;
        samples[i] = static_cast<int16_t>(
            std::clamp<int64_t>(samples[i] + echo, INT16_MIN, INT16_MAX));
    }
}

VoiceWakeEvaluator::Summary VoiceWakeEvaluator::End() {
    active_ = false;
    ++epoch_;
    through_frontend_ = false;
    echo_q12_ = 0;
    return summary_;
}

}  // namespace rodakos
