#include "rodakos_adapters/audio_codec_output.h"
#include "rodakos_adapters/i2c_bus_guard.h"

#include <algorithm>
#include <cmath>
#include <iterator>

#include <dev_audio_codec.h>
#include <esp_board_manager.h>
#include <esp_codec_dev.h>
#include <esp_err.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#ifdef ESP_PLATFORM
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#endif

namespace rodakos {
namespace {
constexpr const char* TAG = "AudioCodecOutput";
constexpr const char* kAudioDacDeviceName = "audio_dac";

// ES8311 playback and ES7210 capture share I2S0, and esp_codec_dev reprograms the TX channel to
// match whichever side opens. Capture's four 16-bit TDM slots leave TX as two 32-bit slots. A mono
// or stereo 16-bit playback format would shrink the TX DMA ring, and the next capture open would
// grow it back. IDF frees and reallocates its six internal-RAM DMA buffers on every size change,
// and the regrown buffers split the contiguous block the voice WebSocket task needs. Playing
// through the capture frame keeps the ring size fixed.
//
// esp_codec_dev passes the channel mask through as the STD slot mask, so 0x3 enables both TX slots
// (capture's 0xF matches neither). Each 16-bit sample fills both halves of its 32-bit slot, so the
// ES8311 hears it whichever half its 16-bit word length samples.
constexpr uint8_t kCodecFrameSlots = 4;
constexpr uint16_t kCodecPlaybackSlotMask = 0x3;
constexpr size_t kWriteChunkFrames = 512;

// esp_codec_dev's default curve maps 1-100 linearly onto -50..0 dB, which leaves the default
// volume 60 at -20 dB and hard to hear on BigSmart's small speaker. Lift the middle of the range
// but keep the 100 endpoint at 0 dB so maximum output and ES8311 clipping headroom are unchanged.
//
// The curve is applied here instead of through esp_codec_dev_set_vol_curve(): that call reallocates
// a small internal-RAM block on the first playback and keeps it for the device lifetime. On BigSmart
// that block landed inside a fragmented heap and left too little contiguous RAM for the voice
// WebSocket task.
constexpr struct {
    int volume;
    float db;
} kVolumeCurve[] = {
    {1, -40.0f},
    {50, -12.0f},
    {100, 0.0f},
};
// Linear span of the codec's default curve for volumes 1..100.
constexpr float kCodecDefaultMinDb = -50.0f;
constexpr float kCodecDefaultMaxDb = 0.0f;
constexpr uint32_t kMinConditioningSampleRate = 8000;
constexpr float kPi = 3.14159265358979323846f;

// Above volume 85 (-3.6 dB..0 dB on ES8311), the 3.3 V NS4150B BTL speaker stage and small
// enclosure excite +19..+23 dB acoustic resonance around 880 Hz and 1.65 kHz plus crest
// compression downstream of the ES8311 OUTP/OUTN -> ES7210 MIC3 loopback tap. Conditioning PCM
// upstream of ES8311 keeps MIC3 linearly coherent with the speaker drive while preventing
// unmodeled downstream nonlinear echo at high playback volume.
float RunBiquadSample(float x,
                      float b0, float b1, float b2, float a1, float a2,
                      float& z1, float& z2) {
    const float y = b0 * x + z1;
    z1 = b1 * x - a1 * y + z2;
    z2 = b2 * x - a2 * y;
    return y;
}

int16_t QuantizePcm16(float sample) {
    return static_cast<int16_t>(std::lrintf(std::clamp(sample, -32767.0f, 32767.0f)));
}

float VolumeCurveDb(int volume) {
    if (volume >= kVolumeCurve[std::size(kVolumeCurve) - 1].volume) {
        return kVolumeCurve[std::size(kVolumeCurve) - 1].db;
    }
    for (size_t i = 1; i < std::size(kVolumeCurve); ++i) {
        const auto& upper = kVolumeCurve[i];
        if (volume < upper.volume) {
            const auto& lower = kVolumeCurve[i - 1];
            return lower.db + (volume - lower.volume) * (upper.db - lower.db) /
                                  static_cast<float>(upper.volume - lower.volume);
        }
    }
    return kVolumeCurve[0].db;
}

// Returns the codec-default volume whose dB matches this project's curve.
int ToCodecVolume(int volume) {
    if (volume <= 0) {
        return 0;
    }
    const float db = std::clamp(VolumeCurveDb(volume), kCodecDefaultMinDb, kCodecDefaultMaxDb);
    const float codec_volume =
        (db - kCodecDefaultMinDb) * 100.0f / (kCodecDefaultMaxDb - kCodecDefaultMinDb);
    // Volume 0 means mute in esp_codec_dev, so audible settings must stay at least 1.
    return std::clamp(static_cast<int>(std::lround(codec_volume)), 1, 100);
}

esp_codec_dev_handle_t CodecFromHandle(void* dac_handle) {
    auto* handle = static_cast<dev_audio_codec_handles_t*>(dac_handle);
    return handle != nullptr ? handle->codec_dev : nullptr;
}

void TransientI2cRetryDelay() {
#ifdef ESP_PLATFORM
    vTaskDelay(std::max<TickType_t>(1, pdMS_TO_TICKS(5)));
#endif
}
}  // namespace

int AudioCodecVolumeForUserVolume(int volume) {
    return ToCodecVolume(volume);
}

// Share the existing PSRAM allocation. Store the reduction so the release
// can reach exact unity without rounding to a fixed gain just below one.
struct AudioCodecOutput::FrameBuffer {
    int16_t slots[kWriteChunkFrames * kCodecFrameSlots];
    float limiter_mix;
    float attack;
    float release;
    float reduction;
};

AudioCodecOutput::~AudioCodecOutput() {
    // Board Manager devices outlive this adapter; only release memory the adapter owns.
    heap_caps_free(frame_buffer_);
}

bool AudioCodecOutput::Init() {
    if (initialized_) {
        return true;
    }

    esp_err_t ret = ESP_OK;
    {
        I2cBusAccessLock i2c_lock;
        ret = esp_board_manager_init_device_by_name(kAudioDacDeviceName);
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize audio DAC (%s)", esp_err_to_name(ret));
        return false;
    }

    ret = esp_board_manager_get_device_handle(kAudioDacDeviceName, &dac_handle_);
    if (ret != ESP_OK || dac_handle_ == nullptr) {
        ESP_LOGE(TAG, "Failed to get audio DAC handle (%s)", esp_err_to_name(ret));
        {
            I2cBusAccessLock i2c_lock;
            esp_board_manager_deinit_device_by_name(kAudioDacDeviceName);
        }
        dac_handle_ = nullptr;
        return false;
    }

    initialized_ = true;
    ESP_LOGI(TAG, "Audio codec output initialized");
    return true;
}

void AudioCodecOutput::Deinit() {
    Close();
    if (initialized_) {
        esp_err_t ret = ESP_OK;
        {
            I2cBusAccessLock i2c_lock;
            ret = esp_board_manager_deinit_device_by_name(kAudioDacDeviceName);
        }
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "Audio DAC release failed: %s", esp_err_to_name(ret));
        }
        initialized_ = false;
        dac_handle_ = nullptr;
        ESP_LOGI(TAG, "Audio codec output deinitialized");
    }
    ReleaseIdleFrameBuffer();
}

