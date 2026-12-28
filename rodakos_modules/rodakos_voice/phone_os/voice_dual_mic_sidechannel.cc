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
constexpr unsigned kEvidence = 6;  // 48 ms at an 8 ms hop
constexpr unsigned kHold = 400 / 8;
constexpr unsigned kHoldLimit = 800 / 8;
constexpr unsigned kCooldown = (650 + 7) / 8;
constexpr float kPi = 3.14159265358979323846f;

// Two counts of FFT noise per bin, in the scaled power domain.
constexpr float kFloor = 4.f / (64.f * 64.f);

struct Band {
    Complex cross;
    float px, py;

    // Returns the joint power, negated for bins below the innovation gate.
    float Observe(Complex x, Complex y, float rate, float weight, bool trained,
                  size_t k, unsigned& low, unsigned& lateral, float& in_phase) {
        const float p = x.power();
        const float q = y.power();
        const auto measured = x * y.conjugate();
        const float energy = p + q;
        const float sx = px;
        const float sy = py;
        const auto prior = cross;
        const float total = sx + sy;
        const float expected = total * rate + kFloor;
        if (trained && energy > 4.f * expected) weight *= .0025f;
        px += weight * (p - px);
        py += weight * (q - py);
        cross = cross + (measured - cross) * weight;
        if (k < kFirstVoiceBin || k > kLastVoiceBin || energy <= .75f * expected ||
            std::min(p, q) < std::max(8.f * kFloor, .08f * energy)) return -energy;
        const float c = prior.power();
        const float dot2 = 2.f * (prior.re * measured.re + prior.im * measured.im);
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
        if (dot2 > .85f * (sx * q + sy * p)) return -energy;
        if (dot2 < .25f * (sx * q + sy * p) && c >= .55f * sx * sy) ++lateral;
        if (k <= 16 && energy > 2.f && energy >= 2.f * expected) ++low;
        // At or below 1.75 kHz, measure how much speech-band energy has
        // both a new direction and less than a quarter-cycle phase lag.
        if (k <= 28 && measured.re > 0.f) in_phase += energy;
        return energy;
    }
};

struct Analysis {
    alignas(16) int16_t history[8 * kTaps];
    alignas(16) int16_t path_x[kTaps], path_y[kTaps];
    alignas(16) int16_t ref[16];
    alignas(16) float recent[kTaps];
    alignas(16) int16_t block[2 * kFft];
    alignas(16) int16_t previous[kHop * 2];
    Band bands[kBins];
    dual_mic::Decimator input;
    float norm, sum, ref_mean;
    size_t pos, filled;
    uint32_t age, learned, run;
    unsigned phase, hold, remaining, cooldown;
    unsigned off_axis[kEvidence], low_band[kEvidence];
    float shares[kEvidence];
    bool transition, unity, idle;

    __attribute__((noinline)) static void CancelPath(
            int16_t* path, const int16_t* group, const int16_t* signal, int16_t* dst, float step) {
        int16_t gain[4];
        dual_mic::PredictQuad(path, group, signal, dst, gain, step);
        dual_mic::Adapt(path, group, gain);
    }

    __attribute__((noinline)) void CancelQuad() {
        int16_t x[4], y[4], loopback[4];
        dual_mic::Decimator::Filter(input.channels[0], x);
        dual_mic::Decimator::Filter(input.channels[1], y);
        dual_mic::Decimator::Filter(input.channels[2], loopback);
        const size_t first = filled % 8;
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
        norm = std::max(0.f, energy);
        if (!first) {
            pos = (pos + kTaps - 8) % kTaps;
            dual_mic::Rotate(path_x);
            dual_mic::Rotate(path_y);
        }
        int16_t* group = history + first * kTaps;
        for (size_t s = 0; s < 4; ++s) {
            const size_t start = 7 - first - s;
            ref[start] = ref[start + 8] = loopback[s];
            dual_mic::StorePhase(ref + start, group + kTaps * s + pos);
        }
        int16_t* dst = block + 2 * (filled + kHop);
        if (norm < kTaps * kMinReferencePower) {
            for (size_t s = 0; s < 4; ++s) {
                dst[2 * s] = x[s];
                dst[2 * s + 1] = y[s];
            }
        } else {
            // Q14 tap precision plus the 15-bit shift in the four-error update.
            const float step = (.14f * (1U << 29)) * FastRecip(norm + kTaps * 500.f * 500.f);
            CancelPath(path_x, group, x, dst, step);
            CancelPath(path_y, group, y, dst + 1, step);
        }
        filled += 4;
        phase = 0;
    }

