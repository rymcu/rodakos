#include "phone_os/wake_echo_filter.h"

#include "phone_os/wake_echo_mask.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>

#include <esp_heap_caps.h>
#include <esp_timer.h>
#ifdef ESP_PLATFORM
#include <dsps_dotprod.h>
#endif

namespace rodakos {
namespace {
constexpr size_t kTaps = 76;
constexpr size_t kSubHop = WakeEchoFilter::kHop / 2;
constexpr size_t kFft = kSubHop * 2;
constexpr size_t kBins = kSubHop + 1;
constexpr size_t kRawLpDelaySamples = 4 * kSubHop;
constexpr size_t kHbHistoryHops = 8;
constexpr float kPi = 3.14159265358979323846f;
// The calibration uses a 16 kHz, 256-sample power spectrum. Decimation
// keeps the 62.5 Hz bin spacing, and the twofold FFT scale keeps its units.
constexpr float kSpectrumSize = 256.f;
constexpr float kFloor = 49.f * kSpectrumSize;
constexpr float kOutputGain = 1.75f;
constexpr float kPeakLimit = 22000.f;

struct Pair {
    float x, y;
};

struct Complex {
    float re, im;

    Complex operator+(Complex b) const { return {re + b.re, im + b.im}; }
    Complex operator-(Complex b) const { return {re - b.re, im - b.im}; }
    Complex operator*(float f) const { return {re * f, im * f}; }
    Complex operator*(Complex b) const {
        return {re * b.re - im * b.im, re * b.im + im * b.re};
    }
    Complex conjugate() const { return {re, -im}; }
    float power() const { return re * re + im * im; }
};

float DotProduct76(const float* a, const float* b) {
#ifdef ESP_PLATFORM
    float out = 0.f;
    dsps_dotprod_f32(a, b, &out, static_cast<int>(kTaps));
    return out;
#else
    float acc = 0.f;
    for (size_t i = 0; i < kTaps; ++i) acc += a[i] * b[i];
    return acc;
#endif
}

float LogPower(float value) {
    // All arguments are 1 + nonnegative power ratios. A quadratic on the
    // normalized mantissa avoids a libm call per feature on the capture task.
    const float x = 1.f + value;
    uint32_t bits;
    std::memcpy(&bits, &x, sizeof(bits));
    const float u = static_cast<float>(bits & 0x7fffffu) * (1.f / 8388608.f);
    return static_cast<float>(bits >> 23) - 127.f + u * (1.3466f - .3466f * u);
}

float Level(float energy) {
    return std::min(9.f, .35f * LogPower(energy * (1.f / (10000.f * kSpectrumSize))));
}

struct Spectrum {
    float instant, smoothed, trend;
    float observed, expected, estimated;
};

struct Channel {
    float noise, snr, mean;
    Spectrum Observe(float power, float ratio, float step, bool trained) {
        const float expected = noise * ratio + kFloor;
        const float post = power / (expected + .1f);
        snr += .35f * (post - snr);
        const float b = LogPower(snr);
        mean += .2f * (b - mean);
        // A brief independent voice must not immediately become the echo floor.
        const float bounded = trained ? std::min(power, 3.f * (noise + expected)) : power;
        noise += step * (bounded - noise);
        return {std::min(9.f, LogPower(post)), std::min(9.f, b), std::min(9.f, mean),
                Level(power), Level(expected), Level(noise)};
    }
};

struct Features {
    Complex signal;
    Spectrum levels;
    float smooth_error, error, coherence, agreement;
};

struct Band {
    Channel primary, secondary;
    float primary_power, secondary_power;
    Complex covariance;
    Pair error;

