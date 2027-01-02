#pragma once

#include <cstdint>

namespace rodakos {

inline constexpr int kMinConversationDuckVolume = 60;
inline constexpr int kHighVolumeConditioningStart = 85;

// Maps a user volume (0-100) to the esp_codec_dev volume that produces this project's output curve.
int AudioCodecVolumeForUserVolume(int volume);

// Off clears the envelope at an ownership or reply boundary. Release is
// the smooth return to unity within an uninterrupted reply.
enum class PlaybackDuck : uint8_t { kOff, kRelease, kMinus6Db, kMinus9Db };

class AudioCodecOutput {
public:
    AudioCodecOutput() = default;
    ~AudioCodecOutput();
    AudioCodecOutput(const AudioCodecOutput&) = delete;
    AudioCodecOutput& operator=(const AudioCodecOutput&) = delete;

    bool Init();
    void Deinit();

    bool Open(uint32_t sample_rate, uint16_t channels, uint16_t bits_per_sample, int volume);
    void Close();
    bool Write(const void* data, int bytes, PlaybackDuck duck = PlaybackDuck::kOff,
               bool* attenuated = nullptr);
    bool SetVolume(int volume);

    bool IsReady() const { return initialized_; }
    bool IsOpen() const { return codec_open_; }
    bool HasFrameBuffer() const { return frame_buffer_ != nullptr; }
    void ReleaseIdleFrameBuffer();

private:
    struct BiquadCoeffs {
        float b0 = 1.0f;
        float b1 = 0.0f;
        float b2 = 0.0f;
        float a1 = 0.0f;
        float a2 = 0.0f;
    };

    struct BiquadState {
        float z1 = 0.0f;
        float z2 = 0.0f;
    };

    bool MatchesOpenFormat(uint32_t sample_rate, uint16_t channels, uint16_t bits_per_sample) const;
    void UpdateConditioningForVolume(int volume);
    void ResetConditioningState();
    void ClearOpenFormat();

    bool initialized_ = false;
    bool codec_open_ = false;
    bool duck_eligible_ = false;
    bool conditioning_active_ = false;
    uint32_t sample_rate_ = 0;
    uint16_t channels_ = 0;
    uint16_t bits_per_sample_ = 0;
    BiquadCoeffs stage1_coeffs_{};
    BiquadCoeffs stage2_coeffs_{};
    BiquadCoeffs stage3_coeffs_{};
    BiquadState stage1_state_[2]{};
    BiquadState stage2_state_[2]{};
    BiquadState stage3_state_[2]{};
    float limiter_threshold_ = 32767.0f;
    float limiter_attack_coeff_ = 0.0f;
    float limiter_release_coeff_ = 0.0f;
    float limiter_gain_ = 1.0f;
    void* dac_handle_ = nullptr;
    // PSRAM staging for the codec's four-slot frame; kept until Deinit.
    struct FrameBuffer;
    FrameBuffer* frame_buffer_ = nullptr;
};

}  // namespace rodakos