    bool SpatialEvidence(unsigned lateral, unsigned low, float ratio) {
        // Limit one transient's contribution. A new run overwrites all
        // six slots before it can request a gain change.
        shares[run % kEvidence] = ratio;
        off_axis[run % kEvidence] = std::min(3U, lateral);
        low_band[run % kEvidence] = std::min(2U, low);
        if (run + 1 < kEvidence) return false;
        float total = 0.f;
        unsigned spatial = 0, low_count = 0;
        for (size_t i = 0; i < kEvidence; ++i) {
            total += shares[i];
            spatial += off_axis[i];
            low_count += low_band[i];
        }
        // Require a 15% mean share with sustained direction changes.
        // With fewer changes the innovating bins must carry a majority.
        return (spatial >= 6 && low_count >= 8 && total > .9f) ||
               (spatial >= 1 && low_count >= 2 && total > 3.0f);
    }

    void Advance(bool evidence, bool spatial, VoiceDualMicSidechannel::Stats& stats) {
        if (cooldown) --cooldown;
        if (hold) {
            --hold;
            --remaining;
            if (!hold) cooldown = kCooldown;
        }
        if (transition) {
            hold = remaining = 0;
            transition = false;
            evidence = false;
        }
        if (!evidence || age < kWarmup || cooldown) {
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
    alignas(16) int16_t twiddle[kFft];
    alignas(16) int16_t window[kFft * 2];
    uint8_t indices[kBins][2];
    float peaks[kLastVoiceBin + 2];  // One zero sentinel on either side of the band.
    Stats stats;

    void Init() {
        uint8_t reverse[kFft]{};
        for (size_t i = 0; i < kFft; ++i) {
            reverse[i] = static_cast<uint8_t>((reverse[i >> 1] >> 1) | ((i & 1) << 6));
            window[2 * i] = window[2 * i + 1] = static_cast<int16_t>(
                32767.f * std::sin(kPi * (static_cast<float>(i) + .5f) / kFft));
            if (i < kHop) {
                const float angle = kPi * reverse[i] / kFft;
                twiddle[2 * i] = static_cast<int16_t>(32767.f * std::cos(angle));
                twiddle[2 * i + 1] = static_cast<int16_t>(32767.f * std::sin(angle));
            }
        }
        for (size_t k = 0; k < kBins; ++k) {
            indices[k][0] = 2 * reverse[k];
            indices[k][1] = 2 * reverse[(kFft - k) % kFft];
        }
    }

    echo_analysis::StereoBin Unpack(size_t k) const {
        const auto* p = a.block + indices[k][0];
        const auto* q = a.block + indices[k][1];
        return dual_mic::Unpack(p, q);
    }

    bool Analyze(float power, bool& spatial) {
        dual_mic::Transform(a.block, twiddle);
        if (a.learned < 64) ++a.learned;
        const float weight = FastRecip(static_cast<float>(a.learned));
        a.ref_mean += weight * (power - a.ref_mean);
        const float rate = std::clamp((power + 2500.f) * FastRecip(a.ref_mean + 2500.f), .25f, 6.f);
        unsigned lateral = 0, votes = 0, low = 0;
        float strongest = 0.f, speech_power = 0.f, in_phase = 0.f;
        for (size_t k = 0; k < kBins; ++k) {
            const auto [x, y] = Unpack(k);
            const bool speech = k >= kFirstVoiceBin && k <= kLastVoiceBin;
            const float score = a.bands[k].Observe(x, y, rate, weight, a.learned > 10,
                                                   k, low, lateral, in_phase);
            if (speech) {
                const float energy = std::abs(score);
                strongest = std::max(strongest, energy);
                speech_power += energy;
                peaks[k] = std::max(0.f, score);
                votes += score > 0.f;
            }
        }
        if (votes < 3 || a.learned < 24 || strongest >= .78f * speech_power) return false;
        spatial = a.SpatialEvidence(lateral, low, in_phase * FastRecip(speech_power + 1.f));
        size_t last_peak = 0;
        float top = 0.f, second = 0.f, third = 0.f, total = 0.f;
        for (size_t k = kFirstVoiceBin; k <= kLastVoiceBin; ++k) {
            total += peaks[k];
            if (peaks[k] > peaks[k - 1] && peaks[k] >= peaks[k + 1] && k - last_peak >= 3) {
                float peak = peaks[k];
                if (peak > top) std::swap(top, peak);
                if (peak > second) std::swap(second, peak);
                third = std::max(third, peak);
                last_peak = k;
            }
        }
        // Reject flat broadband impulses and the leakage skirt of a single tone.
        return second > .02f * top && top + second + third > .30f * total;
    }

    // An unexcited reference cannot train the filters or count as evidence.
    // Keep the same quad boundaries even for a fragmented TDM read.
    bool QuietQuad() {
        if (a.norm >= kTaps * kMinReferencePower) return false;
        const auto* reference = a.input.channels[2] + 16;
        for (size_t i = 0; i < 8; ++i) {
            if (reference[i] > 40 || reference[i] < -40) return false;
        }
        if (!a.idle) {
            // Long intervals without drive need no echo prediction. Keep the
            // learned coefficients and the decision clock across pauses.
            std::memset(a.history, 0, sizeof(a.history));
            std::memset(a.recent, 0, sizeof(a.recent));
            std::memset(a.ref, 0, sizeof(a.ref));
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
            a.Advance(false, false, stats);
        }
        return true;
    }

    void Hop() {
        // Re-anchor the sliding norm so long quiet gaps do not retain cancellation drift.
        const float* current = a.recent;
        a.norm = echo_analysis::DotProduct(current, current, kTaps);
        const float power = (a.norm - a.sum * a.sum / kHop) / kHop;
        dual_mic::Window(a.block, a.previous, window);
        a.sum = 0.f;
        a.filled = 0;
        ++stats.hops;
        if (a.age < kWarmup) ++a.age;
        bool spatial = false;
        const bool evidence = power >= kMinReferencePower && Analyze(power, spatial);
        a.Advance(evidence, spatial, stats);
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
    state_->Init();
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
        a.run = a.hold = a.remaining = 0;
        a.unity = volume == 85;
        a.transition = true;
    }
    const int16_t* begin = tdm;
    while (frames) {
        a.transition |= gain_transition;
        const auto n = std::min<size_t>(8 - a.phase, frames);
        if (n == 8 && tdm - begin >= 8 && frames >= 16) a.input.PushInterior(tdm);
        else if (n == 8) a.input.PushBlock(tdm);
        else a.input.Push(tdm, a.phase, n);
        tdm += 4 * n;
        frames -= n;
        a.phase += n;
        if (a.phase == 8 && !state_->QuietQuad()) {
            a.idle = false;
            a.CancelQuad();
            if (a.filled == kHop) state_->Hop();
        }
    }
#if defined(ESP_PLATFORM) && RODAKOS_VOICE_HAS_DIAGNOSTICS
    const auto elapsed = static_cast<uint32_t>(esp_timer_get_time() - start);
    Stats& stats = state_->stats;
    ++stats.blocks;
    stats.total_wall_us += elapsed;
    stats.max_wall_us = std::max(stats.max_wall_us, elapsed);
#endif
    return a.hold != 0;
}

}  // namespace rodakos