    Features Observe(Complex x, Complex y, float ratio, float step, float weight,
                     float rate, size_t index, float* first, float* second) {
        const float p = x.power();
        const float q = y.power();
        const auto a = primary.Observe(p, ratio, step, index > 10);
        const auto b = secondary.Observe(q, ratio, step, index > 10);
        *first = a.smoothed;
        *second = b.smoothed;
        const Spectrum levels = {
            .5f * (a.instant + b.instant), .5f * (a.smoothed + b.smoothed), .5f * (a.trend + b.trend),
            .5f * (a.observed + b.observed), .5f * (a.expected + b.expected), .5f * (a.estimated + b.estimated)};

        // Residual energy shared by both channels tracks loudspeaker distortion
        // which is missing from the electrical reference.
        const Complex cross = x * y.conjugate();
        if (index >= 8) {
            weight *= std::clamp(4.f * (primary_power + secondary_power + 200.f * kSpectrumSize) *
                                 std::max(.25f, rate) / (p + q + 1.f), .005f, 1.f);
        }
        primary_power += weight * (p - primary_power);
        secondary_power += weight * (q - secondary_power);
        covariance = covariance + (cross - covariance) * weight;
        const float eps = .02f * (primary_power + secondary_power) + 150.f * kSpectrumSize;
        const float a0 = 1.f / (primary_power + eps);
        const float a1 = 1.f / (secondary_power + eps);
        const float c = covariance.power();
        const Complex dx = x - (covariance * a1) * y;
        const Complex dy = y - (covariance.conjugate() * a0) * x;
        const float u = dx.power() / (std::max(0.f, primary_power - c * a1) * rate + kFloor);
        const float v = dy.power() / (std::max(0.f, secondary_power - c * a0) * rate + kFloor);
        error.x += .5f * (u - error.x);
        error.y += .5f * (v - error.y);
        const float agree = 2.f * (cross.re * covariance.re + cross.im * covariance.im) /
                            std::sqrt((p + eps) * (q + eps)) * std::sqrt(a0 * a1);
        return {x + dx * .5f, levels,
                .5f * (std::min(9.f, LogPower(error.x)) + std::min(9.f, LogPower(error.y))),
                .5f * (std::min(9.f, LogPower(u)) + std::min(9.f, LogPower(v))),
                c * a0 * a1, std::clamp(agree, -2.f, 2.f)};
    }
};

struct Peaks {
    float first, second, third;
    void Add(float p) {
        if (p > first) std::swap(p, first);
        if (p > second) std::swap(p, second);
        third = std::max(third, p);
    }
    float mean() const { return (first + second + third) / 3.f; }
};

struct Frame {
    Features bands[kBins];
    float top, top_mean, mean, reference;
    float Adjacent(size_t k) const {
        return .5f * (bands[k ? k - 1 : k].levels.smoothed + bands[k < kSubHop ? k + 1 : k].levels.smoothed);
    }
};

// Unrolled 15-tap half-band FIR. Avoiding per-sample memmove keeps inner
// decimation and synthesis loops register-resident.
struct HalfBand {
    float even[8];
    float odd[4];

    float Advance(float sample) {
        const float e6 = even[6];
        const float e5 = even[5];
        const float e4 = even[4];
        const float e3 = even[3];
        const float e2 = even[2];
        const float e1 = even[1];
        const float e0 = even[0];
        even[7] = e6;
        even[6] = e5;
        even[5] = e4;
        even[4] = e3;
        even[3] = e2;
        even[2] = e1;
        even[1] = e0;
        even[0] = sample;
        return -.003651454f * (sample + e6) + .016179253f * (e0 + e5)
               - .068411777f * (e1 + e4) + .304947517f * (e2 + e3);
    }

    float Decimate(float a, float b) {
        const float o2 = odd[2];
        odd[3] = o2;
        odd[2] = odd[1];
        odd[1] = odd[0];
        odd[0] = a;
        return Advance(b) + .50187292f * o2;
    }

    Pair Interpolate(float sample) {
        const float a = 2.f * Advance(sample);
        return {a, 1.00374584f * even[3]};
    }
};

// Complementary 15-tap 16 kHz half-band high-pass (delta[n - 7] - h_lp[n]) matching
// x_hb's stopband (< 3.2 kHz), 4 kHz crossover, and unity > 4.8 kHz passband gain.
struct HalfBandHighPass {
    float z[14];

