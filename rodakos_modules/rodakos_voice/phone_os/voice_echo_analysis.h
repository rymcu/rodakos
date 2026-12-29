#pragma once

#include "phone_os/voice_features.h"

#include <cstddef>
#include <cstdint>

#if defined(ESP_PLATFORM) && RODAKOS_VOICE_HAS_WAKE_AEC
#include <dsps_dotprod.h>
#endif
#ifdef __XTENSA__
#include <xtensa/config/core-isa.h>
#endif

namespace rodakos::echo_analysis {
constexpr size_t kTaps = 64;
constexpr size_t kTapRing = kTaps + 4;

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

inline float DotProduct(const float* a, const float* b, size_t len) {
#if defined(ESP_PLATFORM) && RODAKOS_VOICE_HAS_WAKE_AEC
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

struct StereoBin {
    Complex x;
    Complex y;
};

// Both spectra retain the factor of two used by the wake power calibration.
inline StereoBin Unpack(Complex u, Complex mirror) {
    const Complex v = mirror.conjugate();
    return {u + v, {u.im - v.im, v.re - u.re}};
}

__attribute__((always_inline)) inline uint32_t FloatToBits(float x) {
#if defined(__XTENSA__) && defined(XCHAL_HAVE_FP) && XCHAL_HAVE_FP
    uint32_t bits;
    asm("rfr %0, %1" : "=a"(bits) : "f"(x));
    return bits;
#else
    return __builtin_bit_cast(uint32_t, x);
#endif
}

__attribute__((always_inline)) inline float BitsToFloat(uint32_t bits) {
#if defined(__XTENSA__) && defined(XCHAL_HAVE_FP) && XCHAL_HAVE_FP
    float x;
    asm("wfr %0, %1" : "=f"(x) : "a"(bits));
    return x;
#else
    return __builtin_bit_cast(float, bits);
#endif
}

__attribute__((always_inline)) inline float FastRecip(float x) {
    float r = BitsToFloat(0x7ef311c3u - FloatToBits(x));
    r = r * (2.f - x * r);
    return r * (2.f - x * r);
}

constexpr float kHalfBandCoefficients[] = {
    -.003651454f, .016179253f, -.068411777f, .304947517f, .50187292f};

// Unrolled 15-tap half-band FIR. Avoiding per-sample memmove keeps inner
// decimation and synthesis loops register-resident.
struct HalfBand {
    float even[8];
    float odd[4];

    __attribute__((always_inline)) inline float Advance(float sample) {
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
        const auto& h = kHalfBandCoefficients;
        return h[0] * (sample + e6) + h[1] * (e0 + e5)
               + h[2] * (e1 + e4) + h[3] * (e2 + e3);
    }

    __attribute__((always_inline)) inline float Decimate(float a, float b) {
        const float o2 = odd[2];
        odd[3] = o2;
        odd[2] = odd[1];
        odd[1] = odd[0];
        odd[0] = a;
        return Advance(b) + kHalfBandCoefficients[4] * o2;
    }

    __attribute__((always_inline)) inline Pair Interpolate(float sample) {
        const float a = 2.f * Advance(sample);
        return {a, 2.f * kHalfBandCoefficients[4] * even[3]};
    }
};

__attribute__((always_inline)) inline void AddScaledQuad(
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

}  // namespace rodakos::echo_analysis
