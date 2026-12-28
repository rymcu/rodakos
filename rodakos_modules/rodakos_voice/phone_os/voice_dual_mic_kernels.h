#pragma once

#include "phone_os/voice_echo_analysis.h"

#ifdef ESP_PLATFORM
#include <sdkconfig.h>
#endif

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(CONFIG_IDF_TARGET_ESP32S3) && defined(__XTENSA__)
#define RODAKOS_DUAL_MIC_PIE 1
#else
#define RODAKOS_DUAL_MIC_PIE 0
#endif

namespace rodakos::dual_mic {
constexpr size_t kTaps = echo_analysis::kTaps;
static_assert(kTaps == 64);  // Eight 128-bit rows per coefficient vector.

inline int16_t Clamp(int32_t value) {
    return static_cast<int16_t>(std::clamp<int32_t>(value, -32768, 32767));
}

struct alignas(16) Decimated {
    int16_t y[4], reference[4], x[4];
};

#if !RODAKOS_DUAL_MIC_PIE
inline int16_t Predict(const int16_t* weights, const int16_t* signal) {
    int64_t a = 0, b = 0, c = 0, d = 0;
    for (size_t j = 0; j < kTaps; j += 4) {
        a += weights[j] * signal[j];
        b += weights[j + 1] * signal[j + 1];
        c += weights[j + 2] * signal[j + 2];
        d += weights[j + 3] * signal[j + 3];
    }
    return Clamp(static_cast<int32_t>((a + b + c + d + 8192) >> 14));
}
#endif

// Keep five of the eight Q14 rows resident. Round each 40-bit sum
// to the nearest PCM sample and interleave the two paths.
__attribute__((always_inline)) inline void PredictQuad(const int16_t* path, const int16_t* group,
                                                       int16_t* dst) {
#if RODAKOS_DUAL_MIC_PIE
    alignas(16) static constexpr uint64_t half = 8192;
    int32_t word;
    asm volatile(
        "ee.vld.128.ip q0, %[w], 16\n\t"
        "ee.vld.128.ip q1, %[w], 16\n\t"
        "ee.vld.128.ip q2, %[w], 16\n\t"
        "ee.vld.128.ip q3, %[w], 16\n\t"
        "ee.vld.128.ip q4, %[w], 16\n\t"
        "movi %[word], 4\n\t"
        "loop %[word], 1f\n\t"
        "ee.ld.accx.ip %[bias], 0\n\t"
        "ee.vld.128.ip q5, %[src], 16\n\t"
        "ee.vld.128.ip q6, %[src], 16\n\t"
        "ee.vmulas.s16.accx.ld.ip q5, %[src], 16, q0, q5\n\t"
        "ee.vmulas.s16.accx.ld.ip q6, %[src], 16, q1, q6\n\t"
        "ee.vmulas.s16.accx.ld.ip q5, %[src], 16, q2, q5\n\t"
        "ee.vmulas.s16.accx.ld.ip q7, %[w], 16, q3, q6\n\t"
        "ee.vmulas.s16.accx.ld.ip q6, %[src], 16, q4, q5\n\t"
        "ee.vld.128.ip q5, %[src], 16\n\t"
        "ee.vmulas.s16.accx.ld.ip q7, %[w], 16, q7, q6\n\t"
        "ee.vld.128.ip q6, %[src], 16\n\t"
        "ee.vmulas.s16.accx.ld.ip q7, %[w], -32, q7, q5\n\t"
        "ee.vmulas.s16.accx q7, q6\n\t"
        "ee.srs.accx %[word], %[shift], 0\n\t"
        "clamps %[word], %[word], 15\n\t"
        "s16i %[word], %[dst], 0\n\t"
        "addi %[dst], %[dst], 4\n\t"
        "1:"
        : [w] "+&a"(path), [src] "+&a"(group), [dst] "+&a"(dst), [word] "=&a"(word)
        : [shift] "a"(14), [bias] "a"(&half) : "memory");
#else
    for (size_t j = 0; j < 4; ++j) dst[2 * j] = Predict(path, group + j * kTaps);
#endif
}

// The regularization term bounds the step below 4.7. Q12 precision
// retains both sign and headroom across the eight errors in this update.
inline void Errors(const Decimated& samples, const int16_t* prediction,
                   int16_t* dst, int16_t* gains, float learning) {
    const auto* x = samples.x;
    const auto* y = samples.y;
    const int16_t step = static_cast<int16_t>(learning * 4096.f + .5f);
#if RODAKOS_DUAL_MIC_PIE
    // Use exact arithmetic shifts throughout. The other SRCMB mode
    // perturbs values near half steps and accumulates error in Q14 taps.
    alignas(16) static constexpr uint16_t bias[8]{2048, 2048, 2048, 2048, 2048, 2048, 2048, 2048};
    asm volatile(
        "ee.vld.l.64.ip q0, %[x], 0\n\t"
        "ee.vld.l.64.ip q1, %[y], 0\n\t"
        "ee.vld.128.ip q2, %[est], 0\n\t"
        "ee.vzip.16 q0, q1\n\t"
        "ee.vldbc.16.ip q3, %[step], 0\n\t"
        "ee.vsubs.s16 q4, q0, q2\n\t"
        "ee.ldqa.u16.128.ip %[bias], 0\n\t"
        "ee.vmulas.s16.qacc q4, q3\n\t"
        "ee.vst.128.ip q4, %[dst], 0\n\t"
        "ee.srcmb.s16.qacc q5, %[shift], 0\n\t"
        "ee.vst.128.ip q5, %[gains], 0"
        :: [x] "a"(x), [y] "a"(y), [est] "a"(prediction), [step] "a"(&step),
           [bias] "a"(bias), [shift] "a"(12), [dst] "a"(dst), [gains] "a"(gains)
        : "memory");
#else
    for (size_t i = 0; i < 8; ++i) {
        const int mic = (i & 1U) ? y[i / 2] : x[i / 2];
        dst[i] = Clamp(mic - prediction[i]);
        gains[i] = Clamp((dst[i] * step + 2048) >> 12);
    }
#endif
}

// Four consecutive shifted views share one coefficient update. Round once
// per block so a stream of small negative deltas cannot bias a quiet tap.
__attribute__((always_inline)) inline void Adapt(int16_t* path, const int16_t* x,
                                                 const int16_t* gain) {
#if RODAKOS_DUAL_MIC_PIE
    alignas(16) static constexpr uint16_t rounding[8]{
        16384, 16384, 16384, 16384, 16384, 16384, 16384, 16384};
    // The last prefetch from a and b is the first row of b and c.
    // The four views share one contiguous allocation.
    const auto* b = x + kTaps;
    const auto* c = x + 2 * kTaps;
    const auto* d = x + 3 * kTaps;
    asm volatile(
        "ee.vldbc.16.ip q0, %[gain], 4\n\t"
        "ee.vldbc.16.ip q1, %[gain], 4\n\t"
        "ee.vldbc.16.ip q2, %[gain], 4\n\t"
        "ee.vldbc.16.ip q3, %[gain], 4\n\t"
        "movi %[gain], 8\n\t"
        "ee.vld.128.ip q4, %[a], 16\n\t"
        "ee.vld.128.ip q5, %[b], 16\n\t"
        "loop %[gain], 1f\n\t"
        "ee.ldqa.u16.128.ip %[r], 0\n\t"
        "ee.vmulas.s16.qacc.ld.ip q4, %[c], 16, q4, q0\n\t"
        "ee.vmulas.s16.qacc.ld.ip q5, %[d], 16, q5, q1\n\t"
        "ee.vmulas.s16.qacc.ld.ip q6, %[w], 0, q4, q2\n\t"
        "ee.vmulas.s16.qacc.ld.ip q4, %[a], 16, q5, q3\n\t"
        "ee.vld.128.ip q5, %[b], 16\n\t"
        "ee.srcmb.s16.qacc q7, %[shift], 0\n\t"
        "ee.vadds.s16 q6, q6, q7\n\t"
        "ee.vst.128.ip q6, %[w], 16\n\t"
        "1:"
        : [w] "+&a"(path), [a] "+&a"(x), [b] "+&a"(b), [c] "+&a"(c),
          [d] "+&a"(d), [gain] "+&a"(gain)
        : [shift] "a"(15), [r] "a"(rounding) : "memory");
#else
    for (size_t i = 0; i < kTaps; ++i) {
        int64_t v = 16384;
        for (size_t n = 0; n < 4; ++n) v += x[i + n * kTaps] * gain[2 * n];
        path[i] = Clamp(path[i] + Clamp(static_cast<int32_t>(v >> 15)));
    }
#endif
}

// Keep each eight-sample row in chronological order. This lets the four
// prediction windows share a single shift register and aligned history.
__attribute__((always_inline)) inline void StorePhases(int16_t* ref, const int16_t* samples,
                                                       int16_t* dest) {
#if RODAKOS_DUAL_MIC_PIE
    asm volatile(
        "ee.vld.128.ip q0, %[r], 0\n\t"
        "ee.vld.l.64.ip q1, %[src], 0\n\t"
        "loop %[len], 1f\n\t"
        "ee.srci.2q q1, q0, 1\n\t"
        "ee.vst.128.ip q0, %[dest], 128\n\t"
        "1:\n\t"
        "ee.vst.128.ip q0, %[r], 0"
        : [dest] "+&a"(dest)
        : [len] "a"(4), [r] "a"(ref), [src] "a"(samples) : "memory");
#else
    for (size_t s = 0; s < 4; ++s) {
        std::move(ref + 1, ref + 8, ref);
        ref[7] = samples[s];
        std::copy_n(ref, 8, dest + s * kTaps);
    }
#endif
}

// Moving the paths back by one vector every eight samples keeps all
// eight delay lines aligned without mirroring the full reference history.
inline void Rotate(int16_t* path) {
#if RODAKOS_DUAL_MIC_PIE
    auto* to = path;
    asm volatile(
        "ee.vld.128.ip q0, %[p], 16\n\t"
        "ee.vld.128.ip q1, %[p], 16\n\t"
        "loop %[n], 1f\n\t"
        "ee.vld.128.ip q2, %[p], 16\n\t"
        "ee.vst.128.ip q1, %[to], 16\n\t"
        "ee.vld.128.ip q1, %[p], 16\n\t"
        "ee.vst.128.ip q2, %[to], 16\n\t"
        "1:\n\t"
        "ee.vst.128.ip q1, %[to], 16\n\t"
        "ee.vst.128.ip q0, %[to], 0\n\t"
        : [p] "+&a"(path), [to] "+&a"(to)
        : [n] "a"(3) : "memory");
#else
    std::rotate(path, path + 8, path + kTaps);
#endif
}

struct Decimator {
    // Two frames per vector. Only read boundaries need a private FIR window.
    alignas(16) int16_t buffer[24 * 4];

