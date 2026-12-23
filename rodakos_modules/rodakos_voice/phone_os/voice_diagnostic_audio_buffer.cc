#include "phone_os/voice_diagnostic_audio_buffer.h"

#include <esp_heap_caps.h>

namespace rodakos {
namespace {

int DiagnosticHexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

}  // namespace

VoiceDiagnosticAudioBuffer::~VoiceDiagnosticAudioBuffer() {
    Clear();
}

bool VoiceDiagnosticAudioBuffer::ParseCount(const std::string& text, size_t& value) {
    if (text.empty()) return false;
    value = 0;
    for (char c : text) {
        if (c < '0' || c > '9' || value > 160000) return false;
        value = value * 10 + static_cast<size_t>(c - '0');
    }
    return value <= 160000;
}

void VoiceDiagnosticAudioBuffer::Clear() {
    heap_caps_free(samples_);
    samples_ = nullptr;
    sample_count_ = 0;
    loaded_ = 0;
    position_ = 0;
    active_ = false;
}

bool VoiceDiagnosticAudioBuffer::LoadCommand(const std::string& command) {
    if (command == "audio_clear") {
        heap_caps_free(samples_);
        samples_ = nullptr;
        sample_count_ = loaded_ = position_ = 0;
        return true;
    }
    if (command.rfind("audio_begin ", 0) == 0) {
        size_t count = 0;
        if (ParseCount(command.substr(12), count) && count > 0) {
            auto* replacement = static_cast<int16_t*>(heap_caps_malloc(
                count * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (replacement != nullptr) {
                heap_caps_free(samples_);
                samples_ = replacement;
                sample_count_ = count;
                loaded_ = 0;
                position_ = active_ ? count : 0;
                return true;
            }
        }
        return false;
    }
    if (command.rfind("audio_chunk ", 0) == 0) {
        const size_t separator = command.find(' ', 12);
        size_t offset = 0;
        if (separator != std::string::npos &&
            ParseCount(command.substr(12, separator - 12), offset)) {
            const size_t hex_length = command.size() - separator - 1;
            const size_t count = hex_length / 4;
            bool valid = samples_ != nullptr && offset == loaded_ &&
                         hex_length > 0 && hex_length <= 1024 && hex_length % 4 == 0 &&
                         count <= sample_count_ - loaded_;
            for (size_t i = separator + 1; valid && i < command.size(); ++i) {
                valid = DiagnosticHexDigit(command[i]) >= 0;
            }
            if (valid) {
                for (size_t i = 0; i < count; ++i) {
                    const size_t p = separator + 1 + i * 4;
                    const uint16_t sample = static_cast<uint16_t>(
                        (DiagnosticHexDigit(command[p]) << 4) |
                        DiagnosticHexDigit(command[p + 1]) |
                        (DiagnosticHexDigit(command[p + 2]) << 12) |
                        (DiagnosticHexDigit(command[p + 3]) << 8));
                    samples_[offset + i] = static_cast<int16_t>(sample);
                }
                loaded_ += count;
                return true;
            }
        }
    }
    return false;
}

void VoiceDiagnosticAudioBuffer::ArmPlayback() {
    position_ = 0;
    active_ = samples_ != nullptr;
}

void VoiceDiagnosticAudioBuffer::StartPlayback() {
    position_ = 0;
    active_ = true;
}

void VoiceDiagnosticAudioBuffer::StopPlayback() {
    active_ = false;
    position_ = 0;
}

void VoiceDiagnosticAudioBuffer::ReplacePlaybackSamples(std::vector<int16_t>& samples) {
    if (!active_) return;
    const bool ready = HasLoadedClip();
    for (auto& sample : samples) {
        sample = (ready && position_ < sample_count_) ? samples_[position_++] : 0;
    }
}

}  // namespace rodakos
