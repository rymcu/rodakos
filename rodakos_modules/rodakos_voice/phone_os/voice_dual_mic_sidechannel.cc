#include "phone_os/voice_dual_mic_sidechannel.h"

#include "phone_os/voice_echo_analysis.h"
#include "phone_os/voice_features.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>

#include <esp_heap_caps.h>
#ifdef ESP_PLATFORM
#include <dsps_fft2r.h>
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
#include <esp_timer.h>
#endif
#endif

namespace rodakos {
namespace {
using echo_analysis::Complex;
using echo_analysis::FastRecip;
using echo_analysis::HalfBand;
using echo_analysis::kTaps;
constexpr size_t kHop = 64;
constexpr size_t kFft = 2 * kHop;
constexpr size_t kBins = kHop + 1;
constexpr uint32_t kWarmup = 55;  // 440 ms
constexpr unsigned kEvidence = 6;
constexpr unsigned kHold = 50;
constexpr unsigned kHoldLimit = 100;
constexpr unsigned kCooldown = (650 + 7) / 8;
constexpr float kPi = 3.14159265358979323846f;

// The two packed spectra use twice the DFT amplitude. A sine window has energy N/2.
constexpr float kFloor = 2.f * kFft * 16.f * 16.f;
constexpr float kInnovation = 12.f;

struct Band {
    Complex cross;
    float px, py;

    float Observe(Complex x, Complex y, float rate, float weight, bool trained) {
        const float p = x.power();
        const float q = y.power();
        const float eps = .01f * (px + py) + kFloor;
        const float ix = FastRecip(px + eps);
        const float iy = FastRecip(py + eps);
        const float c = cross.power();
        const float dx = (x - (cross * iy) * y).power();
        const float dy = (y - (cross.conjugate() * ix) * x).power();
        const float nx = std::max(0.f, px - c * iy) * rate + kFloor;
        const float ny = std::max(0.f, py - c * ix) * rate + kFloor;
        // Score against the previous speaker model. A loud syllable must not
        // teach the estimator its own direction, even over several adjacent hops.
        const float power = p + q;
        const float bound = 4.f * ((px + py) * rate + kFloor);
        if (trained && power > bound) weight *= .05f * bound * FastRecip(power);
        px += weight * (p - px);
        py += weight * (q - py);
        cross = cross + (x * y.conjugate() - cross) * weight;
        if (dx + dy < .25f * power || std::min(p, q) < kFloor * 4.f ||
            dx < kInnovation * nx || dy < kInnovation * ny) return 0.f;
        return power;
    }
};

struct Analysis {
    // Each phase has a mirrored reference ring. The S3 dot product falls back
    // to scalar loads for any reference pointer not aligned to 16 bytes.
    alignas(16) float history[4][2 * kTaps];
    alignas(16) float path_x[kTaps], path_y[kTaps];
    alignas(16) float block[2 * kFft];
    Complex previous[kHop];
    Band bands[kBins];
    HalfBand mic1, mic2, loopback;
    float ref[7], x[4], y[4];
    float norm, sum, squares, ref_mean;
    int16_t first[3];
    size_t pos, filled;
    uint32_t age, learned, run;
    unsigned phase, hold, remaining, cooldown;
    bool odd, transition, unity;

    void CancelQuad(const float* window) {
        pos = (pos + kTaps - 4) % kTaps;
        float ax[4], ay[4];
        for (size_t s = 0; s < 4; ++s) {
            float* r = history[s] + pos;
            const float sample = ref[s + 3];
            norm = std::max(0.f, norm + sample * sample - r[0] * r[0]);
            for (size_t i = 0; i < 4; ++i) r[i] = r[i + kTaps] = ref[s + 3 - i];
            const float a = x[s] - echo_analysis::DotProduct(path_x, r, kTaps);
            const float b = y[s] - echo_analysis::DotProduct(path_y, r, kTaps);
            const float step = .14f * FastRecip(norm + kTaps * 500.f * 500.f);
            ax[s] = step * a;
            ay[s] = step * b;
            const size_t i = filled + s;
            block[2 * i] = previous[i].re * window[i];
            block[2 * i + 1] = previous[i].im * window[i];
            block[2 * (i + kHop)] = a * window[i + kHop];
            block[2 * (i + kHop) + 1] = b * window[i + kHop];
            previous[i] = {a, b};
        }
        echo_analysis::AddScaledQuad(path_x, path_y, history[0] + pos, history[1] + pos,
                                     history[2] + pos, history[3] + pos,
                                     ax[0], ay[0], ax[1], ay[1], ax[2], ay[2], ax[3], ay[3]);
        for (size_t i = 0; i < 3; ++i) ref[i] = ref[i + 4];
        filled += 4;
        phase = 0;
    }