    void Push(const int16_t* tdm, size_t offset, size_t count) {
        std::memcpy(buffer + (16 + offset) * 4, tdm, count * 4 * sizeof(int16_t));
    }

    // The two boundary windows overlap by four vectors in buffer.
    // Copy forward, reading one complete row before overwriting it.
    void Remember(const int16_t* window) {
        const auto* src = window + 32;
#if RODAKOS_DUAL_MIC_PIE
        auto* dst = buffer;
        asm volatile(
            "loop %[n], 1f\n\t"
            "ee.vld.l.64.ip q0, %[src], 8\n\t"
            "ee.vld.h.64.ip q0, %[src], 8\n\t"
            "ee.vst.128.ip q0, %[out], 16\n\t"
            "1:"
            : [src] "+&a"(src), [out] "+&a"(dst)
            : [n] "a"(8) : "memory");
#else
        std::memmove(buffer, src, 64 * sizeof(int16_t));
#endif
    }

    static bool QuietReference(const int16_t* buffer) {
        for (size_t i = 16; i < 24; ++i) {
            const auto ref = buffer[i * 4 + 1];
            if (ref > 40 || ref < -40) return false;
        }
        return true;
    }

    __attribute__((always_inline)) static inline void Filter(Decimated& out, const int16_t* buffer) {
        // The eight odd taps precede the center tap in the coefficient table.
        alignas(16) static constexpr auto fir = [] {
            std::array<int16_t, 9> taps{};
            const auto& h = echo_analysis::kHalfBandCoefficients;
            for (size_t i = 0; i < taps.size(); ++i) {
                const float x = h[i == 8 ? 4 : std::min(i, 7 - i)];
                taps[i] = static_cast<int16_t>(x * 32768.f + (x < 0 ? -.5f : .5f));
            }
            return taps;
        }();
#if RODAKOS_DUAL_MIC_PIE
        // Load frames 3/5 through 17/19, then 7/9 through 21/23.
        // Each accumulator lane covers one slot at one output time.
        static_assert(offsetof(Decimated, reference) == 8 && offsetof(Decimated, x) == 16);
        auto* output = &out;
        const auto* coeff = fir.data();
        const int16_t* odd = buffer + 3 * 4;
        const int16_t* even = buffer + 10 * 4;
        asm volatile(
            "ee.zero.qacc\n\t"
            "ee.vldbc.16.ip q1, %[coeff], 2\n\t"
            "loop %[len], 1f\n\t"
            "ee.vld.l.64.ip q0, %[odd], 16\n\t"
            "ee.vld.h.64.ip q0, %[odd], 0\n\t"
            "ee.vmulas.s16.qacc.ldbc.incp q1, %[coeff], q0, q1\n\t"
            "1:\n\t"
            "ee.vld.l.64.ip q0, %[even], 16\n\t"
            "ee.vld.h.64.ip q0, %[even], 16\n\t"
            "ee.vmulas.s16.qacc q0, q1\n\t"
            "addi %[coeff], %[coeff], -18\n\t"
            "addi %[odd], %[odd], -96\n\t"
            "ee.srcmb.s16.qacc q2, %[shift], 0\n\t"
            "ee.zero.qacc\n\t"
            "ee.vldbc.16.ip q1, %[coeff], 2\n\t"
            "loop %[len], 2f\n\t"
            "ee.vld.l.64.ip q0, %[odd], 16\n\t"
            "ee.vld.h.64.ip q0, %[odd], 0\n\t"
            "ee.vmulas.s16.qacc.ldbc.incp q1, %[coeff], q0, q1\n\t"
            "2:\n\t"
            "ee.vld.l.64.ip q0, %[even], 16\n\t"
            "ee.vld.h.64.ip q0, %[even], 16\n\t"
            "ee.vmulas.s16.qacc q0, q1\n\t"
            "ee.srcmb.s16.qacc q3, %[shift], 0\n\t"
            "ee.vunzip.16 q2, q3\n\t"
            "ee.vunzip.16 q2, q3\n\t"
            "ee.vst.128.ip q2, %[out], 16\n\t"
            "ee.vst.l.64.ip q3, %[out], 0"
            : [odd] "+&a"(odd), [even] "+&a"(even), [out] "+&a"(output),
              [coeff] "+&a"(coeff)
            : [len] "a"(8), [shift] "a"(15) : "memory");
#else
        auto channel = [&](size_t slot, int16_t* dst) {
            const int16_t* samples = buffer + slot;
            for (size_t j = 0; j < 4; ++j) {
                int64_t v = fir[8] * samples[(10 + j * 2) * 4];
                for (size_t i = 0; i < 8; ++i) {
                    v += fir[i] * samples[(3 + 2 * (i + j)) * 4];
                }
                dst[j] = Clamp(static_cast<int32_t>(v >> 15));
            }
        };
        channel(0, out.y);
        channel(1, out.reference);
        channel(2, out.x);
#endif
    }
};
}  // namespace rodakos::dual_mic
