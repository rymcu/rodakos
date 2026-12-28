#include "phone_os/voice_dual_mic_sidechannel.h"

#include "phone_os/voice_dual_mic_fft.h"
#include "phone_os/voice_echo_analysis.h"
#include "phone_os/voice_features.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>

#include <esp_heap_caps.h>
#if defined(ESP_PLATFORM) && RODAKOS_VOICE_HAS_DIAGNOSTICS
#include <esp_timer.h>
#endif

namespace rodakos {
// Only the single-capture host runner can vary this threshold.
#if defined(RODAKOS_HOST_DUAL_MIC_REPLAY) && !defined(ESP_PLATFORM)
float kInnovation = 3.f;
#else
constexpr float kInnovation = 3.f;
#endif

namespace {
using echo_analysis::Complex;
using echo_analysis::FastRecip;
using echo_analysis::kTaps;

constexpr size_t kHop = 64;
constexpr size_t kFft = 2 * kHop;
constexpr size_t kBins = kHop + 1;
static_assert(kFft == 128 && kTaps == kHop);
constexpr size_t kFirstVoiceBin = 4;  // 250 Hz
constexpr size_t kLastVoiceBin = 51;  // 3187.5 Hz
constexpr float kMinReferencePower = 64.f * 64.f;
constexpr uint32_t kWarmup = 55;  // 440 ms
constexpr unsigned kLearnedHops = 24;
constexpr unsigned kEvidence = 6;  // 48 ms at an 8 ms hop
constexpr unsigned kHold = 400 / 8;
constexpr unsigned kHoldLimit = 800 / 8;
constexpr unsigned kCooldown = (650 + 7) / 8;

// Two counts of FFT noise per bin, in the scaled power domain.
constexpr float kFloor = 4.f / (64.f * 64.f);

struct Direction {
    unsigned low = 0;
    unsigned lateral = 0;
    unsigned aligned = 0;
    float in_phase = 0.f;
};

struct Band {
    float px, py;
    Complex cross;

    // Returns the joint power, negated for bins below the innovation gate.
    float Observe(Complex x, Complex y, float rate, float weight, float burst,
                  size_t k, Direction& direction) {
        const float p = x.power();
        const float q = y.power();
        const float energy = p + q;
        const float sx = px;
        const float sy = py;
        const float total = sx + sy;
        const float expected = total * rate + kFloor;
        if (energy > 4.f * expected) weight = burst;
        px += weight * (p - px);
        py += weight * (q - py);
        const auto measured = x * y.conjugate();
        const auto prior = cross;
        cross = prior + (measured - prior) * weight;
        if (k < kFirstVoiceBin || k > kLastVoiceBin) return -energy;
        if (energy <= .75f * expected) return -energy;
        const auto small = std::min(p, q);
        if (small < .08f * energy || small < 8.f * kFloor) return -energy;
        const float phase = prior.re * measured.re + prior.im * measured.im;
        const float channels = sx * q + sy * p;
        if (phase > .425f * channels) return -energy;
        const float c = prior.power();
        const float dot2 = phase + phase;
        const float eps = .01f * total + kFloor;
        const float a = sx + eps;
        const float b = sy + eps;
        // Multiply |X - C Y / b|^2 and its expected error by b^2. The
        // reverse prediction uses conjugate(C) and a^2. Both inequalities
        // share the same real cross term and require no per-bin division.
        const float floor = kInnovation * kFloor;
        const float allowance = kInnovation * rate;
        const float common = c * allowance - dot2;
        if (b * ((p - floor - sx * allowance) * b + common) + c * q < 0.f ||
            a * ((q - floor - sy * allowance) * a + common) + c * p < 0.f) return -energy;
        if (phase < .125f * channels && c >= .55f * sx * sy) ++direction.lateral;
        if (k <= 16 && energy > 2.f && energy >= 2.f * expected) ++direction.low;
        // At or below 1.75 kHz, measure how much speech-band energy has
        // both a new direction and less than a quarter-cycle phase lag.
        if (k <= 28 && measured.re > 0.f) {
            direction.in_phase += energy;
            ++direction.aligned;
        }
        return energy;
    }
};

struct Analysis {
    float norm, sum, ref_mean;
    size_t filled;
    uint32_t age, learned, run;
    unsigned phase, hold, remaining, cooldown;
    struct Evidence {
        float score, in_phase;
        uint8_t lateral, low;
        bool third, broadband;
    } evidence[kEvidence];
    bool transition, unity, idle;
#if RODAKOS_VOICE_HAS_DIAGNOSTICS || (defined(RODAKOS_HOST_DUAL_MIC_REPLAY) && !defined(ESP_PLATFORM))
    uint8_t reference_run;
#endif

