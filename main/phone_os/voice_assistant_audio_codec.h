#pragma once

#include "phone_os/voice_assistant_transport.h"
#include "phone_os/voice_recorder_service.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include <opus_decoder.h>
#include <opus_encoder.h>

namespace rodakos {

// Opus uplink encoder and reply decoder of one assistant interaction. Owned by the assistant
// I/O task alone: it takes no lock, and the service resets it only after that task has been
// joined or between its own frames. Only the service .cc includes this header, so the Opus
// wrappers stay out of voice_assistant_service.h.
class VoiceAssistantAudioCodec {
public:
    static constexpr int kPlaybackSampleRate = 16000;
    // A shorter decoder buffer cannot hold one frame of a longer negotiated duration.
    static constexpr int kMinDecodeBufferMs = 60;

    bool Encode(VoicePcmFrame&& frame, VoiceAudioPacket& packet) {
        const auto& config = frame.config;
        if (encoder_ == nullptr ||
            encoder_sample_rate_ != config.sample_rate ||
            encoder_channels_ != config.channels ||
            encoder_frame_duration_ms_ != config.frame_duration_ms) {
            encoder_ = std::make_unique<OpusEncoderWrapper>(
                config.sample_rate, config.channels, config.frame_duration_ms);
            encoder_->SetComplexity(0);
            encoder_sample_rate_ = config.sample_rate;
            encoder_channels_ = config.channels;
            encoder_frame_duration_ms_ = config.frame_duration_ms;
        }

        packet.sample_rate = config.sample_rate;
        packet.frame_duration_ms = config.frame_duration_ms;
        packet.timestamp_ms = frame.timestamp_ms;
        bool encoded = false;
        encoder_->Encode(std::move(frame.samples), [&](std::vector<uint8_t>&& payload) {
            packet.payload = std::move(payload);
            encoded = !packet.payload.empty();
        });
        return encoded;
    }

    bool Decode(VoiceAudioPacket&& packet, std::vector<int16_t>& pcm) {
        if (packet.sample_rate <= 0 || packet.frame_duration_ms <= 0) {
            return false;
        }
        const int buffer_duration_ms = std::max(packet.frame_duration_ms, kMinDecodeBufferMs);
        if (decoder_ == nullptr ||
            decoder_sample_rate_ != kPlaybackSampleRate ||
            decoder_frame_duration_ms_ < buffer_duration_ms) {
            // ES7210 capture holds shared I2S0 at 16 kHz during TTS and wake-enabled announce;
            // libopus decodes any negotiated 8-48 kHz stream directly to 16 kHz PCM.
            decoder_ = std::make_unique<OpusDecoderWrapper>(
                kPlaybackSampleRate, 1, buffer_duration_ms);
            decoder_sample_rate_ = kPlaybackSampleRate;
            decoder_frame_duration_ms_ = buffer_duration_ms;
        }
        return decoder_->Decode(std::move(packet.payload), pcm);
    }

    void Reset() {
        encoder_.reset();
        encoder_sample_rate_ = 0;
        encoder_channels_ = 0;
        encoder_frame_duration_ms_ = 0;
        ResetDecoder();
    }

    void ResetDecoder() {
        decoder_.reset();
        decoder_sample_rate_ = 0;
        decoder_frame_duration_ms_ = 0;
    }

private:
    std::unique_ptr<OpusEncoderWrapper> encoder_;
    std::unique_ptr<OpusDecoderWrapper> decoder_;
    int encoder_sample_rate_ = 0;
    int encoder_channels_ = 0;
    int encoder_frame_duration_ms_ = 0;
    int decoder_sample_rate_ = 0;
    int decoder_frame_duration_ms_ = 0;
};

}  // namespace rodakos