    float Filter(float sample) {
        const float y = .49812708f * z[6] - .304947517f * (z[5] + z[7]) +
                        .068411777f * (z[3] + z[9]) - .016179253f * (z[1] + z[11]) +
                        .003651454f * (sample + z[13]);
        for (size_t k = 13; k > 0; --k) z[k] = z[k - 1];
        z[0] = sample;
        return y;
    }
};

struct alignas(16) HotDynamic {
    HalfBand mic, other, loopback, synthesis, raw_synthesis;
    HalfBandHighPass ref_hp, other_hp;
    alignas(16) float samples[2 * kTaps];
    alignas(16) float path_x[kTaps];
    alignas(16) float path_y[kTaps];
    alignas(16) Complex block[kFft];
};

struct alignas(16) HotTables {
    alignas(16) Complex twiddle[kSubHop];
    alignas(16) float window[kFft];
    uint8_t reversed[kFft];
};

struct alignas(16) HotState {
    HotDynamic dyn;
    HotTables tables;
};

struct History {
    size_t pos;
    Pair previous[kSubHop];
    float previous_reference;
    Band bands[kBins];
    Frame frames[4];
    float overlap[kSubHop];
    float raw_lp_delay[kRawLpDelaySamples];
    float raw_mic_delay[WakeEchoFilter::kTotalDelay];
    size_t raw_mic_pos;
    float ref_hp_history[kHbHistoryHops];
    float other_hp_history[kHbHistoryHops];
    float nlms_echo_err;
    float hb_echo_ratio;
    float hb_floor;
    float hb_snr;
    float prev_hb_gain;
    size_t frame_index;
    float reference_power, reference_mean, joint_power, joint_mean, count, top_mean;
    float limiter;
};
}  // namespace

struct WakeEchoFilter::State {
    History h;
    alignas(16) HotState hot;
    float frequency[kBins];

    void ResetDynamic() {
        std::memset(&h, 0, sizeof(h));
        h.hb_echo_ratio = 1.f;
        h.hb_floor = 64.f;
        std::memset(&hot.dyn, 0, sizeof(hot.dyn));
    }

    void Init() {
        for (size_t i = 0; i < kFft; ++i) {
            hot.tables.window[i] = std::sin(kPi * (static_cast<float>(i) + .5f) / kFft);
            if (i < kSubHop) {
                const float angle = -2.f * kPi * static_cast<float>(i) / kFft;
                hot.tables.twiddle[i] = {std::cos(angle), std::sin(angle)};
            }
            if (i < kBins) {
                frequency[i] = LogPower(static_cast<float>(i) * 8000.f / (450.f * kFft));
            }
            hot.tables.reversed[i] =
                i ? static_cast<uint8_t>((hot.tables.reversed[i >> 1] >> 1) | ((i & 1) << 6)) : 0;
        }
        ResetDynamic();
    }

    // A private transform keeps the shared ESP-DSP FFT tables owned by ESP-SR.
    void Transform(bool inverse) {
        auto* blk = hot.dyn.block;
        const auto* rev = hot.tables.reversed;
        const auto* tw = hot.tables.twiddle;
        for (size_t i = 0; i < kFft; ++i) {
            if (i < rev[i]) std::swap(blk[i], blk[rev[i]]);
        }
        for (size_t half = 1; half < kFft; half *= 2) {
            const size_t step = kSubHop / half;
            for (size_t i = 0; i < kFft; i += 2 * half) {
                for (size_t j = 0; j < half; ++j) {
                    const Complex w = tw[j * step];
                    const auto a = blk[i + j];
                    const auto b = blk[i + j + half] * (inverse ? w.conjugate() : w);
                    blk[i + j] = a + b;
                    blk[i + j + half] = a - b;
                }
            }
        }
    }