    dual_mic::Paths paths;
    dual_mic::MicHistory microphones;
    alignas(16) float recent[kTaps];
    alignas(16) int16_t block[2 * kFft];
    alignas(16) int16_t previous[kHop * 2];
    Band bands[kBins];
    dual_mic::Decimator input;

    __attribute__((noinline)) void CancelQuad(const int16_t* raw) {
        dual_mic::Decimated samples;
        dual_mic::Decimator::Filter(samples, raw);
        const auto* loopback = samples.reference;
        float energy = norm;
        float dc = sum;
        for (size_t j = 0; j < 4; ++j) {
            const float sample = static_cast<float>(loopback[j]);
            const float old = recent[filled + j];
            dc += sample;
            energy += sample * sample - old * old;
            recent[filled + j] = sample;
        }
        sum = dc;
        const float reference_power = std::max(0.f, energy);
        norm = reference_power;
        paths.Append(loopback);
        int16_t* dst = block + 2 * (filled + kHop);
        microphones.Filter(samples, dst);
        if (reference_power < kTaps * kMinReferencePower) {
            paths.Rotate();
        } else {
            // Q14 tap precision plus the 15-bit shift in the four-error update.
            const float step = (.14f * (1U << 29)) * FastRecip(reference_power + kTaps * 500.f * 500.f);
            alignas(16) int16_t estimate[8], gains[8];
            paths.Predict(estimate);
            dual_mic::Errors(dst, estimate, gains, step);
            paths.Adapt(gains);
        }
        filled += 4;
        phase = 0;
    }

    bool SpatialEvidence(const Direction& direction, float power, float speech_power,
                         bool third_peak, bool broadband) {
        // A difference tone can dominate the power ratio in just a few bins.
        const float coverage = static_cast<float>(std::min(12U, direction.aligned));
        const float share = direction.in_phase * FastRecip(speech_power + 1.f);
        const float confidence = std::max(1.f, 2.f - power * (1.f / (512.f * 512.f)));
        evidence[run % kEvidence] = {
            coverage * share * confidence, direction.in_phase,
            static_cast<uint8_t>(std::min(3U, direction.lateral)),
            static_cast<uint8_t>(std::min(2U, direction.low)), third_peak, broadband};
        // A new run overwrites all six slots before it can request a gain change.
        if (run + 1 < kEvidence) return false;
        float total = 0.f, peak = 0.f;
        unsigned wide = 0;
        unsigned spatial = 0, low_count = 0, peaks = 0;
        for (const auto& item : evidence) {
            total += item.score;
            peak = std::max(peak, item.in_phase);
            spatial += item.lateral;
            low_count += item.low;
            peaks += item.third;
            wide += item.broadband;
        }
        // A fading strike can stay above the noise floor for six hops.
        // One broadband hop can also be the onset of a sustained vowel.
        if (peaks < 3 || direction.in_phase < (wide >= 2 ? .625f : .2f) * peak) return false;
        return (spatial >= 12 && low_count >= 10 && total > 20.f) ||
               (spatial >= 1 && low_count >= 2 && total > 40.f);
    }


    void Advance(bool reference, bool evidence, bool spatial,
                 VoiceDualMicSidechannel::Stats& stats) {
        if (cooldown) --cooldown;
        if (hold) {
            --hold;
            --remaining;
            if (!hold) cooldown = kCooldown;
        }
        if (transition) {
            hold = remaining = 0;
            transition = false;
            reference = false;
        }
        const bool ready = reference && age >= kWarmup && learned >= kLearnedHops && !cooldown;
#if RODAKOS_VOICE_HAS_DIAGNOSTICS || (defined(RODAKOS_HOST_DUAL_MIC_REPLAY) && !defined(ESP_PLATFORM))
        // A silent or disconnected loopback must not count as a negative trial.
        if (!ready) reference_run = 0;
        else if (reference_run < kEvidence - 1) ++reference_run;
        else ++stats.reference_windows;
#endif
        if (!ready || !evidence) {
            run = 0;
            return;
        }
        ++stats.evidence_hops;
        stats.longest_run = std::max(stats.longest_run, ++run);
        if (run < kEvidence || !spatial) return;
        if (!hold) {
            ++stats.candidates;
            remaining = kHoldLimit;
        }
        hold = std::min(kHold, remaining);
    }
};
}  // namespace

struct VoiceDualMicSidechannel::State {
    Analysis a;
    dual_mic::FftTables tables = dual_mic::kTables;
    static constexpr size_t kSpeechBins = kLastVoiceBin - kFirstVoiceBin + 1;
    float peaks[kSpeechBins];
    uint8_t bins[kSpeechBins];
    Stats stats;

