#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace rodakos {

struct VoiceRecorderConfig {
    int sample_rate = 16000;
    int channels = 1;
    int bits_per_sample = 16;
    int frame_duration_ms = 20;
};

struct VoicePcmFrame {
    VoiceRecorderConfig config;
    uint32_t timestamp_ms = 0;
    std::vector<int16_t> samples;
    bool vad_valid = false;
    bool vad_speech = false;
    // Peak microphone power before echo cancellation over this frame; 0 means unknown.
    uint32_t input_power = 0;
    // Some input in this frame was captured at the reduced 24 dB microphone gain.
    bool adc_headroom = false;
    // Frame spans a 30<->24 dB analog gain step or RX DMA settling window; upstream
    // PCM/VAD continues normally, while local barge-in confirmation is exempted.
    bool gain_transition = false;
    // Decision evidence derived strictly from unmodified AFE PCM, isolated from
    // wideband non-playback uplink PCM so #110 barge-in and VAD thresholds stay invariant.
    bool afe_decision_evidence_valid = false;
    uint32_t afe_pcm_power = 0;
    uint32_t afe_headroom_evidence_power = 0;
};

class VoiceRecorderService {
public:
    virtual ~VoiceRecorderService() = default;

    virtual bool Init() = 0;
    virtual void Deinit() = 0;
    virtual bool Start(const VoiceRecorderConfig& config) = 0;
    virtual void Stop() = 0;
    virtual bool IsRunning() const = 0;
    virtual bool PopFrame(VoicePcmFrame& frame) = 0;
    virtual void SetPlaybackActive(bool active) { (void)active; }
    // Pre-playback wideband inhibit: set before the first downlink frame hits the DAC
    // (output.start / PlaybackTask open-write / wake chime) without altering #110
    // SetPlaybackActive semantics.
    virtual void SetPlaybackOutputPending(bool pending) { (void)pending; }
    virtual bool PlaybackDuckRequested() const { return false; }
    virtual uint32_t PlaybackDuckRevocationEpoch() const { return 0; }
    virtual const char* name() const = 0;
    virtual const char* last_error() const = 0;
};

class NoopVoiceRecorderService final : public VoiceRecorderService {
public:
    bool Init() override;
    void Deinit() override;
    bool Start(const VoiceRecorderConfig& config) override;
    void Stop() override;
    bool IsRunning() const override;
    bool PopFrame(VoicePcmFrame& frame) override;
    const char* name() const override { return "offline"; }
    const char* last_error() const override { return last_error_.c_str(); }

private:
    bool initialized_ = false;
    std::string last_error_ = "Voice recorder not configured";
};

}  // namespace rodakos