    float Cancel(const int16_t* mr, const int16_t* other, size_t stride, float scale,
                 Mode mode, float* raw_lp_hop, float* raw_mic_hop,
                 float& ref_hp_energy, float& other_hp_energy) {
        auto& dyn = hot.dyn;
        const auto* win = hot.tables.window;
        float energy = 0.f;
        for (size_t j = 0; j < kTaps; ++j) energy += dyn.samples[j] * dyn.samples[j];
        float power = 0.f;
        ref_hp_energy = 0.f;
        other_hp_energy = 0.f;
        for (size_t i = 0; i < kSubHop; ++i) {
            const float m0 = static_cast<float>(mr[4 * i]);
            const float m1 = static_cast<float>(mr[4 * i + 2]);
            raw_mic_hop[2 * i] = m0 * scale;
            raw_mic_hop[2 * i + 1] = m1 * scale;

            const float r0 = static_cast<float>(mr[4 * i + 1]);
            const float r1 = static_cast<float>(mr[4 * i + 3]);
            const float hr0 = dyn.ref_hp.Filter(r0 * scale);
            const float hr1 = dyn.ref_hp.Filter(r1 * scale);
            ref_hp_energy += hr0 * hr0 + hr1 * hr1;

            const float o0 = static_cast<float>(other[2 * i * stride]);
            const float o1 = static_cast<float>(other[(2 * i + 1) * stride]);
            const float ho0 = dyn.other_hp.Filter(o0 * scale);
            const float ho1 = dyn.other_hp.Filter(o1 * scale);
            other_hp_energy += ho0 * ho0 + ho1 * ho1;

            const float r = dyn.loopback.Decimate(r0, r1);
            power += .5f * (r0 * r0 + r1 * r1);
            h.pos = h.pos ? h.pos - 1 : kTaps - 1;
            const float old = dyn.samples[h.pos];
            energy = std::max(0.f, energy + r * r - old * old);
            dyn.samples[h.pos] = dyn.samples[h.pos + kTaps] = r;
            const float* ref = dyn.samples + h.pos;

            // Pre-NLMS decimated primary microphone at identical input_scale feeds
            // the complementary raw low-pass subtraction branch.
            const float d_raw = dyn.mic.Decimate(m0, m1) * scale;
            raw_lp_hop[i] = d_raw;
            const float o_raw = dyn.other.Decimate(o0, o1) * scale;

            float a = d_raw;
            float b = o_raw;
            if (mode != Mode::kUnityReconstruction) {
                const float pred_a = DotProduct76(dyn.path_x, ref);
                const float pred_b = DotProduct76(dyn.path_y, ref);
                a -= pred_a;
                b -= pred_b;
                const float pred_power = .5f * (pred_a * pred_a + pred_b * pred_b);
                const float err_power = .5f * (a * a + b * b);
                if (h.frame_index < 16) {
                    h.nlms_echo_err += .1f * (err_power - h.nlms_echo_err);
                } else {
                    const float cap = 4.f * h.nlms_echo_err + 1.e4f;
                    h.nlms_echo_err += .02f * (std::min(err_power, cap) - h.nlms_echo_err);
                }
                float dt_scale = 1.f;
                if (h.frame_index >= 16 && pred_power > 2500.f) {
                    const float bound = 4.f * (h.nlms_echo_err + 2500.f);
                    if (err_power > bound) {
                        dt_scale = std::clamp(bound / (err_power + 1.f), .05f, 1.f);
                    }
                }
                const float step = (.15f * dt_scale) / (energy + kTaps * 500.f * 500.f);
                const float da = step * a;
                const float db = step * b;
                for (size_t j = 0; j < kTaps; ++j) {
                    dyn.path_x[j] += ref[j] * da;
                    dyn.path_y[j] += ref[j] * db;
                }
            }
            dyn.block[i] = {h.previous[i].x * win[i], h.previous[i].y * win[i]};
            dyn.block[kSubHop + i] = {a * win[kSubHop + i], b * win[kSubHop + i]};
            h.previous[i] = {a, b};
        }
        const float mean = (power + h.previous_reference) / kFft;
        h.previous_reference = power;
        return mean;
    }

    void Analyze(Frame& f, float power, Mode mode) {
        auto* blk = hot.dyn.block;
        h.count = .98f * h.count + 1.f;
        h.reference_power += .65f * (power - h.reference_power);
        h.reference_mean += (h.reference_power - h.reference_mean) / h.count;
        const float ratio = std::clamp((h.reference_power + 2500.f) / (h.reference_mean + 2500.f), .04f, 4.f);
        h.joint_power += .7f * (power - h.joint_power);
        h.joint_mean += (h.joint_power - h.joint_mean) / h.count;
        const float rate = std::clamp(h.joint_power / (h.joint_mean + 1.f), .04f, 6.f);
        const float spatial_weight = .5f * (std::pow(rate, .45f) + .6f) / h.count;
        Peaks first{}, second{};
        float sum = 0.f;
        for (size_t k = 0; k < kBins; ++k) {
            // One FFT carries the two real microphone signals as real and imaginary parts.
            const Complex u = blk[k];
            const Complex v = blk[(kFft - k) % kFft].conjugate();
            const Complex x = u + v;
            const Complex y = {u.im - v.im, v.re - u.re};
            float a, b;
            f.bands[k] = h.bands[k].Observe(x, y, ratio, 1.f / h.count, spatial_weight,
                                            rate, h.frame_index, &a, &b);
            if (mode == Mode::kUnityReconstruction) {
                f.bands[k].signal = x;
            }
            if (k >= 3 && k < 51) {
                first.Add(a);
                second.Add(b);
                sum += .5f * (a + b);
            }
        }
        f.top = .5f * (first.mean() + second.mean());
        h.top_mean += .4f * (f.top - h.top_mean);
        f.top_mean = h.top_mean;
        f.mean = sum / 48.f;
        f.reference = LogPower(h.reference_power * 1.e-6f);
    }

