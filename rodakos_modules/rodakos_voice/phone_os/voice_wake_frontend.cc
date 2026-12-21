#include "phone_os/voice_wake_frontend.h"
#if RODAKOS_VOICE_HAS_DIAGNOSTICS && RODAKOS_VOICE_HAS_WAKE_AEC
#include "phone_os/wake_echo_onset.h"
#endif

#include <algorithm>

#include <esp_afe_aec.h>
#include <esp_agc.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>

namespace rodakos {
namespace {
constexpr const char* TAG = "VoiceWakeFrontend";
constexpr int kSampleRate = 16000;
// esp_agc_process accepts exactly 10 ms per call.
constexpr size_t kAgcBlockSamples = kSampleRate / 100;
// The S3 header recommends filter length 4; it covers about 64 ms of echo path.
constexpr int kAecFilterLength = 4;
// Skip both cancellers below about -60 dBFS once the echo tail has elapsed.
constexpr uint64_t kReferenceActiveEnergy = 1024;
constexpr size_t kAecHangoverSamples = kSampleRate;
// Speech-recognition AGC: lift quiet distant speech toward -3 dBFS peaks with a limiter,
// without the nonlinear suppression of the voice-communication profile.
constexpr int kAgcCompressionGainDb = 9;
constexpr int kAgcTargetLevelDbfs = 3;

afe_aec_handle_t* Aec(void* handle) { return static_cast<afe_aec_handle_t*>(handle); }
}  // namespace

VoiceWakeFrontend::~VoiceWakeFrontend() { Stop(); }

bool VoiceWakeFrontend::Start(bool aec, bool agc) {
    Stop();
    if (aec) {
        // Channel 0 is the selected microphone, channel 1 the ES8311 loopback (MIC3).
        aec_ = afe_aec_create("MR", kAecFilterLength, AFE_TYPE_SR, AFE_MODE_LOW_COST);
        const int frame = aec_ != nullptr ? afe_aec_get_chunksize(Aec(aec_)) : 0;
        if (frame > 0) {
            aec_frame_ = static_cast<size_t>(frame);
            aec_output_ = static_cast<int16_t*>(heap_caps_aligned_calloc(
                16, aec_frame_, sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        }
        if (aec_output_ == nullptr) {
            ESP_LOGW(TAG, "Wake AEC unavailable; continuing without echo cancellation");
            if (aec_ != nullptr) afe_aec_destroy(Aec(aec_));
            aec_ = nullptr;
            aec_frame_ = 0;
        }
    }
#if RODAKOS_VOICE_HAS_WAKE_AEC
    if (aec_ && aec_frame_ == WakeEchoFilter::kDelay && !echo_filter_.Init()) {
        ESP_LOGW(TAG, "Dual-mic echo filter unavailable, using ESP-SR AEC");
    }
#endif
    if (agc) {
        agc_ = esp_agc_open(AGC_MODE_2, kSampleRate);
        if (agc_ != nullptr) {
            set_agc_config(agc_, kAgcCompressionGainDb, 1, kAgcTargetLevelDbfs);
        } else {
            ESP_LOGW(TAG, "Wake AGC unavailable; continuing without gain control");
        }
    }
    stats_ = {};
    ESP_LOGI(TAG, "Wake frontend started: aec=%d frame=%u agc=%d", aec_ != nullptr ? 1 : 0,
             static_cast<unsigned>(aec_frame_), agc_ != nullptr ? 1 : 0);
    return IsActive();
}

void VoiceWakeFrontend::Stop() {
#if RODAKOS_VOICE_HAS_WAKE_AEC
    echo_filter_.Stop();
#endif
    if (aec_ != nullptr) afe_aec_destroy(Aec(aec_));
    aec_ = nullptr;
    aec_frame_ = 0;
    heap_caps_free(aec_output_);
    aec_output_ = nullptr;
    if (agc_ != nullptr) esp_agc_close(agc_);
    agc_ = nullptr;
    Reset();
}

void VoiceWakeFrontend::Reset() {
#if RODAKOS_VOICE_HAS_WAKE_AEC
    echo_filter_.Reset();
    echo_filter_.ResetProfileStats();
    strong_playback_ = false;
    dual_hangover_samples_ = 0;
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    restored_tail_samples_ = 0;
#endif
    slow_frames_ = 0;
#endif
    pending_.clear();
    agc_pending_.clear();
    agc_pending_bands_.clear();
    last_emitted_band_ = SpeechBand::kNormal;
    aec_hangover_samples_ = 0;
    stats_ = {};
}

#if RODAKOS_VOICE_HAS_WAKE_AEC
bool VoiceWakeFrontend::CancelStrongPlayback(const int16_t* frame, const int16_t* other,
                                             size_t stride, int gain_reduction_db) {
    // MultiNet and capture share one core. Fall back for this burst if
    // the filter repeatedly consumes most of a 32 ms frame.
    constexpr unsigned kSlowLimit = 4;
    constexpr uint32_t kSlowFrameUs = 20000;
    if (slow_frames_ >= kSlowLimit) return false;
    const auto start = esp_timer_get_time();
    // The filter expects the 24 dB level. Restore the second step in
    // floating point, preserving any peaks that exceed int16 range.
    const float scale = gain_reduction_db == 12 ? 2.f : 1.f;
    if (!echo_filter_.Process(frame, other, stride, aec_frame_, scale, aec_output_)) return false;
    const auto elapsed = static_cast<uint32_t>(esp_timer_get_time() - start);
    ++stats_.dual_frames;
    stats_.dual_max_us = std::max(stats_.dual_max_us, elapsed);
    slow_frames_ = elapsed > kSlowFrameUs ? slow_frames_ + 1 : 0;
    if (slow_frames_ == kSlowLimit) {
        ++stats_.dual_fallbacks;
        echo_filter_.Reset();
        ESP_LOGW(TAG, "Dual-mic processing late, reverting to ESP-SR for this playback");
    }
    return true;
}
#endif

void VoiceWakeFrontend::Process(const int16_t* microphone, size_t microphone_stride,
                                const int16_t* reference, size_t reference_stride, size_t count,
                                std::vector<int16_t>& output, const int16_t* other,
                                int gain_reduction_db, WakeEchoOnset* trial,
                                std::vector<SpeechBand>* output_bands) {
#if !(RODAKOS_VOICE_HAS_DIAGNOSTICS && RODAKOS_VOICE_HAS_WAKE_AEC)
    (void)trial;
#endif
#if !RODAKOS_VOICE_HAS_WAKE_AEC
    (void)other;
    (void)gain_reduction_db;
#endif
    const int64_t started_us = esp_timer_get_time();
    stats_.processed_samples += count;
    output.clear();
    if (output_bands != nullptr) output_bands->clear();
    if (aec_ == nullptr) {
        agc_pending_.reserve(agc_pending_.size() + count);
        agc_pending_bands_.reserve(agc_pending_bands_.size() + count);
        for (size_t i = 0; i < count; ++i) {
            agc_pending_.push_back(microphone[i * microphone_stride]);
        }
        agc_pending_bands_.insert(agc_pending_bands_.end(), count, SpeechBand::kNormal);
    } else {
#if RODAKOS_VOICE_HAS_WAKE_AEC
        // The second mic must come from the same ADC read as every sample of
        // this frame. Partial or unsupported formats keep the normal SR path.
        const bool aligned_dual_batch =
            other != nullptr && pending_.empty() &&
            count % aec_frame_ == 0 && aec_frame_ == WakeEchoFilter::kDelay;
        if (!aligned_dual_batch || gain_reduction_db <= 0 ||
            dual_mic_policy_ == DualMicPolicy::kEspSrOnly) {
            slow_frames_ = 0;
            dual_hangover_samples_ = 0;
            if (strong_playback_) {
                echo_filter_.Reset();
                strong_playback_ = false;
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
                restored_tail_samples_ = 0;
#endif
            }
        }
#endif
        pending_.reserve(pending_.size() + count * 2);
        for (size_t i = 0; i < count; ++i) {
            pending_.push_back(microphone[i * microphone_stride]);
            pending_.push_back(reference[i * reference_stride]);
        }
        size_t consumed = 0;
        while (pending_.size() - consumed >= aec_frame_ * 2) {
#if RODAKOS_VOICE_HAS_DIAGNOSTICS && RODAKOS_VOICE_HAS_WAKE_AEC
            restored_tail_samples_ -= std::min(restored_tail_samples_, aec_frame_);
#endif
            uint64_t reference_energy = 0;
            for (size_t i = 0; i < aec_frame_; ++i) {
                const int32_t ref_sample = pending_[consumed + i * 2 + 1];
                reference_energy += static_cast<uint64_t>(ref_sample * ref_sample);
            }
            stats_.reference_energy += reference_energy;
            const uint64_t mean_ref_energy = reference_energy / aec_frame_;
            if (mean_ref_energy >= kReferenceActiveEnergy) {
                aec_hangover_samples_ = kAecHangoverSamples;
            } else {
                stats_.quiet_reference_samples += aec_frame_;
                aec_hangover_samples_ -= std::min(aec_hangover_samples_, aec_frame_);
            }
#if RODAKOS_VOICE_HAS_WAKE_AEC
            bool allow_dual = false;
            if (aligned_dual_batch && gain_reduction_db > 0 &&
                dual_mic_policy_ != DualMicPolicy::kEspSrOnly) {
                if (dual_mic_policy_ == DualMicPolicy::kAlwaysOnHeadroom ||
                    gain_reduction_db >= 12) {
                    dual_hangover_samples_ = kAecHangoverSamples;
                    allow_dual = true;
                } else if (mean_ref_energy >= kStrongDualReferenceEnergy) {
                    dual_hangover_samples_ = kAecHangoverSamples;
                    allow_dual = true;
                } else if (dual_hangover_samples_ > 0) {
                    dual_hangover_samples_ -= std::min(dual_hangover_samples_, aec_frame_);
                    allow_dual = dual_hangover_samples_ > 0;
                }
            }
            if (!allow_dual && strong_playback_) {
                echo_filter_.Reset();
                strong_playback_ = false;
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
                restored_tail_samples_ = 0;
#endif
            }
#endif
            if (aec_hangover_samples_ == 0) {
                ++stats_.bypassed_frames;
                for (size_t i = 0; i < aec_frame_; ++i) {
                    agc_pending_.push_back(pending_[consumed + i * 2]);
                }
                agc_pending_bands_.insert(
                    agc_pending_bands_.end(), aec_frame_, SpeechBand::kNormal);
                consumed += aec_frame_ * 2;
                continue;
            }
            const auto* frame = pending_.data() + consumed;
            size_t written = 0;
#if RODAKOS_VOICE_HAS_WAKE_AEC
            strong_playback_ = allow_dual && CancelStrongPlayback(
                frame, other + consumed / 2 * reference_stride, reference_stride, gain_reduction_db);
            if (strong_playback_) written = aec_frame_ * sizeof(int16_t);
#endif
            if (!written) written = afe_aec_process(Aec(aec_), frame, aec_output_);
            consumed += aec_frame_ * 2;
            if (written != aec_frame_ * sizeof(int16_t)) {
                // Keep the timeline: a failed frame passes the raw microphone through.
                ++stats_.failures;
                for (size_t i = 0; i < aec_frame_; ++i) {
                    agc_pending_.push_back(pending_[consumed - aec_frame_ * 2 + i * 2]);
                }
                agc_pending_bands_.insert(
                    agc_pending_bands_.end(), aec_frame_, SpeechBand::kNormal);
                continue;
            }
#if RODAKOS_VOICE_HAS_DIAGNOSTICS && RODAKOS_VOICE_HAS_WAKE_AEC
            if (trial && strong_playback_ && gain_reduction_db == 12 &&
                trial->RecoverSpeech(frame, reference_energy, aec_frame_, aec_output_)) {
                ++stats_.recovered_frames;
                // Recognition can finish several reads after the last consonant.
                restored_tail_samples_ = kSampleRate * 320 / 1000;
            }
#endif
            SpeechBand frame_band = SpeechBand::kNormal;
#if RODAKOS_VOICE_HAS_WAKE_AEC
            if (strong_playback_) {
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
                frame_band = restored_tail_samples_ > 0
                    ? SpeechBand::kRestored
                    : SpeechBand::kMasked;
#else
                frame_band = SpeechBand::kMasked;
#endif
            }
#endif
            ++stats_.aec_frames;
            for (size_t i = 0; i < aec_frame_; ++i) {
                const int32_t in = pending_[consumed - aec_frame_ * 2 + i * 2];
                stats_.aec_in_energy += static_cast<uint64_t>(in * in);
                stats_.aec_out_energy += static_cast<uint64_t>(aec_output_[i] * aec_output_[i]);
            }
            agc_pending_.insert(agc_pending_.end(), aec_output_, aec_output_ + aec_frame_);
            agc_pending_bands_.insert(agc_pending_bands_.end(), aec_frame_, frame_band);
            last_emitted_band_ = frame_band;
        }
        pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(consumed));
    }
    if (agc_ == nullptr) {
        output.swap(agc_pending_);
        agc_pending_.clear();
        if (!agc_pending_bands_.empty()) {
            last_emitted_band_ = agc_pending_bands_.back();
        }
        if (output_bands != nullptr) {
            output_bands->swap(agc_pending_bands_);
        }
        agc_pending_bands_.clear();
    } else {
        const size_t samples = agc_pending_.size() / kAgcBlockSamples * kAgcBlockSamples;
        ApplyGain(agc_pending_.data(), samples);
        output.assign(agc_pending_.begin(),
                      agc_pending_.begin() + static_cast<std::ptrdiff_t>(samples));
        agc_pending_.erase(agc_pending_.begin(),
                           agc_pending_.begin() + static_cast<std::ptrdiff_t>(samples));
        if (samples > 0) {
            last_emitted_band_ = agc_pending_bands_[samples - 1];
        }
        if (output_bands != nullptr) {
            output_bands->assign(agc_pending_bands_.begin(),
                                 agc_pending_bands_.begin() + static_cast<std::ptrdiff_t>(samples));
        }
        agc_pending_bands_.erase(
            agc_pending_bands_.begin(),
            agc_pending_bands_.begin() + static_cast<std::ptrdiff_t>(samples));
    }
#if RODAKOS_VOICE_HAS_WAKE_AEC
    const auto profile = echo_filter_.profile_stats();
    stats_.nlms_us = profile.nlms_us;
    stats_.fft_us = profile.fft_us;
    stats_.mask_us = profile.mask_us;
    stats_.hb_us = profile.hb_us;
#endif
    stats_.process_us += static_cast<uint64_t>(esp_timer_get_time() - started_us);
}

void VoiceWakeFrontend::ApplyGain(int16_t* samples, size_t count) {
    for (size_t offset = 0; offset + kAgcBlockSamples <= count; offset += kAgcBlockSamples) {
        if (esp_agc_process(agc_, samples + offset, samples + offset,
                            static_cast<int>(kAgcBlockSamples), kSampleRate) < 0) {
            ++stats_.failures;
            continue;
        }
        ++stats_.agc_blocks;
    }
}

}  // namespace rodakos