    void Advance(bool evidence, VoiceDualMicSidechannel::Stats& stats) {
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
        if (run < kEvidence) return;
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
    alignas(16) float twiddle[kFft];
    float window[kFft];
    uint8_t reverse[kFft];
    Stats stats;

    void Init() {
        for (size_t i = 0; i < kFft; ++i) {
            reverse[i] = static_cast<uint8_t>((reverse[i >> 1] >> 1) | ((i & 1) << 6));
            window[i] = std::sin(kPi * (static_cast<float>(i) + .5f) / kFft);
            if (i < kHop) {
                const float angle = kPi * reverse[i] / kFft;
                twiddle[2 * i] = std::cos(angle);
                twiddle[2 * i + 1] = std::sin(angle);
            }
        }
    }

    void Transform() {
        // Keep the ESP-SR process-wide FFT tables untouched. Both kernels
        // take private bit-reversed roots and return bit-reversed bins.
        float* data = a.block;
#if defined(ESP_PLATFORM) && dsps_fft2r_fc32_aes3_enabled
        dsps_fft2r_fc32_aes3_(data, kFft, twiddle);
#else
        for (size_t half = kHop; half > 0; half /= 2) {
            for (size_t i = 0, j = 0; i < kFft; i += 2 * half, ++j) {
                const Complex w{twiddle[2 * j], -twiddle[2 * j + 1]};
                for (size_t n = i; n < i + half; ++n) {
                    float* u = data + 2 * n;
                    float* v = u + 2 * half;
                    const Complex b = Complex{v[0], v[1]} * w;
                    v[0] = u[0] - b.re;
                    v[1] = u[1] - b.im;
                    u[0] += b.re;
                    u[1] += b.im;
                }
            }
        }
#endif
    }

    Complex Bin(size_t k) const {
        const float* p = a.block + 2 * reverse[k];
        return {p[0], p[1]};
    }

    bool Analyze(float power) {
        Transform();
        if (a.learned < 64) ++a.learned;
        const float weight = FastRecip(static_cast<float>(a.learned));
        a.ref_mean += weight * (power - a.ref_mean);
        const float rate = std::clamp((power + 2500.f) * FastRecip(a.ref_mean + 2500.f), .25f, 6.f);
        float previous = 0.f, left = 0.f;
        float top = 0.f, second = 0.f, third = 0.f, total = 0.f;
        size_t last_peak = 0;
        for (size_t k = 0; k < kBins; ++k) {
            const auto [x, y] = echo_analysis::Unpack(Bin(k), Bin(k ? kFft - k : 0));
            const float score = a.bands[k].Observe(x, y, rate, weight, a.learned > 10);
            if (k >= 4 && k <= 51) total += score;
            // Count separate peaks, not the contiguous leakage skirt of one tone.
            if (k >= 5 && k <= 52 && previous > left && previous >= score && k - last_peak >= 3) {
                float peak = previous;
                if (peak > top) std::swap(top, peak);
                if (peak > second) std::swap(second, peak);
                third = std::max(third, peak);
                last_peak = k;
            }
            left = previous;
            previous = score;
        }
        // A tap excites many bins with a flat spectrum. Its three strongest
        // peaks contain much less energy than three sustained voiced harmonics.
        return a.learned >= 24 && third > .025f * top && top + second + third > .32f * total;
    }

    void Hop() {
        // Re-anchor the sliding norm so long quiet gaps do not retain cancellation drift.
        const float* current = a.history[3] + a.pos;
        a.norm = echo_analysis::DotProduct(current, current, kTaps);
        const float power = (a.squares - a.sum * a.sum / kHop) / kHop;
        a.squares = a.sum = 0.f;
        a.filled = 0;
        ++stats.hops;
        if (a.age < kWarmup) ++a.age;
        a.Advance(power >= 64.f * 64.f && Analyze(power), stats);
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
        if (a.age || a.filled || a.phase || a.odd) ResetPlayback();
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
    for (size_t i = 0; i < frames; ++i, tdm += 4) {
        a.transition |= gain_transition;
        a.odd = !a.odd;
        if (a.odd) {
            std::copy_n(tdm, 3, a.first);
            continue;
        }
        const float r = a.loopback.Decimate(a.first[1], tdm[1]);
        a.x[a.phase] = a.mic1.Decimate(a.first[2], tdm[2]);
        a.y[a.phase] = a.mic2.Decimate(a.first[0], tdm[0]);
        a.ref[3 + a.phase] = r;
        a.sum += r;
        a.squares += r * r;
        if (++a.phase == 4) {
            a.CancelQuad(state_->window);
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