    void ApplyMask(const Frame& now, const Frame& next, const Frame& last, Mode mode,
                   float& upper_mid_mask, float& mean_mask) {
        auto* blk = hot.dyn.block;
        float upper_sum = 0.f;
        size_t upper_count = 0;
        float all_sum = 0.f;
        size_t all_count = 0;
        for (size_t k = 0; k < kBins; ++k) {
            const auto& f = now.bands[k];
            float mask = 1.f;
            if (mode != Mode::kUnityReconstruction) {
                const auto& a = f.levels;
                const auto& b = next.bands[k].levels;
                const float features[] = {
                    a.instant, a.smoothed, a.trend, now.Adjacent(k), a.observed, a.expected, a.estimated,
                    now.top, now.top_mean, now.mean, now.reference, frequency[k],
                    b.smoothed, b.instant, next.Adjacent(k), last.bands[k].levels.trend,
                    f.smooth_error, f.error, f.coherence, f.agreement};
                mask = wake_echo_mask::Predict(features);
                if (mode == Mode::kDualBandComplementary && k >= 36 &&
                    f.coherence < .48f && a.instant > a.trend + .4f) {
                    const float incoh = std::clamp((.48f - f.coherence) * 3.f, 0.f, 1.f);
                    const float burst = std::clamp(a.instant - a.trend - .4f, 0.f, 1.2f);
                    mask = std::max(mask, .24f * incoh * burst);
                }
            }
            if (k >= 3 && k <= 58) {
                all_sum += mask;
                ++all_count;
            }
            if (k >= 24 && k <= 60) {
                upper_sum += mask;
                ++upper_count;
            }
            blk[k] = f.signal * mask;
            if (k && k < kSubHop) blk[kFft - k] = blk[k].conjugate();
        }
        upper_mid_mask = upper_count ? upper_sum / static_cast<float>(upper_count) : 0.f;
        mean_mask = all_count ? all_sum / static_cast<float>(all_count) : 0.f;
    }

