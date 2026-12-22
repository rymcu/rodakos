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
#ifdef __XTENSA__
#include <xtensa/config/core-isa.h>
#endif

namespace rodakos {
namespace {
constexpr size_t kTaps = 64;
constexpr size_t kTapRing = kTaps + 4;
constexpr size_t kHbTaps = 12;
constexpr size_t kHbRing = kHbTaps + 4;
constexpr size_t kSubHop = WakeEchoFilter::kHop / 2;
constexpr size_t kFft = kSubHop * 2;
constexpr size_t kBins = kSubHop + 1;
constexpr size_t kRawLpDelaySamples = 4 * kSubHop;
// RefHighPass3 has a 1-sample center tap delay; 2-sample pre-causal margin
// places causal high-band NLMS taps 0..11 across lags [-2, +9] samples relative to x_hb.
constexpr size_t kHbRefDelaySamples = WakeEchoFilter::kTotalDelay - 1 - 2;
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

float DotProduct(const float* a, const float* b, size_t len) {
#ifdef ESP_PLATFORM
    float out = 0.f;
    dsps_dotprod_f32(a, b, &out, static_cast<int>(len));
    return out;
#else
    float acc0 = 0.f, acc1 = 0.f, acc2 = 0.f, acc3 = 0.f;
    for (size_t i = 0; i < len; i += 4) {
        acc0 += a[i] * b[i];
        acc1 += a[i + 1] * b[i + 1];
        acc2 += a[i + 2] * b[i + 2];
        acc3 += a[i + 3] * b[i + 3];
    }
    return (acc0 + acc1) + (acc2 + acc3);
#endif
}

#define RODAKOS_WAKE_STAGE_NOINLINE __attribute__((noinline))
#define RODAKOS_WAKE_ALWAYS_INLINE __attribute__((always_inline)) inline

RODAKOS_WAKE_ALWAYS_INLINE uint32_t FloatToBits(float x) {
#if defined(__XTENSA__) && defined(XCHAL_HAVE_FP) && XCHAL_HAVE_FP
    uint32_t bits;
    asm("rfr %0, %1" : "=a"(bits) : "f"(x));
    return bits;
#else
    return __builtin_bit_cast(uint32_t, x);
#endif
}

RODAKOS_WAKE_ALWAYS_INLINE float BitsToFloat(uint32_t bits) {
#if defined(__XTENSA__) && defined(XCHAL_HAVE_FP) && XCHAL_HAVE_FP
    float x;
    asm("wfr %0, %1" : "=f"(x) : "a"(bits));
    return x;
#else
    return __builtin_bit_cast(float, bits);
#endif
}

RODAKOS_WAKE_ALWAYS_INLINE float FastRecip(float x) {
    float r = BitsToFloat(0x7ef311c3u - FloatToBits(x));
    r = r * (2.f - x * r);
    return r * (2.f - x * r);
}

RODAKOS_WAKE_ALWAYS_INLINE float FastInvSqrt(float x) {
    const float xhalf = .5f * x;
    float r = BitsToFloat(0x5f3759dfu - (FloatToBits(x) >> 1));
    r = r * (1.5f - xhalf * r * r);
    return r * (1.5f - xhalf * r * r);
}

RODAKOS_WAKE_ALWAYS_INLINE float FastPow045(float x) {
    // x is clamped to [0.04, 6.0]. Fast IEEE log2/exp2 avoids a Flash libm powf call.
    const uint32_t bits = FloatToBits(x);
    const float u = static_cast<float>(bits & 0x7fffffu) * (1.f / 8388608.f);
    const float lg2 = static_cast<float>(static_cast<int32_t>(bits >> 23) - 127) +
                      u * (1.3466f - .3466f * u);
    const float y = .45f * lg2;
    const int32_t yi = y >= 0.f ? static_cast<int32_t>(y) : static_cast<int32_t>(y) - 1;
    const float yf = y - static_cast<float>(yi);
    const float mant = 1.f + yf * (.69315f + yf * (.24023f + .06662f * yf));
    const uint32_t ebits = static_cast<uint32_t>(yi + 127) << 23;
    return BitsToFloat(ebits) * mant;
}

RODAKOS_WAKE_ALWAYS_INLINE float LogPower(float value) {
    // All arguments are 1 + nonnegative power ratios. A quadratic on the
    // normalized mantissa avoids a libm call per feature on the capture task.
    const uint32_t bits = FloatToBits(1.f + value);
    const float u = static_cast<float>(bits & 0x7fffffu) * (1.f / 8388608.f);
    return static_cast<float>(bits >> 23) - 127.f + u * (1.3466f - .3466f * u);
}

RODAKOS_WAKE_ALWAYS_INLINE float Level(float energy) {
    return std::min(9.f, .35f * LogPower(energy * (1.f / (10000.f * kSpectrumSize))));
}

struct Spectrum {
    float instant, smoothed, trend;
    float observed, expected, estimated;
};

struct Channel {
    float noise, snr, mean;
    RODAKOS_WAKE_ALWAYS_INLINE Spectrum Observe(float power, float ratio, float step, bool trained) {
        const float expected = noise * ratio + kFloor;
        const float post = power * FastRecip(expected + .1f);
        snr += .35f * (post - snr);
        const float b = LogPower(snr);
        mean += .2f * (b - mean);
        if (!trained || power <= 2.5f * expected) {
            noise += step * (power - noise);
        } else {
            // Modulated pure echo stays within ~2.5x expected; strong near-end speech bursts
            // adapt slowly so repeated utterances over 45+ s never ratchet `noise` upward.
            const float bounded = std::min(power, 2.2f * expected);
            noise += (step * .08f) * (bounded - noise);
        }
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

    RODAKOS_WAKE_ALWAYS_INLINE Features Observe(
        Complex x, Complex y, float ratio, float step, float weight,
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
                                 std::max(.25f, rate) * FastRecip(p + q + 1.f), .005f, 1.f);
        }
        primary_power += weight * (p - primary_power);
        secondary_power += weight * (q - secondary_power);
        covariance = covariance + (cross - covariance) * weight;
        const float eps = .02f * (primary_power + secondary_power) + 150.f * kSpectrumSize;
        const float denom0 = primary_power + eps;
        const float denom1 = secondary_power + eps;
        const float a0 = FastRecip(denom0);
        const float a1 = FastRecip(denom1);
        const float c = covariance.power();
        const float coh = c * a0 * a1;
        const Complex dx = x - (covariance * a1) * y;
        const Complex dy = y - (covariance.conjugate() * a0) * x;
        const float u = dx.power() * FastRecip(std::max(0.f, primary_power - c * a1) * rate + kFloor);
        const float v = dy.power() * FastRecip(std::max(0.f, secondary_power - c * a0) * rate + kFloor);
        error.x += .5f * (u - error.x);
        error.y += .5f * (v - error.y);
        const float inv_pq = FastInvSqrt((p + eps) * (q + eps));
        const float inv_ab = FastInvSqrt(denom0 * denom1);
        const float agree = 2.f * (cross.re * covariance.re + cross.im * covariance.im) *
                            inv_pq * inv_ab;
        return {x + dx * .5f, levels,
                .5f * (std::min(9.f, LogPower(error.x)) + std::min(9.f, LogPower(error.y))),
                .5f * (std::min(9.f, LogPower(u)) + std::min(9.f, LogPower(v))),
                coh, std::clamp(agree, -2.f, 2.f)};
    }
};

struct Peaks {
    float first, second, third;
    RODAKOS_WAKE_ALWAYS_INLINE void Add(float p) {
        if (p > first) std::swap(p, first);
        if (p > second) std::swap(p, second);
        third = std::max(third, p);
    }
    RODAKOS_WAKE_ALWAYS_INLINE float mean() const { return (first + second + third) * (1.f / 3.f); }
};

// Contiguous arrays for instant/smoothed/trend keep neighbor lookups sequential in cache.
struct Frame {
    float instant[kBins];
    float smoothed[kBins];
    float trend[kBins];
    float observed[kBins];
    float expected[kBins];
    float estimated[kBins];
    float smooth_error[kBins];
    float error[kBins];
    float coherence[kBins];
    float agreement[kBins];
    Complex signal[kBins];
    float top, top_mean, mean, reference;

