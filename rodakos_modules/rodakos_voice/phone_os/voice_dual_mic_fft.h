#pragma once

#include "phone_os/voice_dual_mic_kernels.h"

namespace rodakos::dual_mic {
// Build the 128-point window and bit-reversed roots once at compile time.
// The capture task reads the FFT tables from its per-session PSRAM copy.
struct FftTables {
    alignas(16) int16_t twiddle[128];
    alignas(16) int16_t window[128];
    alignas(16) int16_t flat_window[128];
    uint8_t indices[65][2];
};

inline constexpr FftTables kTables = [] {
    // sin((n+1)t) = 2 cos(t) sin(nt) - sin((n-1)t), with t = pi / 256.
    constexpr double kSinStep = 0.012271538285719925;
    constexpr double kTwiceCosStep = 1.999849403678289;
    int16_t sine[384]{};
    double previous = 0., value = kSinStep;
    for (size_t n = 1; n < 384; ++n) {
        sine[n] = static_cast<int16_t>(32767. * value);
        const double next = kTwiceCosStep * value - previous;
        previous = value;
        value = next;
    }
    sine[128] = 32767;
    FftTables table{};
    uint8_t reverse[128]{};
    for (size_t i = 0; i < 128; ++i) {
        reverse[i] = static_cast<uint8_t>((reverse[i >> 1] >> 1) | ((i & 1) << 6));
        // Pair four coefficients for this hop with four for the next.
        const size_t group = (i % 64) / 4;
        table.window[8 * group + 4 * (i / 64) + i % 4] = sine[2 * i + 1];
        table.flat_window[i] = sine[2 * i + 1];
        if (i < 64) {
            table.twiddle[2 * i] = sine[128 + 2 * reverse[i]];
            table.twiddle[2 * i + 1] = sine[2 * reverse[i]];
        }
    }
    for (size_t k = 0; k <= 64; ++k) {
        table.indices[k][0] = 2 * reverse[k];
        table.indices[k][1] = 2 * reverse[(128 - k) % 128];
    }
    return table;
}();

RODAKOS_DUAL_MIC_HOT inline void Transform(int16_t* data, const int16_t* roots) {
#if RODAKOS_DUAL_MIC_PIE
    // Pack four complex butterflies in each vector. The last two stages
    // combine adjacent groups to keep all four lanes occupied.
    int16_t half_gain = 32767;
    int16_t* left = data;
    int16_t* right;
    const int16_t* coeff;
    int step = 256, count = 16;
    asm volatile(
        "wsr.sar %[sar]\n\t"
        "ee.vldbc.16.ip q7, %[gain], 0\n\t"
        "1: mov %[left], %[data]\n\t"
        "mov %[w], %[roots]\n\t"
        "2: add %[right], %[left], %[step]\n\t"
        "ee.vldbc.32.ip q6, %[w], 4\n\t"
        "loop %[count], 3f\n\t"
        "ee.vld.128.ip q0, %[right], 0\n\t"
        "ee.vld.128.ip q1, %[left], 0\n\t"
        "ee.cmul.s16 q2, q6, q0, 2\n\t"
        "ee.vmul.s16 q1, q1, q7\n\t"
        "ee.cmul.s16 q2, q6, q0, 3\n\t"
        "ee.vadds.s16 q3, q1, q2\n\t"
        "ee.vsubs.s16 q4, q1, q2\n\t"
        "ee.vst.128.ip q3, %[left], 16\n\t"
        "ee.vst.128.ip q4, %[right], 16\n\t"
        "3: mov %[left], %[right]\n\t"
        "bltu %[left], %[end], 2b\n\t"
        "srli %[step], %[step], 1\n\t"
        "srli %[count], %[count], 1\n\t"
        "bnez %[count], 1b"
        : [right] "=&a"(right), [left] "=&a"(left), [w] "=&a"(coeff),
          [count] "+&a"(count), [step] "+&a"(step)
        : [sar] "a"(16), [gain] "a"(&half_gain), [roots] "a"(roots),
          [data] "a"(data), [end] "a"(data + 256) : "memory");
    auto* p = data;
    auto* w = roots;
    asm volatile(
        "wsr.sar %[sar]\n\t"
        "ee.vldbc.16.ip q7, %[gain], 0\n\t"
        "loop %[n], 1f\n\t"
        "ee.vld.l.64.ip q1, %[p], 8\n\t"
        "ee.vld.l.64.ip q0, %[p], 8\n\t"
        "ee.vld.h.64.ip q1, %[p], 8\n\t"
        "ee.vld.h.64.ip q0, %[p], -24\n\t"
        "ee.vldbc.32.ip q3, %[w], 4\n\t"
        "ee.vldbc.32.ip q4, %[w], 4\n\t"
        "ee.vunzip.32 q3, q4\n\t"
        "ee.cmul.s16 q2, q3, q0, 2\n\t"
        "ee.vmul.s16 q1, q1, q7\n\t"
        "ee.cmul.s16 q2, q3, q0, 3\n\t"
        "ee.vadds.s16 q3, q1, q2\n\t"
        "ee.vsubs.s16 q4, q1, q2\n\t"
        "ee.vst.l.64.ip q3, %[p], 8\n\t"
        "ee.vst.l.64.ip q4, %[p], 8\n\t"
        "ee.vst.h.64.ip q3, %[p], 8\n\t"
        "ee.vst.h.64.ip q4, %[p], 8\n\t"
        "1:"
        : [p] "+&a"(p), [w] "+&a"(w)
        : [n] "a"(16), [sar] "a"(16), [gain] "a"(&half_gain) : "memory");
    p = data;
    w = roots;
    asm volatile(
        "wsr.sar %[sar]\n\t"
        "ee.vldbc.16.ip q7, %[gain], 0\n\t"
        "loop %[n], 1f\n\t"
        "ee.vld.128.ip q1, %[p], 16\n\t"
        "ee.vld.128.ip q0, %[p], -16\n\t"
        "ee.vunzip.32 q1, q0\n\t"
        "ee.vld.128.ip q6, %[w], 16\n\t"
        "ee.cmul.s16 q2, q6, q0, 2\n\t"
        "ee.vmul.s16 q1, q1, q7\n\t"
        "ee.cmul.s16 q2, q6, q0, 3\n\t"
        "ee.vadds.s16 q3, q1, q2\n\t"
        "ee.vsubs.s16 q4, q1, q2\n\t"
        "ee.vzip.32 q3, q4\n\t"
        "ee.vst.128.ip q3, %[p], 16\n\t"
        "ee.vst.128.ip q4, %[p], 16\n\t"
        "1:"
        : [p] "+&a"(p), [w] "+&a"(w)
        : [n] "a"(16), [sar] "a"(16), [gain] "a"(&half_gain) : "memory");
#else
    for (size_t half = 64; half; half /= 2) {
        size_t j = 0;
        for (size_t start = 0; start < 128; start += 2 * half, ++j) {
            const int32_t c = roots[2 * j], s = roots[2 * j + 1];
            for (size_t k = start; k < start + half; ++k) {
                auto* a = data + 2 * k;
                auto* b = a + 2 * half;
                const int32_t re = (c * b[0] + s * b[1]) >> 16;
                const int32_t im = (c * b[1] - s * b[0]) >> 16;
                const int32_t ar = (32767 * a[0]) >> 16;
                const int32_t ai = (32767 * a[1]) >> 16;
                a[0] = Clamp(ar + re);
                a[1] = Clamp(ai + im);
                b[0] = Clamp(ar - re);
                b[1] = Clamp(ai - im);
            }
        }
    }
#endif
}

inline void Window(int16_t* block, const int16_t* current, int16_t* previous,
                   const int16_t* window) {
    auto* dst_hi = block + 128;
#if RODAKOS_DUAL_MIC_PIE
    asm volatile(
        "wsr.sar %[shift]\n\t"
        "loop %[count], 1f\n\t"
        "ee.vld.128.ip q0, %[src], 16\n\t"
        "ee.vld.128.ip q1, %[begin], 0\n\t"
        "ee.vld.128.ip q2, %[begin], 16\n\t"
        "ee.vzip.16 q1, q2\n\t"
        "ee.vld.128.ip q3, %[previous], 0\n\t"
        "ee.vmul.s16 q4, q0, q1\n\t"
        "ee.vmul.s16 q5, q0, q2\n\t"
        "ee.vst.128.ip q3, %[block], 16\n\t"
        "ee.vst.128.ip q4, %[previous], 16\n\t"
        "ee.vst.128.ip q5, %[hi], 16\n\t"
        "1:"
        : [src] "+&a"(current), [hi] "+&a"(dst_hi), [begin] "+&a"(window),
          [previous] "+&a"(previous), [block] "+&a"(block)
        : [shift] "a"(15), [count] "a"(16) : "memory");
#else
    for (size_t i = 0; i < 128; ++i) {
        block[i] = previous[i];
        const size_t j = (i / 8) * 8 + (i % 8) / 2;
        previous[i] = static_cast<int16_t>((current[i] * window[j]) >> 15);
        dst_hi[i] = static_cast<int16_t>((current[i] * window[j + 4]) >> 15);
    }
#endif
}

inline void Window(int16_t* block, int16_t* previous, const int16_t* window) {
    Window(block, block + 128, previous, window);
}

// Copy `vectors * 16` bytes between 16-byte-aligned buffers without leaving IRAM.
__attribute__((always_inline)) inline void CopyAligned16(
    int16_t* dst, const int16_t* src, size_t vectors) {
#if RODAKOS_DUAL_MIC_PIE
    asm volatile(
        "loop %[n], 1f\n\t"
        "ee.vld.128.ip q0, %[src], 16\n\t"
        "ee.vst.128.ip q0, %[dst], 16\n\t"
        "1:"
        : [src] "+&a"(src), [dst] "+&a"(dst)
        : [n] "a"(vectors) : "memory");
#else
    std::memcpy(dst, src, vectors * 16);
#endif
}

// Multiply `quads * 4` stereo pairs from `src` by `flat_window` into `dst`.
inline void WindowStride(int16_t* dst, const int16_t* src, const int16_t* flat_window,
                         size_t quads) {
#if RODAKOS_DUAL_MIC_PIE
    asm volatile(
        "wsr.sar %[shift]\n\t"
        "loop %[count], 1f\n\t"
        "ee.vld.128.ip q0, %[src], 16\n\t"
        "ee.vld.l.64.ip q1, %[w], 0\n\t"
        "ee.vld.l.64.ip q2, %[w], 8\n\t"
        "ee.vzip.16 q1, q2\n\t"
        "ee.vmul.s16 q3, q0, q1\n\t"
        "ee.vst.128.ip q3, %[dst], 16\n\t"
        "1:"
        : [src] "+&a"(src), [w] "+&a"(flat_window), [dst] "+&a"(dst)
        : [shift] "a"(15), [count] "a"(quads) : "memory");
#else
    for (size_t i = 0; i < quads * 4; ++i) {
        dst[2 * i] = static_cast<int16_t>((src[2 * i] * flat_window[i]) >> 15);
        dst[2 * i + 1] = static_cast<int16_t>((src[2 * i + 1] * flat_window[i]) >> 15);
    }
#endif
}

// The packed spectra both retain a factor of two. Scaling both by 1/64
// bounds the power products in the spatial gate even at full-scale input.
inline float Scale(int n) {
#if RODAKOS_DUAL_MIC_PIE
    float output;
    asm("float.s %0, %1, 6" : "=f"(output) : "a"(n));
    return output;
#else
    return static_cast<float>(n) / 64.f;
#endif
}

inline echo_analysis::StereoBin Unpack(const int16_t* p, const int16_t* q) {
    return {{Scale(p[0] + q[0]), Scale(p[1] - q[1])},
            {Scale(p[1] + q[1]), Scale(q[0] - p[0])}};
}
}  // namespace rodakos::dual_mic
