#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rodakos {

// On-demand PSRAM buffer for USB-injected diagnostic PCM clips and replay cursors.
// Caller must hold VoiceAudioFrontend's mutex around all operations.
class VoiceDiagnosticAudioBuffer {
public:
    VoiceDiagnosticAudioBuffer() = default;
    ~VoiceDiagnosticAudioBuffer();

    VoiceDiagnosticAudioBuffer(const VoiceDiagnosticAudioBuffer&) = delete;
    VoiceDiagnosticAudioBuffer& operator=(const VoiceDiagnosticAudioBuffer&) = delete;

    static bool ParseCount(const std::string& text, size_t& value);

    bool LoadCommand(const std::string& command);
    void Clear();

    void ArmPlayback();
    void StartPlayback();
    void StopPlayback();
    void ReplacePlaybackSamples(std::vector<int16_t>& samples);

    bool active() const { return active_; }
    bool IsComplete() const { return sample_count_ == loaded_; }
    bool HasLoadedClip() const {
        return samples_ != nullptr && sample_count_ > 0 && sample_count_ == loaded_;
    }
    bool CanReplay() const { return HasLoadedClip() && (!active_ || position_ >= sample_count_); }
    bool IsIdleOrAtEnd() const { return !active_ || position_ >= sample_count_; }
    size_t sample_count() const { return sample_count_; }
    const int16_t* data() const { return samples_; }

private:
    int16_t* samples_ = nullptr;
    size_t sample_count_ = 0;
    size_t loaded_ = 0;
    size_t position_ = 0;
    bool active_ = false;
};

}  // namespace rodakos