    RODAKOS_WAKE_ALWAYS_INLINE float Adjacent(size_t k) const {
        return .5f * (smoothed[k ? k - 1 : k] + smoothed[k < kSubHop ? k + 1 : k]);
    }
};

// Unrolled 15-tap half-band FIR. Avoiding per-sample memmove keeps inner
// decimation and synthesis loops register-resident.
struct HalfBand {
    float even[8];
    float odd[4];

    RODAKOS_WAKE_ALWAYS_INLINE float Advance(float sample) {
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

    RODAKOS_WAKE_ALWAYS_INLINE float Decimate(float a, float b) {
        const float o2 = odd[2];
        odd[3] = o2;
        odd[2] = odd[1];
        odd[1] = odd[0];
        odd[0] = a;
        return Advance(b) + .50187292f * o2;
    }

    RODAKOS_WAKE_ALWAYS_INLINE Pair Interpolate(float sample) {
        const float a = 2.f * Advance(sample);
        return {a, 1.00374584f * even[3]};
    }
};

// Symmetric 3-tap second-difference 16 kHz high-pass ([-0.25, +0.50, -0.25], 1-sample
// center delay) extracts > 3.5 kHz speaker treble reference in 3 FPU ops/sample.
struct RefHighPass3 {
    float z1, z2;

    RODAKOS_WAKE_ALWAYS_INLINE float Filter(float sample) {
        const float y = .5f * z1 - .25f * (sample + z2);
        z2 = z1;
        z1 = sample;
        return y;
    }
};

struct alignas(16) HotDynamic {
    HalfBand mic, other, loopback, synthesis, raw_synthesis;
    RefHighPass3 ref_hp;
    float prev_other_scaled;
    alignas(16) float samples[2 * kTapRing];
    alignas(16) float path_x[kTaps];
    alignas(16) float path_y[kTaps];
    alignas(16) float hb_samples[2 * kHbRing];
    alignas(16) float hb_path[kHbTaps];
    alignas(16) Complex block[kFft];
};

struct alignas(16) HotScratch {
    alignas(16) float ref_lp_hop[kSubHop];
    alignas(16) float raw_lp_hop[kSubHop];
    alignas(16) float other_lp_hop[kSubHop];
    alignas(16) float raw_mic_hop[WakeEchoFilter::kHop];
    alignas(16) float ref_hp_hop[WakeEchoFilter::kHop];
    alignas(16) float y_lp[WakeEchoFilter::kHop];
    alignas(16) float x_hb[WakeEchoFilter::kHop];
    alignas(16) float delayed_ref_hp[WakeEchoFilter::kHop];
    alignas(16) float masks[kBins];
    alignas(16) float feat_t[16][4];
    alignas(16) float feat_v[16];
};

struct alignas(16) HotTables {
    alignas(16) Complex twiddle[kSubHop];
    alignas(16) float window[kFft];
    alignas(16) float frequency[kBins];
    uint8_t reversed[kFft];
    alignas(16) wake_echo_mask::Weights mask_weights;
};

struct History {
    size_t pos;
    size_t hb_pos;
    Pair previous[kSubHop];
    float previous_reference;
    Band embedded_bands[kBins];
    Frame frames[4];
    float overlap[kSubHop];
    float raw_lp_delay[kRawLpDelaySamples];
    float raw_mic_delay[WakeEchoFilter::kTotalDelay];
    size_t raw_mic_pos;
    float ref_hp_delay[kHbRefDelaySamples];
    size_t ref_hp_delay_pos;
    float other_hp_history[kHbHistoryHops];
    float prev_aligned_ref_hp;
    float nlms_echo_err;
    float hb_ref_energy;
    float hb_nlms_err;
    float hb_echo_ratio;
    float hb_floor;
    float hb_snr;
    float prev_hb_gain;
    size_t frame_index;
    bool masks_valid;
    uint8_t speech_hold_hops;
    float echo_top_base;
    float reference_power, reference_mean, joint_power, joint_mean, count, top_mean;
    float limiter;
};

RODAKOS_WAKE_ALWAYS_INLINE void AddScaledQuad(
    float* __restrict__ px, float* __restrict__ py,
    const float* __restrict__ r0, const float* __restrict__ r1,
    const float* __restrict__ r2, const float* __restrict__ r3,
    float da0, float db0, float da1, float db1,
    float da2, float db2, float da3, float db3) {
    for (size_t j = 0; j < kTaps; j += 4) {
        const float a0 = r0[j], a1 = r0[j + 1], a2 = r0[j + 2], a3 = r0[j + 3];
        const float b0 = r1[j], b1 = r1[j + 1], b2 = r1[j + 2], b3 = r1[j + 3];
        const float c0 = r2[j], c1 = r2[j + 1], c2 = r2[j + 2], c3 = r2[j + 3];
        const float d0 = r3[j], d1 = r3[j + 1], d2 = r3[j + 2], d3 = r3[j + 3];
        px[j] += a0 * da0 + b0 * da1 + c0 * da2 + d0 * da3;
        px[j + 1] += a1 * da0 + b1 * da1 + c1 * da2 + d1 * da3;
        px[j + 2] += a2 * da0 + b2 * da1 + c2 * da2 + d2 * da3;
        px[j + 3] += a3 * da0 + b3 * da1 + c3 * da2 + d3 * da3;
        py[j] += a0 * db0 + b0 * db1 + c0 * db2 + d0 * db3;
        py[j + 1] += a1 * db0 + b1 * db1 + c1 * db2 + d1 * db3;
        py[j + 2] += a2 * db0 + b2 * db1 + c2 * db2 + d2 * db3;
        py[j + 3] += a3 * db0 + b3 * db1 + c3 * db2 + d3 * db3;
    }
}
}  // namespace

struct WakeEchoFilter::State {
    History h;
    alignas(16) HotDynamic embedded_dyn;
    alignas(16) HotTables embedded_tables;
    alignas(16) HotScratch embedded_scratch;
    HotDynamic* dyn_ptr = nullptr;
    HotTables* tables_ptr = nullptr;
    HotScratch* scratch_ptr = nullptr;
    Band* bands_ptr = nullptr;
    bool dyn_in_internal = false;
    bool tables_in_internal = false;
    bool scratch_in_internal = false;
    bool bands_in_internal = false;
    bool hot_attempted = false;