void AudioCodecOutput::ReleaseIdleFrameBuffer() {
    if (codec_open_) return;
    heap_caps_free(frame_buffer_);
    frame_buffer_ = nullptr;
}

bool AudioCodecOutput::Open(uint32_t sample_rate, uint16_t channels, uint16_t bits_per_sample, int volume) {
    if (!Init()) {
        return false;
    }

    if (codec_open_ && MatchesOpenFormat(sample_rate, channels, bits_per_sample)) {
        return SetVolume(volume);
    }
    if (codec_open_) {
        Close();
    }
    if (bits_per_sample != 16 || (channels != 1 && channels != 2)) {
        ESP_LOGE(TAG, "Unsupported playback format: %u ch, %u bits",
                 static_cast<unsigned>(channels), static_cast<unsigned>(bits_per_sample));
        return false;
    }

    esp_codec_dev_handle_t codec = CodecFromHandle(dac_handle_);
    if (codec == nullptr) {
        ESP_LOGE(TAG, "Audio DAC unavailable");
        return false;
    }
    if (frame_buffer_ == nullptr) {
        frame_buffer_ = static_cast<FrameBuffer*>(heap_caps_malloc(
            sizeof(FrameBuffer), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (frame_buffer_ == nullptr) {
            ESP_LOGE(TAG, "Playback frame buffer unavailable");
            return false;
        }
    }

    esp_codec_dev_sample_info_t sample_info = {};
    sample_info.bits_per_sample = 16;
    sample_info.channel = kCodecFrameSlots;
    sample_info.channel_mask = kCodecPlaybackSlotMask;
    sample_info.sample_rate = sample_rate;
    sample_info.mclk_multiple = (sample_rate % 11025U) == 0 ? 384 : 256;

    int ret = ESP_CODEC_DEV_OK;
    for (int attempt = 0; attempt < 2; ++attempt) {
        {
            I2cBusAccessLock i2c_lock;
            ret = esp_codec_dev_open(codec, &sample_info);
        }
        if (ret == ESP_CODEC_DEV_OK) break;
        if (attempt == 0) {
            ESP_LOGW(TAG, "Transient codec open error (%d); retrying once", ret);
            TransientI2cRetryDelay();
        }
    }
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "Failed to open codec: %d", ret);
        ClearOpenFormat();
        return false;
    }

    codec_open_ = true;
    sample_rate_ = sample_rate;
    channels_ = channels;
    bits_per_sample_ = bits_per_sample;
    int vol_ret = ESP_CODEC_DEV_OK;
    const int codec_vol = ToCodecVolume(volume);
    for (int attempt = 0; attempt < 2; ++attempt) {
        {
            I2cBusAccessLock i2c_lock;
            vol_ret = esp_codec_dev_set_out_vol(codec, codec_vol);
        }
        if (vol_ret == ESP_CODEC_DEV_OK) break;
        if (attempt == 0) {
            ESP_LOGW(TAG, "Transient open volume write error (%d); retrying once", vol_ret);
            TransientI2cRetryDelay();
        }
    }
    if (vol_ret != ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "Failed to set volume to %d", volume);
        Close();
        return false;
    }
    ResetConditioningState();
    UpdateConditioningForVolume(volume);
    return true;
}