    void SynthesizeBands(size_t j, Mode mode, const float* raw_lp_hop, const float* raw_mic_hop,
                         float ref_hp_energy, float other_hp_energy, float upper_mid_mask,
                         int16_t* out, float& unity_max_err, float& hop_hb_gain) {
        auto& dyn = hot.dyn;
        const auto* win = hot.tables.window;
        hop_hb_gain = 0.f;
        float y_lp[kHop];
        float x_hb[kHop];
        float delayed_raw_buf[kHop];
        float* lp_slot = h.raw_lp_delay + (j % 4) * kSubHop;

        for (size_t i = 0; i < kSubHop; ++i) {
            const float sample =
                dyn.block[i].re * win[i] * (1.f / kSpectrumSize) + h.overlap[i];
            h.overlap[i] =
                dyn.block[kSubHop + i].re * win[kSubHop + i] * (1.f / kSpectrumSize);
            const Pair up = dyn.synthesis.Interpolate(j < 4 ? 0.f : sample);
            y_lp[2 * i] = j < 4 ? 0.f : up.x;
            y_lp[2 * i + 1] = j < 4 ? 0.f : up.y;

            const float delayed_lp = lp_slot[i];
            lp_slot[i] = raw_lp_hop[i];
            const Pair raw_up = dyn.raw_synthesis.Interpolate(delayed_lp);

            for (size_t sub = 0; sub < 2; ++sub) {
                const size_t idx = 2 * i + sub;
                const float delayed_raw = h.raw_mic_delay[h.raw_mic_pos];
                h.raw_mic_delay[h.raw_mic_pos] = raw_mic_hop[idx];
                if (++h.raw_mic_pos == kTotalDelay) h.raw_mic_pos = 0;
                delayed_raw_buf[idx] = delayed_raw;
                x_hb[idx] = delayed_raw - (sub == 0 ? raw_up.x : raw_up.y);
            }
        }

        h.ref_hp_history[j % kHbHistoryHops] = ref_hp_energy * (1.f / kHop);
        h.other_hp_history[j % kHbHistoryHops] = other_hp_energy * (1.f / kHop);

        if (mode == Mode::kUnityReconstruction) {
            float max_err = 0.f;
            for (size_t n = 0; n < kHop; ++n) {
                const float sum = y_lp[n] + x_hb[n];
                max_err = std::max(max_err, std::abs(sum - delayed_raw_buf[n]));
                out[n] = static_cast<int16_t>(
                    std::lround(std::clamp(sum, -32768.f, 32767.f)));
            }
            unity_max_err = std::max(unity_max_err, max_err);
            return;
        }

        float hb_gain = 0.f;
        if (mode == Mode::kDualBandComplementary && j >= 4) {
            float hb_power = 0.f;
            for (size_t n = 0; n < kHop; ++n) hb_power += x_hb[n] * x_hb[n];
            hb_power *= (1.f / kHop);

            float aligned_ref_hp = h.ref_hp_history[(j - 4) % kHbHistoryHops];
            if (j >= 5) {
                aligned_ref_hp = std::max(aligned_ref_hp, h.ref_hp_history[(j - 5) % kHbHistoryHops]);
            }
            if (j >= 6) {
                aligned_ref_hp = std::max(aligned_ref_hp, h.ref_hp_history[(j - 6) % kHbHistoryHops]);
            }

            if (aligned_ref_hp > 100.f) {
                const float inst_ratio = hb_power / (aligned_ref_hp + 100.f);
                if (j < 20 || upper_mid_mask < .20f) {
                    const float target = j < 20
                        ? std::min(inst_ratio, 8.f)
                        : std::min(inst_ratio, 2.2f * h.hb_echo_ratio + .05f);
                    const float alpha = j < 20 ? .25f : .06f;
                    h.hb_echo_ratio = std::clamp(
                        h.hb_echo_ratio + alpha * (target - h.hb_echo_ratio), .02f, 8.f);
                }
            }
            h.hb_floor = std::clamp(
                h.hb_floor + .03f * (std::min(hb_power, 3.f * h.hb_floor + 64.f) - h.hb_floor),
                25.f, 2500.f);

            const float expected_hb = h.hb_echo_ratio * aligned_ref_hp + h.hb_floor;
            const float post_snr = hb_power / (expected_hb + 1.f);

            // Asymmetric dual-mic boost only when the selected microphone leads `other`
            // in the same >3.5 kHz complementary band: an axial talker produces equal
            // energy on both mics (asym_ratio ~ 1, never penalized), and speaker-side
            // excess on `other` never boosts loudspeaker echo on `x_hb`.
            const float aligned_other_hp = h.other_hp_history[(j - 4) % kHbHistoryHops];
            const float asym_ratio = hb_power / (aligned_other_hp + 100.f);
            const float asym_boost = (asym_ratio > 2.2f && post_snr > 1.35f)
                ? std::min(.35f, .15f * (asym_ratio - 2.2f))
                : 0.f;

            const float excess = std::min(12.f, std::max(0.f, post_snr - 1.35f)) + asym_boost;
            h.hb_snr = .55f * h.hb_snr + .45f * excess;
            hb_gain = h.hb_snr / (1.f + h.hb_snr);
            if (aligned_ref_hp < 100.f && post_snr > 1.35f) {
                hb_gain = std::max(hb_gain, std::clamp(upper_mid_mask * 1.15f, 0.f, 1.f));
            }
            if (post_snr > 1.8f) {
                hb_gain = std::max(hb_gain, std::clamp((post_snr - 1.5f) / (post_snr + .5f), 0.f, .95f));
            }
            if (post_snr < 1.30f && upper_mid_mask < .12f) {
                hb_gain *= .15f;
            }
            hb_gain = std::clamp(hb_gain, 0.f, 1.f);
        }
        hop_hb_gain = hb_gain;

        const float prev_gain = j < 4 ? 0.f : h.prev_hb_gain;
        const float gain_step = (hb_gain - prev_gain) * (1.f / kHop);
        h.prev_hb_gain = hb_gain;

        float combined[kHop];
        float peak = 1.f;
        float g = prev_gain;
        for (size_t n = 0; n < kHop; ++n) {
            g += gain_step;
            const float sum = mode == Mode::kLowBandMaskOnly ? y_lp[n] : (y_lp[n] + g * x_hb[n]);
            combined[n] = sum;
            peak = std::max(peak, std::abs(sum));
        }

        // Single post-sum limiter leaves room for speech AGC without inter-band pumping.
        const float target_limiter = std::min(kOutputGain, kPeakLimit / peak);
        h.limiter = h.limiter ? std::min(target_limiter, h.limiter * 1.03f) : target_limiter;
        if (j < 4) {
            std::fill_n(out, kHop, int16_t{0});
        } else {
            for (size_t n = 0; n < kHop; ++n) {
                out[n] = static_cast<int16_t>(combined[n] * h.limiter);
            }
        }
    }