    HotDynamic& hot_dyn() { return *dyn_ptr; }
    HotTables& hot_tables() { return *tables_ptr; }
    HotScratch& hot_scratch() { return *scratch_ptr; }
    Band* hot_bands() { return bands_ptr; }

    void ResetDynamic() {
        std::memset(&h, 0, sizeof(h));
        h.hb_echo_ratio = 1.f;
        h.hb_floor = 64.f;
        h.echo_top_base = 1.5f;
        std::memset(&hot_dyn(), 0, sizeof(HotDynamic));
        std::memset(&hot_scratch(), 0, sizeof(HotScratch));
        if (bands_in_internal && bands_ptr != nullptr && bands_ptr != h.embedded_bands) {
            std::memset(bands_ptr, 0, sizeof(Band) * kBins);
        }
    }

    void AttachEmbedded() {
        dyn_ptr = &embedded_dyn;
        tables_ptr = &embedded_tables;
        scratch_ptr = &embedded_scratch;
        bands_ptr = h.embedded_bands;
        dyn_in_internal = false;
        tables_in_internal = false;
        scratch_in_internal = false;
        bands_in_internal = false;
        hot_attempted = false;
    }

    void AcquireHot() {
        hot_attempted = true;
#ifdef ESP_PLATFORM
        // Claim internal SRAM on demand only while strong speaker playback is active,
        // preserving >= 8 KiB largest free DMA block and >= 16 KiB free internal heap.
        // Sequential scratch and Frame[4] stay in PSRAM DCache; random-access NLMS taps,
        // FFT block, MLP weights, and 65 Band states (~8.4 KiB total) run in 1-cycle SRAM.
        constexpr size_t kMinFreeAfterAlloc = 16 * 1024;
        constexpr size_t kMinLargestAfterAlloc = 8 * 1024;
        auto alloc_hot = [](size_t bytes) -> void* {
            if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) <
                    kMinFreeAfterAlloc + bytes ||
                heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) <
                    kMinLargestAfterAlloc) {
                return nullptr;
            }
            void* block = heap_caps_aligned_calloc(
                16, 1, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            if (block != nullptr &&
                (heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) <
                     kMinLargestAfterAlloc ||
                 heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) <
                     kMinFreeAfterAlloc)) {
                heap_caps_free(block);
                return nullptr;
            }
            return block;
        };
        if (!dyn_in_internal) {
            if (auto* p = static_cast<HotDynamic*>(alloc_hot(sizeof(HotDynamic)))) {
                std::memcpy(p, &embedded_dyn, sizeof(HotDynamic));
                dyn_ptr = p;
                dyn_in_internal = true;
            }
        }
        if (!tables_in_internal) {
            if (auto* p = static_cast<HotTables*>(alloc_hot(sizeof(HotTables)))) {
                std::memcpy(p, &embedded_tables, sizeof(HotTables));
                tables_ptr = p;
                tables_in_internal = true;
            }
        }
        if (!bands_in_internal) {
            if (auto* p = static_cast<Band*>(alloc_hot(sizeof(Band) * kBins))) {
                std::memcpy(p, h.embedded_bands, sizeof(Band) * kBins);
                bands_ptr = p;
                bands_in_internal = true;
            }
        }