    echo_analysis::StereoBin Unpack(size_t k) const {
        const auto* p = a.block + tables.indices[k][0];
        const auto* q = a.block + tables.indices[k][1];
        return dual_mic::Unpack(p, q);
    }

    bool Analyze(float power, bool& spatial) {
        dual_mic::Transform(a.block, tables.twiddle);
        if (a.learned < 64) ++a.learned;
        const float weight = FastRecip(static_cast<float>(a.learned));
        a.ref_mean += weight * (power - a.ref_mean);
        const float rate = std::clamp((power + 2500.f) * FastRecip(a.ref_mean + 2500.f), .25f, 6.f);
        // An abrupt independent source must not retrain the loudspeaker baseline.
        const float burst = a.learned > 10 ? .0025f * weight : weight;
        Direction direction;
        unsigned votes = 0;
        float strongest = 0.f, speech_power = 0.f, low_power = 0.f;
        for (size_t k = 0; k < kBins; ++k) {
            const auto [x, y] = Unpack(k);
            const bool speech = k >= kFirstVoiceBin && k <= kLastVoiceBin;
            const float score = a.bands[k].Observe(x, y, rate, weight, burst, k, direction);
            if (k < kFirstVoiceBin) low_power -= score;
            if (speech) {
                const float energy = std::abs(score);
                strongest = std::max(strongest, energy);
                speech_power += energy;
                if (score > 0.f) {
                    peaks[votes] = score;
                    bins[votes++] = static_cast<uint8_t>(k);
                }
            }
        }
        // A bass pulse can excite several harmonics above the voice-band floor.
        if (low_power > speech_power || votes < 3 || a.learned < kLearnedHops ||
            strongest >= .78f * speech_power) return false;
        size_t last_peak = 0;
        float top = 0.f, second = 0.f, third = 0.f, total = 0.f;
        // Missing bins are zero. Keep adjacent-bin comparisons and peak
        // spacing in frequency order even when the candidate list is sparse.
        for (size_t j = 0; j < votes; ++j) {
            const size_t k = bins[j];
            float peak = peaks[j];
            total += peak;
            if (k - last_peak >= 3 &&
                (j == 0 || bins[j - 1] != k - 1 || peak > peaks[j - 1]) &&
                (j + 1 == votes || bins[j + 1] != k + 1 || peak >= peaks[j + 1])) {
                if (peak > top) std::swap(top, peak);
                if (peak > second) std::swap(second, peak);
                third = std::max(third, peak);
                last_peak = k;
            }
        }
        // Reject flat broadband impulses and the leakage skirt of a single tone.
        if (second <= .02f * top || top + second + third <= .30f * total) return false;
        const bool distinct = third > .0625f * top && third > .0125f * speech_power;
        spatial = a.SpatialEvidence(direction, power, speech_power, distinct, votes > 32);
        return true;
    }

    // An unexcited reference cannot train the filters or count as evidence.
    // Keep the same quad boundaries even for a fragmented TDM read.
    __attribute__((noinline)) bool QuietQuad(const int16_t* raw) {
        if (!dual_mic::Decimator::QuietReference(raw)) return false;
        if (!a.idle) {
            // Long intervals without drive need no echo prediction. Keep the
            // learned coefficients and the decision clock across pauses.
            a.paths.ClearHistory();
            a.microphones = {};
            std::memset(a.recent, 0, sizeof(a.recent));
            std::memset(a.block, 0, sizeof(a.block));
            std::memset(a.previous, 0, sizeof(a.previous));
            std::memset(&a.input, 0, sizeof(a.input));
            a.sum = a.norm = 0;
            a.idle = true;
        }
        a.filled += 4;
        a.phase = 0;
        if (a.filled == kHop) {
            a.filled = 0;
            if (a.age < kWarmup) ++a.age;
            ++stats.hops;
            a.Advance(false, false, false, stats);
        }
        return true;
    }