    void ProcessHop(const int16_t* mr, const int16_t* other, size_t stride, float scale,
                    Mode mode, int16_t* output, ProfileStats& profile,
                    float& unity_max_err, float& mean_mask, float& hop_hb_gain) {
        float raw_lp_hop[kSubHop];
        float raw_mic_hop[kHop];
        float ref_hp_energy = 0.f;
        float other_hp_energy = 0.f;

        const int64_t t0 = esp_timer_get_time();
        const float power = Cancel(mr, other, stride, scale, mode, raw_lp_hop, raw_mic_hop,
                                   ref_hp_energy, other_hp_energy);
        const int64_t t1 = esp_timer_get_time();
        Transform(false);
        const int64_t t2 = esp_timer_get_time();
        const size_t j = h.frame_index;
        Analyze(h.frames[j % 4], power, mode);
        float upper_mid_mask = 0.f;
        ApplyMask(h.frames[(j + 1) % 4], h.frames[(j + 3) % 4], h.frames[j % 4],
                  mode, upper_mid_mask, mean_mask);
        const int64_t t3 = esp_timer_get_time();
        Transform(true);
        const int64_t t4 = esp_timer_get_time();
        SynthesizeBands(j, mode, raw_lp_hop, raw_mic_hop, ref_hp_energy, other_hp_energy,
                        upper_mid_mask, output, unity_max_err, hop_hb_gain);
        const int64_t t5 = esp_timer_get_time();

        profile.nlms_us += static_cast<uint64_t>(std::max<int64_t>(0, t1 - t0));
        profile.fft_us += static_cast<uint64_t>(
            std::max<int64_t>(0, t2 - t1) + std::max<int64_t>(0, t4 - t3));
        profile.mask_us += static_cast<uint64_t>(std::max<int64_t>(0, t3 - t2));
        profile.hb_us += static_cast<uint64_t>(std::max<int64_t>(0, t5 - t4));
        ++profile.hops;
        ++h.frame_index;
    }
};

void WakeEchoFilter::FreeState::operator()(State* p) const {
    if (!p) return;
    p->~State();
    heap_caps_free(p);
}

bool WakeEchoFilter::Init() {
    if (!state_) {
        void* p = heap_caps_aligned_calloc(
            16, 1, sizeof(State), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!p) return false;
        state_.reset(new (p) State);
    }
    state_->Init();
    profile_ = {};
    last_unity_max_error_ = 0.f;
    last_mean_mask_ = 0.f;
    last_hb_gain_ = 0.f;
    return true;
}

void WakeEchoFilter::Stop() {
    state_.reset();
}

void WakeEchoFilter::Reset() {
    if (state_) state_->ResetDynamic();
    last_unity_max_error_ = 0.f;
    last_mean_mask_ = 0.f;
    last_hb_gain_ = 0.f;
}

bool WakeEchoFilter::Process(const int16_t* mr, const int16_t* other, size_t stride,
                             size_t count, float input_scale, int16_t* output) {
    if (!state_ || !mr || !other || !stride || !output || count % kHop != 0) return false;
    float unity_max_err = 0.f;
    float mean_mask_sum = 0.f;
    float max_hb_gain = 0.f;
    size_t hops = 0;
    for (size_t i = 0; i < count; i += kHop) {
        float hop_mask = 0.f;
        float hop_hb_gain = 0.f;
        state_->ProcessHop(mr + 2 * i, other + stride * i, stride, input_scale,
                           mode_, output + i, profile_, unity_max_err, hop_mask, hop_hb_gain);
        mean_mask_sum += hop_mask;
        max_hb_gain = std::max(max_hb_gain, hop_hb_gain);
        ++hops;
    }
    if (mode_ == Mode::kUnityReconstruction) {
        last_unity_max_error_ = std::max(last_unity_max_error_, unity_max_err);
    }
    if (hops > 0) {
        last_mean_mask_ = mean_mask_sum / static_cast<float>(hops);
        last_hb_gain_ = max_hb_gain;
    }
    return true;
}

}  // namespace rodakos