#endif
    }

    void ReleaseHot() {
        if (dyn_in_internal && dyn_ptr != nullptr && dyn_ptr != &embedded_dyn) {
            heap_caps_free(dyn_ptr);
        }
        if (tables_in_internal && tables_ptr != nullptr && tables_ptr != &embedded_tables) {
            heap_caps_free(tables_ptr);
        }
        if (scratch_in_internal && scratch_ptr != nullptr && scratch_ptr != &embedded_scratch) {
            heap_caps_free(scratch_ptr);
        }
        if (bands_in_internal && bands_ptr != nullptr && bands_ptr != h.embedded_bands) {
            heap_caps_free(bands_ptr);
        }
        AttachEmbedded();
    }

    void Init() {
        ReleaseHot();
        auto& tbl = embedded_tables;
        for (size_t i = 0; i < kFft; ++i) {
            tbl.window[i] = std::sin(kPi * (static_cast<float>(i) + .5f) / kFft);
            if (i < kSubHop) {
                const float angle = -2.f * kPi * static_cast<float>(i) / kFft;
                tbl.twiddle[i] = {std::cos(angle), std::sin(angle)};
            }
            if (i < kBins) {
                tbl.frequency[i] = LogPower(static_cast<float>(i) * 8000.f / (450.f * kFft));
            }
            tbl.reversed[i] =
                i ? static_cast<uint8_t>((tbl.reversed[i >> 1] >> 1) | ((i & 1) << 6)) : 0;
        }
        wake_echo_mask::InitWeights(tbl.mask_weights);
        ResetDynamic();
    }

    // A private transform keeps the shared ESP-DSP FFT tables owned by ESP-SR.
    RODAKOS_WAKE_STAGE_NOINLINE void Transform(bool inverse) {
        auto* __restrict__ blk = hot_dyn().block;
        const auto* __restrict__ rev = hot_tables().reversed;
        const auto* __restrict__ tw = hot_tables().twiddle;
        for (size_t i = 0; i < kFft; ++i) {
            const size_t r = rev[i];
            if (i < r) std::swap(blk[i], blk[r]);
        }
        for (size_t half = 1; half < kFft; half *= 2) {
            const size_t step = kSubHop / half;
            if (inverse) {
                for (size_t i = 0; i < kFft; i += 2 * half) {
                    for (size_t j = 0; j < half; ++j) {
                        const Complex w = tw[j * step].conjugate();
                        const auto a = blk[i + j];
                        const auto b = blk[i + j + half] * w;
                        blk[i + j] = a + b;
                        blk[i + j + half] = a - b;
                    }
                }
            } else {
                for (size_t i = 0; i < kFft; i += 2 * half) {
                    for (size_t j = 0; j < half; ++j) {
                        const Complex w = tw[j * step];
                        const auto a = blk[i + j];
                        const auto b = blk[i + j + half] * w;
                        blk[i + j] = a + b;
                        blk[i + j + half] = a - b;
                    }
                }
            }
        }
    }

    RODAKOS_WAKE_STAGE_NOINLINE float Cancel(const int16_t* mr, const int16_t* other, size_t stride,
                                             float scale, Mode mode, float& other_hp_energy) {
        auto& dyn = hot_dyn();
        auto& sc = hot_scratch();
        const auto* __restrict__ win = hot_tables().window;

        float power = 0.f;
        float hp_acc = 0.f;
        float prev_os = dyn.prev_other_scaled;
        for (size_t idx = 0; idx < kSubHop; ++idx) {
            const float m0 = static_cast<float>(mr[4 * idx]);
            const float m1 = static_cast<float>(mr[4 * idx + 2]);
            sc.raw_mic_hop[2 * idx] = m0 * scale;
            sc.raw_mic_hop[2 * idx + 1] = m1 * scale;

            const float r0 = static_cast<float>(mr[4 * idx + 1]);
            const float r1 = static_cast<float>(mr[4 * idx + 3]);
            sc.ref_hp_hop[2 * idx] = dyn.ref_hp.Filter(r0 * scale);
            sc.ref_hp_hop[2 * idx + 1] = dyn.ref_hp.Filter(r1 * scale);

            const float o0 = static_cast<float>(other[2 * idx * stride]);
            const float o1 = static_cast<float>(other[(2 * idx + 1) * stride]);
            const float os0 = o0 * scale;
            const float os1 = o1 * scale;
            const float ho0 = os0 - prev_os;
            const float ho1 = os1 - os0;
            prev_os = os1;
            hp_acc += .25f * (ho0 * ho0 + ho1 * ho1);

            sc.ref_lp_hop[idx] = dyn.loopback.Decimate(r0, r1);
            power += .5f * (r0 * r0 + r1 * r1);
            sc.raw_lp_hop[idx] = dyn.mic.Decimate(m0, m1) * scale;
            sc.other_lp_hop[idx] = dyn.other.Decimate(o0, o1) * scale;
        }
        dyn.prev_other_scaled = prev_os;
        other_hp_energy = hp_acc;

        // Pass 2: 64-tap dual-channel 4-sample block NLMS using ESP-DSP 128-bit PIE SIMD.
        float energy = 0.f;
        for (size_t j = 0; j < kTaps; ++j) energy += dyn.samples[h.pos + j] * dyn.samples[h.pos + j];
        const bool cancel_enabled = mode != Mode::kUnityReconstruction;
        constexpr float base_mu = .14f;

        for (size_t i = 0; i < kSubHop; i += 4) {
            const float* ref_quad[4] = {nullptr, nullptr, nullptr, nullptr};
            float da_quad[4] = {0.f, 0.f, 0.f, 0.f};
            float db_quad[4] = {0.f, 0.f, 0.f, 0.f};

            for (size_t s = 0; s < 4; ++s) {
                const size_t idx = i + s;
                const float r = sc.ref_lp_hop[idx];
                const float old = dyn.samples[h.pos + kTaps - 1];
                h.pos = h.pos ? h.pos - 1 : kTapRing - 1;
                energy = std::max(0.f, energy + r * r - old * old);
                dyn.samples[h.pos] = dyn.samples[h.pos + kTapRing] = r;
                const float* ref = dyn.samples + h.pos;
                ref_quad[s] = ref;

                float a = sc.raw_lp_hop[idx];
                float b = sc.other_lp_hop[idx];
                if (cancel_enabled) {
                    const float pred_a = DotProduct(dyn.path_x, ref, kTaps);
                    const float pred_b = DotProduct(dyn.path_y, ref, kTaps);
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
                            dt_scale = std::clamp(bound * FastRecip(err_power + 1.f), .05f, 1.f);
                        }
                    }
                    const float step =
                        (base_mu * dt_scale) * FastRecip(energy + kTaps * 500.f * 500.f);
                    da_quad[s] = step * a;
                    db_quad[s] = step * b;
                }
                dyn.block[idx] = {h.previous[idx].x * win[idx], h.previous[idx].y * win[idx]};
                dyn.block[kSubHop + idx] = {a * win[kSubHop + idx], b * win[kSubHop + idx]};
                h.previous[idx] = {a, b};
            }

            if (cancel_enabled) {
                AddScaledQuad(dyn.path_x, dyn.path_y, ref_quad[0], ref_quad[1],
                              ref_quad[2], ref_quad[3], da_quad[0], db_quad[0],
                              da_quad[1], db_quad[1], da_quad[2], db_quad[2],
                              da_quad[3], db_quad[3]);
            }
        }
        const float mean = (power + h.previous_reference) * (1.f / kFft);
        h.previous_reference = power;
        return mean;
    }

    RODAKOS_WAKE_STAGE_NOINLINE void Analyze(Frame& f, float power, Mode mode) {
        const auto* __restrict__ blk = hot_dyn().block;
        auto* __restrict__ bands = hot_bands();
        h.count = .98f * h.count + 1.f;
        const float inv_count = FastRecip(h.count);
        h.reference_power += .65f * (power - h.reference_power);
        h.reference_mean += (h.reference_power - h.reference_mean) * inv_count;
        const float ratio = std::clamp(
            (h.reference_power + 2500.f) * FastRecip(h.reference_mean + 2500.f), .04f, 4.f);
        h.joint_power += .7f * (power - h.joint_power);
        h.joint_mean += (h.joint_power - h.joint_mean) * inv_count;
        const float rate = std::clamp(h.joint_power * FastRecip(h.joint_mean + 1.f), .04f, 6.f);
        const float spatial_weight = .5f * (FastPow045(rate) + .6f) * inv_count;
        Peaks first{}, second{};
        float sum = 0.f;
        for (size_t k = 0; k < kBins; ++k) {
            // One FFT carries the two real microphone signals as real and imaginary parts.
            const Complex u = blk[k];
            const Complex v = blk[k ? (kFft - k) : 0].conjugate();
            const Complex x = u + v;
            const Complex y = {u.im - v.im, v.re - u.re};
            float a, b;
            const Features feat = bands[k].Observe(
                x, y, ratio, inv_count, spatial_weight, rate, h.frame_index, &a, &b);
            f.instant[k] = feat.levels.instant;
            f.smoothed[k] = feat.levels.smoothed;
            f.trend[k] = feat.levels.trend;
            f.observed[k] = feat.levels.observed;
            f.expected[k] = feat.levels.expected;
            f.estimated[k] = feat.levels.estimated;
            f.smooth_error[k] = feat.smooth_error;
            f.error[k] = feat.error;
            f.coherence[k] = feat.coherence;
            f.agreement[k] = feat.agreement;
            f.signal[k] = mode == Mode::kUnityReconstruction ? x : feat.signal;
            if (k >= 3 && k < 51) {
                first.Add(a);
                second.Add(b);
                sum += .5f * (a + b);
            }
        }
        f.top = .5f * (first.mean() + second.mean());
        h.top_mean += .4f * (f.top - h.top_mean);
        f.top_mean = h.top_mean;
        f.mean = sum * (1.f / 48.f);
        f.reference = LogPower(h.reference_power * 1.e-6f);
    }

    RODAKOS_WAKE_STAGE_NOINLINE void ApplyMask(size_t j, const Frame& now, const Frame& next,
                                               const Frame& last, Mode mode, bool heavy_backoff,
                                               float& upper_mid_mask, float& mean_mask,
                                               float& peak_mask) {
        auto* __restrict__ blk = hot_dyn().block;
        auto& sc = hot_scratch();
        const auto& tbl = hot_tables();
        if (mode == Mode::kUnityReconstruction) {
            h.masks_valid = false;
            for (size_t k = 0; k < kBins; ++k) {
                blk[k] = now.signal[k];
                if (k && k < kSubHop) blk[kFft - k] = blk[k].conjugate();
            }
            upper_mid_mask = 1.f;
            mean_mask = 1.f;
            peak_mask = 1.f;
            return;
        }

        // Multi-bin lookahead-triggered MLP cadence: evaluate every 8 ms sub-hop during warmup,
        // active speech, or any multi-bin top-SNR rise across `now`, `next` (+16 ms), or `last`
        // (+24 ms), while refreshing every 8th sub-hop during settled pure echo.
        auto frame_has_onset = [&](const Frame& fr) {
            return fr.top > h.echo_top_base + .34f ||
                   fr.top > fr.top_mean + .28f;
        };
        const bool speech_candidate =
            j < 28 || h.speech_hold_hops > 0 ||
            frame_has_onset(now) || frame_has_onset(next) || frame_has_onset(last);
        if (h.speech_hold_hops > 0) --h.speech_hold_hops;

        if (!h.masks_valid || speech_candidate || (j & 7u) == 0u) {
            float hop_bias[12];
            wake_echo_mask::ComputeHopBias(
                tbl.mask_weights, now.top, now.top_mean, now.mean, now.reference, hop_bias);

            float raw_sum = 0.f;
            float raw_upper_sum = 0.f;
            for (size_t k = 0; k + 4 <= kBins; k += 4) {
                for (size_t b = 0; b < 4; ++b) {
                    const size_t kb = k + b;
                    sc.feat_t[0][b] = now.instant[kb];
                    sc.feat_t[1][b] = now.smoothed[kb];
                    sc.feat_t[2][b] = now.trend[kb];
                    sc.feat_t[3][b] = now.Adjacent(kb);
                    sc.feat_t[4][b] = now.observed[kb];
                    sc.feat_t[5][b] = now.expected[kb];
                    sc.feat_t[6][b] = now.estimated[kb];
                    sc.feat_t[7][b] = tbl.frequency[kb];
                    sc.feat_t[8][b] = next.smoothed[kb];
                    sc.feat_t[9][b] = next.instant[kb];
                    sc.feat_t[10][b] = next.Adjacent(kb);
                    sc.feat_t[11][b] = last.trend[kb];
                    sc.feat_t[12][b] = now.smooth_error[kb];
                    sc.feat_t[13][b] = now.error[kb];
                    sc.feat_t[14][b] = now.coherence[kb];
                    sc.feat_t[15][b] = now.agreement[kb];
                }
                float m4[4];
                wake_echo_mask::Predict4Var(tbl.mask_weights, hop_bias, sc.feat_t, m4);
                sc.masks[k] = m4[0];
                sc.masks[k + 1] = m4[1];
                sc.masks[k + 2] = m4[2];
                sc.masks[k + 3] = m4[3];
                for (size_t b = 0; b < 4; ++b) {
                    const size_t bin = k + b;
                    if (bin >= 3 && bin <= 58) raw_sum += m4[b];
                    if (bin >= 24 && bin <= 60) raw_upper_sum += m4[b];
                }
            }
            constexpr size_t kLastBin = kBins - 1;
            sc.feat_v[0] = now.instant[kLastBin];
            sc.feat_v[1] = now.smoothed[kLastBin];
            sc.feat_v[2] = now.trend[kLastBin];
            sc.feat_v[3] = now.Adjacent(kLastBin);
            sc.feat_v[4] = now.observed[kLastBin];
            sc.feat_v[5] = now.expected[kLastBin];
            sc.feat_v[6] = now.estimated[kLastBin];
            sc.feat_v[7] = tbl.frequency[kLastBin];
            sc.feat_v[8] = next.smoothed[kLastBin];
            sc.feat_v[9] = next.instant[kLastBin];
            sc.feat_v[10] = next.Adjacent(kLastBin);
            sc.feat_v[11] = last.trend[kLastBin];
            sc.feat_v[12] = now.smooth_error[kLastBin];
            sc.feat_v[13] = now.error[kLastBin];
            sc.feat_v[14] = now.coherence[kLastBin];
            sc.feat_v[15] = now.agreement[kLastBin];
            sc.masks[kLastBin] = wake_echo_mask::Predict1Var(tbl.mask_weights, hop_bias, sc.feat_v);
            h.masks_valid = true;
            const float raw_mean = raw_sum * (1.f / 56.f);
            const float raw_upper_mean = raw_upper_sum * (1.f / 37.f);
            if (raw_mean >= .095f || raw_upper_mean >= .090f) {
                h.speech_hold_hops = 12;
            } else if (j >= 12) {
                const float alpha_base = j < 32 ? .18f : .05f;
                h.echo_top_base += alpha_base * (now.top - h.echo_top_base);
            }
        }

        float upper_sum = 0.f;
        size_t upper_count = 0;
        float all_sum = 0.f;
        size_t all_count = 0;
        float local_peak = 0.f;
        for (size_t k = 0; k < kBins; ++k) {
            float mask = sc.masks[k];
            if (mode == Mode::kDualBandComplementary && heavy_backoff) {
                if (k >= 36 && now.coherence[k] < .48f && now.instant[k] > now.trend[k] + .4f) {
                    const float incoh = std::clamp((.48f - now.coherence[k]) * 3.f, 0.f, 1.f);
                    const float burst = std::clamp(now.instant[k] - now.trend[k] - .4f, 0.f, 1.2f);
                    mask = std::max(mask, .24f * incoh * burst);
                }
                if (k >= 24 && k <= 60 && mask > .06f &&
                    now.instant[k] > now.trend[k] + .40f &&
                    now.smoothed[k] > now.mean + .20f) {
                    const float tilt = 1.f + .026f * static_cast<float>(k - 20);
                    mask = std::min(1.f, mask * tilt);
                }
            }
            if (k >= 4 && k <= 56) {
                local_peak = std::max(local_peak, mask);
            }
            if (k >= 3 && k <= 58) {
                all_sum += mask;
                ++all_count;
            }
            if (k >= 24 && k <= 60) {
                upper_sum += mask;
                ++upper_count;
            }
            blk[k] = now.signal[k] * mask;
            if (k && k < kSubHop) blk[kFft - k] = blk[k].conjugate();
        }
        upper_mid_mask = upper_count ? upper_sum * (1.f / 37.f) : 0.f;
        mean_mask = all_count ? all_sum * (1.f / 56.f) : 0.f;
        peak_mask = local_peak;
    }

    RODAKOS_WAKE_STAGE_NOINLINE void SynthesizeBands(
        size_t j, Mode mode, bool heavy_backoff, float other_hp_energy, float upper_mid_mask,
        float mean_mask, int16_t* out, float& unity_max_err, float& hop_hb_gain) {
        auto& dyn = hot_dyn();
        auto& sc = hot_scratch();
        const auto* __restrict__ win = hot_tables().window;
        hop_hb_gain = 0.f;
        float* __restrict__ y_lp = sc.y_lp;
        float* __restrict__ x_hb = sc.x_hb;
        float* __restrict__ delayed_ref_hp = sc.delayed_ref_hp;
        float* lp_slot = h.raw_lp_delay + (j % 4) * kSubHop;

        float aligned_ref_hp_sum = 0.f;
        float unity_err_local = 0.f;
        for (size_t i = 0; i < kSubHop; ++i) {
            const float sample =
                dyn.block[i].re * win[i] * (1.f / kSpectrumSize) + h.overlap[i];
            h.overlap[i] =
                dyn.block[kSubHop + i].re * win[kSubHop + i] * (1.f / kSpectrumSize);
            const Pair up = dyn.synthesis.Interpolate(j < 4 ? 0.f : sample);
            y_lp[2 * i] = j < 4 ? 0.f : up.x;
            y_lp[2 * i + 1] = j < 4 ? 0.f : up.y;

            const float delayed_lp = lp_slot[i];
            lp_slot[i] = sc.raw_lp_hop[i];
            const Pair raw_up = dyn.raw_synthesis.Interpolate(delayed_lp);

            for (size_t sub = 0; sub < 2; ++sub) {
                const size_t idx = 2 * i + sub;
                const float delayed_raw = h.raw_mic_delay[h.raw_mic_pos];
                h.raw_mic_delay[h.raw_mic_pos] = sc.raw_mic_hop[idx];
                if (++h.raw_mic_pos == kTotalDelay) h.raw_mic_pos = 0;

                const float d_hr = h.ref_hp_delay[h.ref_hp_delay_pos];
                h.ref_hp_delay[h.ref_hp_delay_pos] = sc.ref_hp_hop[idx];
                if (++h.ref_hp_delay_pos == kHbRefDelaySamples) h.ref_hp_delay_pos = 0;

                delayed_ref_hp[idx] = d_hr;
                aligned_ref_hp_sum += d_hr * d_hr;
                const float hb_val = delayed_raw - (sub == 0 ? raw_up.x : raw_up.y);
                x_hb[idx] = hb_val;
                if (mode == Mode::kUnityReconstruction) {
                    const float sum = y_lp[idx] + hb_val;
                    unity_err_local = std::max(unity_err_local, std::abs(sum - delayed_raw));
                    const float clamped = std::clamp(sum, -32768.f, 32767.f);
                    out[idx] = static_cast<int16_t>(
                        clamped >= 0.f ? (clamped + .5f) : (clamped - .5f));
                }
            }
        }

        h.other_hp_history[j % kHbHistoryHops] = other_hp_energy * (1.f / kHop);
        const float hop_ref_hp = aligned_ref_hp_sum * (1.f / kHop);
        const float aligned_ref_hp = std::max(hop_ref_hp, h.prev_aligned_ref_hp);
        h.prev_aligned_ref_hp = hop_ref_hp;

        if (mode == Mode::kUnityReconstruction) {
            unity_max_err = std::max(unity_max_err, unity_err_local);
            return;
        }

        float hb_gain = 0.f;
        if (mode == Mode::kDualBandComplementary && j >= 4) {
            // Sample-by-sample register-resident 12-tap NLMS avoids 4-sample Nyquist gradient
            // overshoot on [k^h] aspiration ("ke" vs "ge") while keeping weights in FPU regs.
            float hb_energy = h.hb_ref_energy;
            float hb_power = 0.f;
            float hb_err = h.hb_nlms_err;
            size_t hb_pos = h.hb_pos;
            float w0 = dyn.hb_path[0], w1 = dyn.hb_path[1], w2 = dyn.hb_path[2], w3 = dyn.hb_path[3];
            float w4 = dyn.hb_path[4], w5 = dyn.hb_path[5], w6 = dyn.hb_path[6], w7 = dyn.hb_path[7];
            float w8 = dyn.hb_path[8], w9 = dyn.hb_path[9], w10 = dyn.hb_path[10], w11 = dyn.hb_path[11];

            for (size_t n = 0; n < kHop; ++n) {
                const float r_hp = delayed_ref_hp[n];
                const float old = dyn.hb_samples[hb_pos + kHbTaps - 1];
                hb_pos = hb_pos ? hb_pos - 1 : kHbRing - 1;
                hb_energy = std::max(0.f, hb_energy + r_hp * r_hp - old * old);
                dyn.hb_samples[hb_pos] = dyn.hb_samples[hb_pos + kHbRing] = r_hp;
                const float* __restrict__ r = dyn.hb_samples + hb_pos;

                const float pred = (w0 * r[0] + w1 * r[1] + w2 * r[2] + w3 * r[3]) +
                                   (w4 * r[4] + w5 * r[5] + w6 * r[6] + w7 * r[7]) +
                                   (w8 * r[8] + w9 * r[9] + w10 * r[10] + w11 * r[11]);
                const float e = x_hb[n] - pred;
                x_hb[n] = e;
                const float ep = e * e;
                hb_power += ep;
                if (j < 20) {
                    hb_err += .04f * (ep - hb_err);
                } else {
                    const float cap = 4.f * hb_err + 1.e4f;
                    hb_err += .008f * (std::min(ep, cap) - hb_err);
                }
                float dt = 1.f;
                if (j >= 20 && pred * pred > 400.f) {
                    const float bound = 3.5f * (hb_err + 400.f);
                    if (ep > bound) {
                        dt = std::clamp(bound * FastRecip(ep + 1.f), .05f, 1.f);
                    }
                }
                const float g = (.10f * dt) * FastRecip(hb_energy + kHbTaps * 120.f * 120.f) * e;
                w0 += g * r[0];
                w1 += g * r[1];
                w2 += g * r[2];
                w3 += g * r[3];
                w4 += g * r[4];
                w5 += g * r[5];
                w6 += g * r[6];
                w7 += g * r[7];
                w8 += g * r[8];
                w9 += g * r[9];
                w10 += g * r[10];
                w11 += g * r[11];
            }
            dyn.hb_path[0] = w0;
            dyn.hb_path[1] = w1;
            dyn.hb_path[2] = w2;
            dyn.hb_path[3] = w3;
            dyn.hb_path[4] = w4;
            dyn.hb_path[5] = w5;
            dyn.hb_path[6] = w6;
            dyn.hb_path[7] = w7;
            dyn.hb_path[8] = w8;
            dyn.hb_path[9] = w9;
            dyn.hb_path[10] = w10;
            dyn.hb_path[11] = w11;
            h.hb_pos = hb_pos;
            h.hb_nlms_err = hb_err;
            h.hb_ref_energy = hb_energy;
            hb_power *= (1.f / kHop);

            if (aligned_ref_hp > 100.f) {
                const float inst_ratio = hb_power * FastRecip(aligned_ref_hp + 100.f);
                if (j < 20) {
                    const float target = std::min(inst_ratio, 6.f);
                    h.hb_echo_ratio = std::clamp(
                        h.hb_echo_ratio + .25f * (target - h.hb_echo_ratio), .01f, 6.f);
                } else if (inst_ratio <= h.hb_echo_ratio) {
                    h.hb_echo_ratio = std::clamp(
                        h.hb_echo_ratio + .06f * (inst_ratio - h.hb_echo_ratio), .01f, 6.f);
                } else if (upper_mid_mask < .09f && mean_mask < .10f) {
                    // Adapt upward slowly and only during verified pure-echo hops so voiceless
                    // [k^h] / [h] high-band bursts never ratchet hb_echo_ratio over 45+ s.
                    const float target = std::min(inst_ratio, 1.45f * h.hb_echo_ratio + .015f);
                    h.hb_echo_ratio = std::clamp(
                        h.hb_echo_ratio + .015f * (target - h.hb_echo_ratio), .01f, 6.f);
                }
            }
            if (j < 20 || (upper_mid_mask < .09f && mean_mask < .10f) || hb_power < h.hb_floor) {
                const float alpha_f = hb_power < h.hb_floor ? .05f : .015f;
                h.hb_floor = std::clamp(
                    h.hb_floor + alpha_f * (std::min(hb_power, 2.f * h.hb_floor + 48.f) - h.hb_floor),
                    25.f, 1800.f);
            }

            const float expected_hb = h.hb_echo_ratio * aligned_ref_hp + h.hb_floor;
            const float post_snr = hb_power * FastRecip(expected_hb + 1.f);

            const float aligned_other_hp = h.other_hp_history[(j - 4) % kHbHistoryHops];
            const float asym_ratio = hb_power * FastRecip(aligned_other_hp + 100.f);
            if (heavy_backoff) {
                const float asym_boost = (asym_ratio > 2.2f && post_snr > 1.35f)
                    ? std::min(.35f, .15f * (asym_ratio - 2.2f))
                    : 0.f;
                const float snr_thresh = upper_mid_mask > .18f ? 1.12f : 1.35f;
                const float excess = std::min(12.f, std::max(0.f, post_snr - snr_thresh)) + asym_boost;
                h.hb_snr = .55f * h.hb_snr + .45f * excess;
                hb_gain = h.hb_snr * FastRecip(1.f + h.hb_snr);
                if (aligned_ref_hp < 100.f && post_snr > 1.35f) {
                    hb_gain = std::max(hb_gain, std::clamp(upper_mid_mask * 1.15f, 0.f, 1.f));
                }
                if (post_snr > 1.8f) {
                    hb_gain = std::max(
                        hb_gain, std::clamp((post_snr - 1.5f) * FastRecip(post_snr + .5f), 0.f, .95f));
                }
                if (post_snr < 1.30f && upper_mid_mask < .12f) {
                    hb_gain *= .15f;
                }
            } else {
                // At 24 dB moderate headroom (Vol 60-80), keep weak far-field speech in pure
                // low-band mask mode so >3.2 kHz nonlinear speaker THD does not leak into AGC;
                // open hb_gain only when post-cancellation high-band speech clearly clears THD.
                const bool quiet_hb_ref = aligned_ref_hp < 100.f;
                const float snr_thresh = quiet_hb_ref
                    ? (upper_mid_mask > .18f ? 1.20f : 1.45f)
                    : (upper_mid_mask > .22f ? 2.40f : 3.40f);
                const float asym_boost = (asym_ratio > 2.4f && post_snr > snr_thresh)
                    ? std::min(.35f, .15f * (asym_ratio - 2.4f))
                    : 0.f;
                const float excess = std::min(12.f, std::max(0.f, post_snr - snr_thresh)) + asym_boost;
                h.hb_snr = .55f * h.hb_snr + .45f * excess;
                hb_gain = h.hb_snr * FastRecip(1.f + h.hb_snr);
                if (quiet_hb_ref && post_snr > 1.45f) {
                    hb_gain = std::max(hb_gain, std::clamp(upper_mid_mask * 1.15f, 0.f, 1.f));
                }
                if (post_snr > 4.5f || (post_snr > 2.8f && upper_mid_mask > .22f)) {
                    hb_gain = std::max(
                        hb_gain, std::clamp((post_snr - 2.4f) * FastRecip(post_snr + 1.0f), 0.f, .95f));
                }
                if (!quiet_hb_ref && post_snr < 2.40f && upper_mid_mask < .22f) {
                    h.hb_snr *= .5f;
                    hb_gain = 0.f;
                }
            }
            hb_gain = std::clamp(hb_gain, 0.f, 1.f);
        }
        hop_hb_gain = hb_gain;

        const float prev_gain = j < 4 ? 0.f : h.prev_hb_gain;
        const float gain_step = (hb_gain - prev_gain) * (1.f / kHop);
        h.prev_hb_gain = hb_gain;

        float peak = 1.f;
        float g = prev_gain;
        for (size_t n = 0; n < kHop; ++n) {
            g += gain_step;
            const float sum = mode == Mode::kLowBandMaskOnly ? y_lp[n] : (y_lp[n] + g * x_hb[n]);
            y_lp[n] = sum;
            peak = std::max(peak, std::abs(sum));
        }

        // Single post-sum limiter leaves room for speech AGC without inter-band pumping.
        const float target_limiter = std::min(kOutputGain, kPeakLimit * FastRecip(peak));
        h.limiter = h.limiter ? std::min(target_limiter, h.limiter * 1.03f) : target_limiter;
        if (j < 4) {
            std::fill_n(out, kHop, int16_t{0});
        } else {
            for (size_t n = 0; n < kHop; ++n) {
                out[n] = static_cast<int16_t>(y_lp[n] * h.limiter);
            }
        }
    }

    void ProcessHop(const int16_t* mr, const int16_t* other, size_t stride, float scale,
                    Mode mode, int16_t* output, ProfileStats& profile,
                    float& unity_max_err, float& mean_mask, float& peak_mask,
                    float& hop_hb_gain) {
        float other_hp_energy = 0.f;
        const bool heavy_backoff = scale > 1.5f;

        const int64_t t0 = esp_timer_get_time();
        const float power = Cancel(mr, other, stride, scale, mode, other_hp_energy);
        const int64_t t1 = esp_timer_get_time();
        Transform(false);
        const int64_t t2 = esp_timer_get_time();
        const size_t j = h.frame_index;
        Analyze(h.frames[j % 4], power, mode);
        float upper_mid_mask = 0.f;
        ApplyMask(j, h.frames[(j + 1) % 4], h.frames[(j + 3) % 4], h.frames[j % 4],
                  mode, heavy_backoff, upper_mid_mask, mean_mask, peak_mask);
        const int64_t t3 = esp_timer_get_time();
        Transform(true);
        const int64_t t4 = esp_timer_get_time();
        SynthesizeBands(j, mode, heavy_backoff, other_hp_energy, upper_mid_mask, mean_mask,
                        output, unity_max_err, hop_hb_gain);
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
    p->ReleaseHot();
    p->~State();
    heap_caps_free(p);
}

