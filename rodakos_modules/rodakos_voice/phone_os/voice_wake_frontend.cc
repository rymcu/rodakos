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
// BigSmart's measured speaker-to-mic acoustic path is <2 ms direct + <8 ms enclosure
// reflection. Filter length 2 (64 ms) covers >8x that tail while keeping 16 kHz ESP-SR
// AEC + AGC well within the <=15% single-core wake CPU budget.
constexpr int kAecFilterLength = 2;
// Skip both cancellers below about -60 dBFS once the echo tail has elapsed.
constexpr uint64_t kReferenceActiveEnergy = 1024;
constexpr size_t kAecHangoverSamples = kSampleRate;
constexpr size_t kGainSettleSamples = kSampleRate / 10;
constexpr uint32_t kPureEchoWarmupFrames = 8;
// Speech-recognition AGC: lift quiet distant speech toward -3 dBFS peaks with a limiter,
// without the nonlinear suppression of the voice-communication profile.
constexpr int kAgcCompressionGainDb = 9;
constexpr int kAgcTargetLevelDbfs = 3;

afe_aec_handle_t* Aec(void* handle) { return static_cast<afe_aec_handle_t*>(handle); }
}  // namespace

VoiceWakeFrontend::~VoiceWakeFrontend() { Stop(); }