    void Hop() {
        // Re-anchor the sliding norm so long quiet gaps do not retain cancellation drift.
        const float* current = a.recent;
        a.norm = echo_analysis::DotProduct(current, current, kTaps);
        const float power = (a.norm - a.sum * a.sum / kHop) / kHop;
        dual_mic::Window(a.block, a.previous, tables.window);
        a.sum = 0.f;
        a.filled = 0;
        ++stats.hops;
        if (a.age < kWarmup) ++a.age;
        bool spatial = false;
        const bool reference = power >= kMinReferencePower;
        const bool evidence = reference && Analyze(power, spatial);
        a.Advance(reference, evidence, spatial, stats);
    }
};

VoiceDualMicSidechannel::~VoiceDualMicSidechannel() { Stop(); }

bool VoiceDualMicSidechannel::Start(bool four_slot) {
    static_assert(sizeof(State) <= 7 * 1024);
    Stop();
    if (!four_slot) return false;
    void* memory = heap_caps_aligned_calloc(16, 1, sizeof(State), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!memory) return false;
    state_ = new (memory) State{};
    return true;
}

void VoiceDualMicSidechannel::Stop() {
    if (state_) {
        state_->~State();
        heap_caps_free(state_);
        state_ = nullptr;
    }
}

void VoiceDualMicSidechannel::ResetPlayback() {
    if (state_) std::memset(&state_->a, 0, sizeof(Analysis));
}

VoiceDualMicSidechannel::Stats VoiceDualMicSidechannel::stats() const {
    return state_ ? state_->stats : Stats{};
}

bool VoiceDualMicSidechannel::Process(const int16_t* tdm, size_t frames, int volume,
                                      bool playback_active, bool gain_transition) {
    if (!state_) return false;
    Analysis& a = state_->a;
    if (!tdm || !playback_active || volume < 85) {
        if (a.age || a.filled || a.phase) ResetPlayback();
        return false;
    }
#if defined(ESP_PLATFORM) && RODAKOS_VOICE_HAS_DIAGNOSTICS
    const int64_t start = esp_timer_get_time();
#endif
    // An observation at the unity-gain boundary must never turn into a live
    // request when the user raises the volume into the conditioned range.
    if (gain_transition || a.unity != (volume == 85)) {
        if (a.hold) a.cooldown = kCooldown;
        a.run = a.hold = a.remaining = 0;
        a.unity = volume == 85;
        a.transition = true;
    }
    // Borrow only whole, 8-byte-aligned frames from this read. After a
    // pause, rebuild two groups of history before using the raw window.
    const int16_t* begin = tdm;
    const bool aligned = (reinterpret_cast<uintptr_t>(tdm) & 7U) == 0;
    while (frames) {
        a.transition |= gain_transition;
        const int16_t* raw;
        if (aligned && tdm - begin >= 64 && frames >= 8) {
            raw = tdm - 64;
            tdm += 32;
            frames -= 8;
        } else {
            const auto n = std::min<size_t>(8 - a.phase, frames);
            a.input.Push(tdm, a.phase, n);
            tdm += 4 * n;
            frames -= n;
            a.phase += n;
            if (a.phase != 8) continue;
            raw = a.input.buffer;
        }
        if (a.norm < kTaps * kMinReferencePower && state_->QuietQuad(raw)) {
            begin = tdm;
            continue;
        }
        a.idle = false;
        a.CancelQuad(raw);
        if (raw == a.input.buffer || frames < 8) a.input.Remember(raw);
        if (a.filled == kHop) state_->Hop();
    }
#if defined(ESP_PLATFORM) && RODAKOS_VOICE_HAS_DIAGNOSTICS
    const auto elapsed = static_cast<uint32_t>(esp_timer_get_time() - start);
    Stats& stats = state_->stats;
    ++stats.blocks;
    if (elapsed >= 350) ++stats.wall_ge_350us;
    stats.total_wall_us += elapsed;
    stats.max_wall_us = std::max(stats.max_wall_us, elapsed);
#endif
    return a.hold != 0;
}

}  // namespace rodakos