bool WakeEchoFilter::Init() {
    if (!state_) {
        void* p = heap_caps_aligned_calloc(
            16, 1, sizeof(State), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!p) return false;
        state_.reset(new (p) State);
        state_->Init();
    } else {
        state_->ReleaseHot();
        state_->ResetDynamic();
    }
    profile_ = {};
    last_unity_max_error_ = 0.f;
    last_mean_mask_ = 0.f;
    last_peak_mask_ = 0.f;
    last_hb_gain_ = 0.f;
    return true;
}

void WakeEchoFilter::Stop() {
    state_.reset();
}

void WakeEchoFilter::Reset() {
    if (state_) {
        state_->ReleaseHot();
        state_->ResetDynamic();
    }
    last_unity_max_error_ = 0.f;
    last_mean_mask_ = 0.f;
    last_peak_mask_ = 0.f;
    last_hb_gain_ = 0.f;
}

bool WakeEchoFilter::Process(const int16_t* mr, const int16_t* other, size_t stride,
                             size_t count, float input_scale, int16_t* output) {
    if (!state_ || !mr || !other || !stride || !output || count % kHop != 0) return false;
    if (!state_->hot_attempted) state_->AcquireHot();
    float unity_max_err = 0.f;
    float mean_mask_sum = 0.f;
    float max_peak_mask = 0.f;
    float max_hb_gain = 0.f;
    size_t hops = 0;
    for (size_t i = 0; i < count; i += kHop) {
        float hop_mask = 0.f;
        float hop_peak = 0.f;
        float hop_hb_gain = 0.f;
        state_->ProcessHop(mr + 2 * i, other + stride * i, stride, input_scale,
                           mode_, output + i, profile_, unity_max_err, hop_mask,
                           hop_peak, hop_hb_gain);
        mean_mask_sum += hop_mask;
        max_peak_mask = std::max(max_peak_mask, hop_peak);
        max_hb_gain = std::max(max_hb_gain, hop_hb_gain);
        ++hops;
    }
    if (mode_ == Mode::kUnityReconstruction) {
        last_unity_max_error_ = std::max(last_unity_max_error_, unity_max_err);
    }
    if (hops > 0) {
        last_mean_mask_ = mean_mask_sum / static_cast<float>(hops);
        last_peak_mask_ = max_peak_mask;
        last_hb_gain_ = max_hb_gain;
    }
    return true;
}

}  // namespace rodakos