void AudioCodecOutput::Close() {
    esp_codec_dev_handle_t codec = CodecFromHandle(dac_handle_);
    if (codec_open_ && codec != nullptr) {
        I2cBusAccessLock i2c_lock;
        esp_codec_dev_close(codec);
    }
    ClearOpenFormat();
}

bool AudioCodecOutput::Write(const void* data, int bytes, PlaybackDuck duck, bool* attenuated) {
    if (attenuated) *attenuated = false;
    if (data == nullptr || bytes <= 0 || !codec_open_ || frame_buffer_ == nullptr) {
        return false;
    }

    esp_codec_dev_handle_t codec = CodecFromHandle(dac_handle_);
    if (codec == nullptr) {
        return false;
    }

    auto& buffer = *frame_buffer_;
    if (duck == PlaybackDuck::kOff || !duck_eligible_) buffer.reduction = 0.0f;
    float target = 0.0f;
    if (duck_eligible_) {
        if (duck == PlaybackDuck::kMinus6Db) target = 1.0f - 0.50118723f;
        if (duck == PlaybackDuck::kMinus9Db) target = 1.0f - 0.35481339f;
    }
    const auto* samples = static_cast<const int16_t*>(data);
    // A trailing partial frame cannot be played and is dropped.
    size_t frames = static_cast<size_t>(bytes) / (channels_ * sizeof(int16_t));
    while (frames > 0) {
        const size_t chunk = std::min(frames, kWriteChunkFrames);
        int16_t* slot = buffer.slots;
        bool changed = false;
        if (!conditioning_active_) {
            if (target == 0.0f && buffer.reduction == 0.0f) {
                for (size_t i = 0; i < chunk; ++i) {
                    const int16_t left = samples[0];
                    const int16_t right = channels_ == 2 ? samples[1] : left;
                    slot[0] = left;
                    slot[1] = left;
                    slot[2] = right;
                    slot[3] = right;
                    samples += channels_;
                    slot += kCodecFrameSlots;
                }
            } else {
                for (size_t i = 0; i < chunk; ++i) {
                    const int16_t raw_left = samples[0];
                    const int16_t raw_right = channels_ == 2 ? samples[1] : raw_left;
                    if (target != 0.0f || buffer.reduction != 0.0f) {
                        const float step = target > buffer.reduction ? buffer.attack : buffer.release;
                        buffer.reduction += step * (target - buffer.reduction);
                        if (buffer.reduction < 1e-7f) buffer.reduction = 0.0f;
                    }
                    const float duck_gain = 1.0f - buffer.reduction;
                    const int16_t left = buffer.reduction > 0.0f
                        ? QuantizePcm16(static_cast<float>(raw_left) * duck_gain) : raw_left;
                    const int16_t right = channels_ == 2
                        ? (buffer.reduction > 0.0f
                            ? QuantizePcm16(static_cast<float>(raw_right) * duck_gain) : raw_right)
                        : left;
                    if (attenuated && !changed && buffer.reduction > 0.0f) {
                        changed = left != raw_left || (channels_ == 2 && right != raw_right);
                    }
                    slot[0] = left;
                    slot[1] = left;
                    slot[2] = right;
                    slot[3] = right;
                    samples += channels_;
                    slot += kCodecFrameSlots;
                }
            }
        } else {
            for (size_t i = 0; i < chunk; ++i) {
                float y_left = RunBiquadSample(
                    static_cast<float>(samples[0]),
                    stage1_coeffs_.b0, stage1_coeffs_.b1, stage1_coeffs_.b2,
                    stage1_coeffs_.a1, stage1_coeffs_.a2,
                    stage1_state_[0].z1, stage1_state_[0].z2);
                y_left = RunBiquadSample(
                    y_left,
                    stage2_coeffs_.b0, stage2_coeffs_.b1, stage2_coeffs_.b2,
                    stage2_coeffs_.a1, stage2_coeffs_.a2,
                    stage2_state_[0].z1, stage2_state_[0].z2);
                y_left = RunBiquadSample(
                    y_left,
                    stage3_coeffs_.b0, stage3_coeffs_.b1, stage3_coeffs_.b2,
                    stage3_coeffs_.a1, stage3_coeffs_.a2,
                    stage3_state_[0].z1, stage3_state_[0].z2);
                float y_right = y_left;
                float peak = std::fabs(y_left);
                if (channels_ == 2) {
                    y_right = RunBiquadSample(
                        static_cast<float>(samples[1]),
                        stage1_coeffs_.b0, stage1_coeffs_.b1, stage1_coeffs_.b2,
                        stage1_coeffs_.a1, stage1_coeffs_.a2,
                        stage1_state_[1].z1, stage1_state_[1].z2);
                    y_right = RunBiquadSample(
                        y_right,
                        stage2_coeffs_.b0, stage2_coeffs_.b1, stage2_coeffs_.b2,
                        stage2_coeffs_.a1, stage2_coeffs_.a2,
                        stage2_state_[1].z1, stage2_state_[1].z2);
                    y_right = RunBiquadSample(
                        y_right,
                        stage3_coeffs_.b0, stage3_coeffs_.b1, stage3_coeffs_.b2,
                        stage3_coeffs_.a1, stage3_coeffs_.a2,
                        stage3_state_[1].z1, stage3_state_[1].z2);
                    peak = std::max(peak, std::fabs(y_right));
                }
                float target_gain = 1.0f;
                if (peak > limiter_threshold_) {
                    target_gain = (limiter_threshold_ + 0.20f * (peak - limiter_threshold_)) / peak;
                }
                const float coeff = target_gain < limiter_gain_
                                        ? limiter_attack_coeff_
                                        : limiter_release_coeff_;
                limiter_gain_ = coeff * limiter_gain_ + (1.0f - coeff) * target_gain;
                const float gain = buffer.limiter_mix == 1.0f
                    ? limiter_gain_ : 1.0f - buffer.limiter_mix * (1.0f - limiter_gain_);
                const float left_limited = y_left * gain;
                const float right_limited = y_right * gain;
                // The detector must not change the EQ state, limiter detector or codec volume.
                if (target != 0.0f || buffer.reduction != 0.0f) {
                    const float step = target > buffer.reduction ? buffer.attack : buffer.release;
                    buffer.reduction += step * (target - buffer.reduction);
                    if (buffer.reduction < 1e-7f) buffer.reduction = 0.0f;
                }
                const float duck_gain = 1.0f - buffer.reduction;
                const int16_t left = QuantizePcm16(left_limited * duck_gain);
                const int16_t right = channels_ == 2
                    ? QuantizePcm16(right_limited * duck_gain) : left;
                if (attenuated && !changed && buffer.reduction > 0.0f) {
                    changed = left != QuantizePcm16(left_limited) ||
                              (channels_ == 2 && right != QuantizePcm16(right_limited));
                }
                slot[0] = left;
                slot[1] = left;
                slot[2] = right;
                slot[3] = right;
                samples += channels_;
                slot += kCodecFrameSlots;
            }
        }
        const int ret = esp_codec_dev_write(
            codec, buffer.slots, static_cast<int>(chunk * kCodecFrameSlots * sizeof(int16_t)));
        if (ret != ESP_CODEC_DEV_OK) {
            ESP_LOGE(TAG, "Codec write failed: %d", ret);
            return false;
        }
        if (attenuated && changed) *attenuated = true;
        frames -= chunk;
    }
    return true;
}

