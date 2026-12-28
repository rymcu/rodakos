#pragma once

#include "phone_os/voice_dual_mic_kernels.h"

namespace rodakos::dual_mic {
inline void Transform(int16_t* data, const int16_t* roots) {
#if RODAKOS_DUAL_MIC_PIE
    // Pack four complex butterflies in each vector. The last two stages
    // combine adjacent groups to keep all four lanes occupied.
    int16_t half_gain = 32767;
    for (size_t half = 64; half >= 4; half /= 2) {
        int16_t* left = data;
        const int16_t* w = roots;
        for (size_t i = 0; i < 128; i += 2 * half) {
            auto* right = left + 2 * half;
            asm volatile(
                "wsr.sar %[sar]\n\t"
                "ee.vldbc.16.ip q7, %[gain], 0\n\t"
                "ee.vldbc.32.ip q6, %[w], 4\n\t"
                "loop %[n], 1f\n\t"
                "ee.vld.128.ip q0, %[right], 0\n\t"
                "ee.vld.128.ip q1, %[left], 0\n\t"
                "ee.cmul.s16 q2, q6, q0, 2\n\t"
                "ee.vmul.s16 q1, q1, q7\n\t"
                "ee.cmul.s16 q2, q6, q0, 3\n\t"
                "ee.vadds.s16 q3, q1, q2\n\t"
                "ee.vsubs.s16 q4, q1, q2\n\t"
                "ee.vst.128.ip q3, %[left], 16\n\t"
                "ee.vst.128.ip q4, %[right], 16\n\t"
                "1:"
                : [w] "+&a"(w), [left] "+&a"(left), [right] "+&a"(right)
                : [n] "a"(half / 4), [sar] "a"(16), [gain] "a"(&half_gain) : "memory");
            left = right;
        }
    }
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

inline void Window(int16_t* block, int16_t* previous, const int16_t* window) {
    auto* current = block + 128;
    const auto* end = window + 128;
#if RODAKOS_DUAL_MIC_PIE
    asm volatile(
        "wsr.sar %[shift]\n\t"
        "loop %[count], 1f\n\t"
        "ee.vld.128.ip q0, %[current], 0\n\t"
        "ee.vld.128.ip q1, %[begin], 16\n\t"
        "ee.vld.128.ip q2, %[end], 16\n\t"
        "ee.vld.128.ip q3, %[previous], 0\n\t"
        "ee.vmul.s16 q4, q0, q1\n\t"
        "ee.vmul.s16 q5, q0, q2\n\t"
        "ee.vst.128.ip q3, %[block], 16\n\t"
        "ee.vst.128.ip q4, %[previous], 16\n\t"
        "ee.vst.128.ip q5, %[current], 16\n\t"
        "1:"
        : [current] "+&a"(current), [begin] "+&a"(window), [end] "+&a"(end),
          [previous] "+&a"(previous), [block] "+&a"(block)
        : [shift] "a"(15), [count] "a"(16) : "memory");
#else
    for (size_t i = 0; i < 128; ++i) {
        block[i] = previous[i];
        previous[i] = static_cast<int16_t>((current[i] * window[i]) >> 15);
        current[i] = static_cast<int16_t>((current[i] * end[i]) >> 15);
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
