#include "phone_os/voice_wake_evaluator.h"

#include "phone_os/voice_diagnostic_audio_buffer.h"

#include <algorithm>
#include <climits>
#include <cmath>

namespace rodakos {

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
    if (first == std::string::npos ||
        !VoiceDiagnosticAudioBuffer::ParseCount(arguments.substr(0, first), threshold_permille) ||
        !VoiceDiagnosticAudioBuffer::ParseCount(
            arguments.substr(first + 1, second == std::string::npos
                                            ? std::string::npos
                                            : second - first - 1),
            lead_ms) ||
        threshold_permille == 0 || threshold_permille > 999 || lead_ms > max_lead_ms) {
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
    config.command = command;
    return true;
}

void VoiceWakeEvaluator::Begin(const Config& config, bool command_override, uint32_t sample_rate) {
    active_ = true;
    ++epoch_;
    through_frontend_ = config.through_frontend;
    echo_q12_ = config.echo_q12;
    command_override_ = command_override;
    threshold_permille_ = config.threshold_permille;
    lead_samples_ = config.lead_ms * (sample_rate / 1000);
    fed_samples_ = 0;
    detections_ = 0;
    timeouts_ = 0;
    dither_ = 0x2545F491U;
}

void VoiceWakeEvaluator::FillSamples(const VoiceDiagnosticAudioBuffer& audio,
                                     std::vector<int16_t>& samples) {
    const size_t lead = lead_samples_;
    const int16_t* const clip = audio.data();
    const size_t clip_samples = audio.sample_count();
    for (auto& sample : samples) {
        const size_t position = fed_samples_++;
        if (position >= lead && position - lead < clip_samples) {
            sample = clip[position - lead];
        } else {
            // Digital silence is not a microphone signal; keep a few LSBs of noise.
            dither_ = dither_ * 1664525U + 1013904223U;
            sample = static_cast<int16_t>(static_cast<int32_t>(dither_ >> 28) - 8);
        }
    }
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
    Summary summary;
    summary.command_override = command_override_;
    summary.threshold_permille = threshold_permille_;
    summary.fed_samples = fed_samples_;
    summary.detections = detections_;
    summary.timeouts = timeouts_;
    active_ = false;
    ++epoch_;
    through_frontend_ = false;
    echo_q12_ = 0;
    command_override_ = false;
    return summary;
}

}  // namespace rodakos