bool AudioCodecOutput::SetVolume(int volume) {
    esp_codec_dev_handle_t codec = CodecFromHandle(dac_handle_);
    if (!codec_open_ || codec == nullptr) {
        return true;
    }

    int ret = ESP_CODEC_DEV_OK;
    {
        I2cBusAccessLock i2c_lock;
        ret = esp_codec_dev_set_out_vol(codec, ToCodecVolume(volume));
    }
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "Failed to set volume to %d", volume);
        return false;
    }
    UpdateConditioningForVolume(volume);
    return true;
}

bool AudioCodecOutput::MatchesOpenFormat(uint32_t sample_rate,
                                         uint16_t channels,
                                         uint16_t bits_per_sample) const {
    return codec_open_ &&
           sample_rate_ == sample_rate &&
           channels_ == channels &&
           bits_per_sample_ == bits_per_sample;
}

void AudioCodecOutput::UpdateConditioningForVolume(int volume) {
    const bool duck_eligible = codec_open_ &&
                               volume >= kMinConversationDuckVolume &&
                               sample_rate_ >= kMinConditioningSampleRate;
    if (!duck_eligible) {
        duck_eligible_ = false;
        if (conditioning_active_) {
            conditioning_active_ = false;
            ResetConditioningState();
        } else if (frame_buffer_) {
            frame_buffer_->reduction = 0.0f;
        }
        return;
    }
    const float sr = static_cast<float>(sample_rate_);
    frame_buffer_->attack = 1.0f - std::exp(-1.0f / (0.015f * sr));
    frame_buffer_->release = 1.0f - std::exp(-1.0f / (0.160f * sr));
    duck_eligible_ = true;
    if (volume <= kHighVolumeConditioningStart) {
        if (conditioning_active_) {
            conditioning_active_ = false;
            ResetConditioningState();
        }
        return;
    }
    if (!conditioning_active_) {
        ResetConditioningState();
    }
    auto make_peaking = [sr](float center_hz, float q, float gain_db) -> BiquadCoeffs {
        if (std::fabs(gain_db) < 1e-4f || center_hz <= 0.0f || center_hz >= 0.45f * sr) {
            return {};
        }
        const float amp = std::pow(10.0f, gain_db / 40.0f);
        const float w0 = 2.0f * kPi * center_hz / sr;
        const float cos_w0 = std::cos(w0);
        const float alpha_q = std::sin(w0) / (2.0f * q);
        const float inv_a0 = 1.0f / (1.0f + alpha_q / amp);
        BiquadCoeffs c;
        c.b0 = (1.0f + alpha_q * amp) * inv_a0;
        c.b1 = (-2.0f * cos_w0) * inv_a0;
        c.b2 = (1.0f - alpha_q * amp) * inv_a0;
        c.a1 = c.b1;
        c.a2 = (1.0f - alpha_q / amp) * inv_a0;
        return c;
    };
    auto make_high_shelf = [sr](float shelf_hz, float gain_db) -> BiquadCoeffs {
        if (std::fabs(gain_db) < 1e-4f || shelf_hz <= 0.0f || shelf_hz >= 0.45f * sr) {
            return {};
        }
        const float amp = std::pow(10.0f, gain_db / 40.0f);
        const float w0 = 2.0f * kPi * shelf_hz / sr;
        const float cos_w0 = std::cos(w0);
        const float two_sqrt_a_alpha =
            2.0f * std::sqrt(amp) * (std::sin(w0) * 0.5f * std::sqrt(2.0f));
        const float inv_a0 =
            1.0f / ((amp + 1.0f) - (amp - 1.0f) * cos_w0 + two_sqrt_a_alpha);
        BiquadCoeffs c;
        c.b0 = amp * ((amp + 1.0f) + (amp - 1.0f) * cos_w0 + two_sqrt_a_alpha) * inv_a0;
        c.b1 = -2.0f * amp * ((amp - 1.0f) + (amp + 1.0f) * cos_w0) * inv_a0;
        c.b2 = amp * ((amp + 1.0f) + (amp - 1.0f) * cos_w0 - two_sqrt_a_alpha) * inv_a0;
        c.a1 = 2.0f * ((amp - 1.0f) - (amp + 1.0f) * cos_w0) * inv_a0;
        c.a2 = ((amp + 1.0f) - (amp - 1.0f) * cos_w0 - two_sqrt_a_alpha) * inv_a0;
        return c;
    };

    const float lin = std::clamp(
        static_cast<float>(volume - kHighVolumeConditioningStart) / 15.0f, 0.0f, 1.0f);
    const float alpha = std::pow(lin, 0.80f);
    stage1_coeffs_ = make_peaking(880.0f, 2.0f, -4.8f * alpha);
    stage2_coeffs_ = make_peaking(1680.0f, 1.3f, -8.5f * alpha);
    stage3_coeffs_ = make_high_shelf(1400.0f, -4.5f * alpha);
    limiter_threshold_ = 11200.0f - 5000.0f * lin;
    limiter_attack_coeff_ = std::exp(-1.0f / (0.001f * sr));
    limiter_release_coeff_ = std::exp(-1.0f / (0.015f * sr));
    const float t = std::clamp(static_cast<float>(volume - kHighVolumeConditioningStart) / 5.0f,
                               0.0f, 1.0f);
    frame_buffer_->limiter_mix = t * t * (3.0f - 2.0f * t);
    conditioning_active_ = true;
}

void AudioCodecOutput::ResetConditioningState() {
    stage1_state_[0] = {};
    stage1_state_[1] = {};
    stage2_state_[0] = {};
    stage2_state_[1] = {};
    stage3_state_[0] = {};
    stage3_state_[1] = {};
    limiter_gain_ = 1.0f;
    if (frame_buffer_) frame_buffer_->reduction = 0.0f;
}

void AudioCodecOutput::ClearOpenFormat() {
    codec_open_ = false;
    duck_eligible_ = false;
    conditioning_active_ = false;
    sample_rate_ = 0;
    channels_ = 0;
    bits_per_sample_ = 0;
    ResetConditioningState();
}

}  // namespace rodakos