bool VoiceWakeFrontend::Start(bool aec, bool agc) {
    if (aec_ != nullptr) afe_aec_destroy(Aec(aec_));
    aec_ = nullptr;
    aec_frame_ = 0;
    heap_caps_free(aec_output_);
    aec_output_ = nullptr;
    if (agc_ != nullptr) esp_agc_close(agc_);
    agc_ = nullptr;
    Reset();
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
    if (aec_ && aec_frame_ == WakeEchoFilter::kDelay) {
        if (!echo_filter_.Init()) {
            ESP_LOGW(TAG, "Dual-mic echo filter unavailable, using ESP-SR AEC");
        }
    } else {
        echo_filter_.Stop();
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
    agc_pending_pure_echo_.clear();
    last_emitted_band_ = SpeechBand::kNormal;
    last_gain_reduction_db_ = 0;
    gain_settle_samples_ = 0;
    prev_frame_in_energy_ = 0;
    prev_mean_ref_energy_ = 0;
    prev2_mean_ref_energy_ = 0;
    echo_res_ratio_ = 0.f;
    echo_ratio_frames_ = 0;
    echo_ratio_initialized_ = false;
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
                                std::vector<SpeechBand>* output_bands,
                                std::vector<uint8_t>* output_pure_echo) {
#if !(RODAKOS_VOICE_HAS_DIAGNOSTICS && RODAKOS_VOICE_HAS_WAKE_AEC)
    (void)trial;
#endif
#if !RODAKOS_VOICE_HAS_WAKE_AEC
    (void)other;
#endif
    const int64_t started_us = esp_timer_get_time();
    stats_.processed_samples += count;
    output.clear();
    if (output_bands != nullptr) output_bands->clear();
    if (output_pure_echo != nullptr) output_pure_echo->clear();
    if (gain_reduction_db != last_gain_reduction_db_) {
        last_gain_reduction_db_ = gain_reduction_db;
        gain_settle_samples_ = kGainSettleSamples;
        echo_ratio_initialized_ = false;
        echo_ratio_frames_ = 0;
        echo_res_ratio_ = 0.f;
        prev_frame_in_energy_ = 0;
        prev_mean_ref_energy_ = 0;
        prev2_mean_ref_energy_ = 0;
    }
    if (aec_ == nullptr) {
        agc_pending_.reserve(agc_pending_.size() + count);
        agc_pending_bands_.reserve(agc_pending_bands_.size() + count);
        agc_pending_pure_echo_.reserve(agc_pending_pure_echo_.size() + count);
        for (size_t i = 0; i < count; ++i) {
            agc_pending_.push_back(microphone[i * microphone_stride]);
        }
        agc_pending_bands_.insert(agc_pending_bands_.end(), count, SpeechBand::kNormal);
        agc_pending_pure_echo_.insert(agc_pending_pure_echo_.end(), count, uint8_t{0});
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
                echo_ratio_initialized_ = false;
                echo_ratio_frames_ = 0;
                echo_res_ratio_ = 0.f;
                prev_frame_in_energy_ = 0;
                prev_mean_ref_energy_ = 0;
                prev2_mean_ref_energy_ = 0;
                gain_settle_samples_ -= std::min(gain_settle_samples_, aec_frame_);
                for (size_t i = 0; i < aec_frame_; ++i) {
                    agc_pending_.push_back(pending_[consumed + i * 2]);
                }
                agc_pending_bands_.insert(
                    agc_pending_bands_.end(), aec_frame_, SpeechBand::kNormal);
                agc_pending_pure_echo_.insert(
                    agc_pending_pure_echo_.end(), aec_frame_, uint8_t{0});
                consumed += aec_frame_ * 2;
                continue;
            }
            const bool gain_settling = gain_settle_samples_ > 0;
            gain_settle_samples_ -= std::min(gain_settle_samples_, aec_frame_);
            const auto* frame = pending_.data() + consumed;
            size_t written = 0;
#if RODAKOS_VOICE_HAS_WAKE_AEC
            const bool prev_strong = strong_playback_;
            strong_playback_ = allow_dual && CancelStrongPlayback(
                frame, other + consumed / 2 * reference_stride, reference_stride, gain_reduction_db);
            if (strong_playback_ != prev_strong) {
                echo_ratio_initialized_ = false;
                echo_ratio_frames_ = 0;
                echo_res_ratio_ = 0.f;
            }
            if (strong_playback_) written = aec_frame_ * sizeof(int16_t);
#endif
            if (!written) written = afe_aec_process(Aec(aec_), frame, aec_output_);
            consumed += aec_frame_ * 2;
            if (written != aec_frame_ * sizeof(int16_t)) {
                // Keep the timeline: a failed frame passes the raw microphone through.
                ++stats_.failures;
                echo_ratio_initialized_ = false;
                echo_ratio_frames_ = 0;
                prev_frame_in_energy_ = 0;
                prev2_mean_ref_energy_ = prev_mean_ref_energy_;
                prev_mean_ref_energy_ = mean_ref_energy;
                for (size_t i = 0; i < aec_frame_; ++i) {
                    agc_pending_.push_back(pending_[consumed - aec_frame_ * 2 + i * 2]);
                }
                agc_pending_bands_.insert(
                    agc_pending_bands_.end(), aec_frame_, SpeechBand::kNormal);
                agc_pending_pure_echo_.insert(
                    agc_pending_pure_echo_.end(), aec_frame_, uint8_t{0});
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
            uint64_t frame_in_energy = 0;
            uint64_t frame_out_energy = 0;
            for (size_t i = 0; i < aec_frame_; ++i) {
                const int32_t in = pending_[consumed - aec_frame_ * 2 + i * 2];
                const int32_t out_sample = aec_output_[i];
                frame_in_energy += static_cast<uint64_t>(in * in);
                frame_out_energy += static_cast<uint64_t>(out_sample * out_sample);
            }
            stats_.aec_in_energy += frame_in_energy;
            stats_.aec_out_energy += frame_out_energy;

            bool pure_echo = false;
            bool ref_active = mean_ref_energy >= kReferenceActiveEnergy;
            bool fallback_or_onset = gain_settling;
            uint64_t aligned_in_energy = frame_in_energy;
            uint64_t aligned_ref_denom = std::max(mean_ref_energy, prev_mean_ref_energy_) + 256ULL;
#if RODAKOS_VOICE_HAS_WAKE_AEC
            if (slow_frames_ > 0 || (allow_dual && !strong_playback_) ||
                (strong_playback_ && !prev_strong)) {
                fallback_or_onset = true;
            }
            if (strong_playback_ && prev_strong) {
                // WakeEchoFilter has a 525-sample (~1 frame) pipeline delay, so aec_output_
                // emitted on this call belongs to the previous 512-sample input frame.
                ref_active = prev_mean_ref_energy_ >= kReferenceActiveEnergy;
                aligned_in_energy = prev_frame_in_energy_;
                aligned_ref_denom = std::max(prev_mean_ref_energy_, prev2_mean_ref_energy_) + 256ULL;
            }
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
            if (restored_tail_samples_ > 0) fallback_or_onset = true;
#endif
#endif
            if (ref_active && !fallback_or_onset) {
                const float in_ms = static_cast<float>(aligned_in_energy) / static_cast<float>(aec_frame_);
                const float out_ms = static_cast<float>(frame_out_energy) / static_cast<float>(aec_frame_);
                float passband_power_gain = 1.f;
                bool low_mask_ok = true;
#if RODAKOS_VOICE_HAS_WAKE_AEC
                if (strong_playback_) {
                    const float input_scale = gain_reduction_db == 12 ? 2.f : 1.f;
                    const float linear_gain = input_scale * 1.75f;
                    passband_power_gain = linear_gain * linear_gain;
                    low_mask_ok = echo_filter_.last_mean_mask() < .16f &&
                                  echo_filter_.last_peak_mask() < .42f &&
                                  echo_filter_.last_hb_gain() < .30f;
                }
#endif
                // At least 6 dB (4x power) true echo cancellation relative to passband gain.
                const bool attenuated = out_ms * 4.f <= in_ms * passband_power_gain + 64.f;
                const float r_res = (out_ms + 64.f) / static_cast<float>(aligned_ref_denom);
                if (echo_ratio_frames_ < kPureEchoWarmupFrames) {
                    if (attenuated && low_mask_ok) {
                        echo_res_ratio_ = echo_ratio_initialized_
                            ? (.75f * echo_res_ratio_ + .25f * r_res)
                            : r_res;
                        echo_ratio_initialized_ = true;
                        ++echo_ratio_frames_;
                    }
                } else if (attenuated && low_mask_ok &&
                           r_res <= 1.85f * echo_res_ratio_ + 2.5e-4f) {
                    echo_res_ratio_ += .08f * (r_res - echo_res_ratio_);
                    pure_echo = true;
                } else {
                    echo_res_ratio_ += .005f * (std::min(r_res, 1.5f * echo_res_ratio_) - echo_res_ratio_);
                }
            }
            prev_frame_in_energy_ = frame_in_energy;
            prev2_mean_ref_energy_ = prev_mean_ref_energy_;
            prev_mean_ref_energy_ = mean_ref_energy;

            agc_pending_.insert(agc_pending_.end(), aec_output_, aec_output_ + aec_frame_);
            agc_pending_bands_.insert(agc_pending_bands_.end(), aec_frame_, frame_band);
            agc_pending_pure_echo_.insert(
                agc_pending_pure_echo_.end(), aec_frame_, pure_echo ? uint8_t{1} : uint8_t{0});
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
        if (output_pure_echo != nullptr) {
            output_pure_echo->swap(agc_pending_pure_echo_);
        }
        agc_pending_pure_echo_.clear();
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
        if (output_pure_echo != nullptr) {
            output_pure_echo->assign(
                agc_pending_pure_echo_.begin(),
                agc_pending_pure_echo_.begin() + static_cast<std::ptrdiff_t>(samples));
        }
        agc_pending_pure_echo_.erase(
            agc_pending_pure_echo_.begin(),
            agc_pending_pure_echo_.begin() + static_cast<std::ptrdiff_t>(samples));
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
