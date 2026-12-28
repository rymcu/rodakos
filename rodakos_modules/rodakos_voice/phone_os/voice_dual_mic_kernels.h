#pragma once

#include "phone_os/voice_echo_analysis.h"

#ifdef ESP_PLATFORM
#include <sdkconfig.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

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

#if !RODAKOS_DUAL_MIC_PIE
inline int16_t Step(float sample) {
    return Clamp(static_cast<int32_t>(std::nearbyint(sample)));
}

// Q14 coefficients. Leave eight fractional bits on the echo prediction.
inline float Predict(const int16_t* weights, const int16_t* signal) {
    int64_t a = 0, b = 0, c = 0, d = 0;
    for (size_t j = 0; j < kTaps; j += 4) {
        a += weights[j] * signal[j];
        b += weights[j + 1] * signal[j + 1];
        c += weights[j + 2] * signal[j + 2];
        d += weights[j + 3] * signal[j + 3];
    }
    return static_cast<float>((a + b + c + d) >> 6) * (1.f / 256.f);
}
#endif

// Retain five of the eight Q14 coefficient vectors across four dot products.
// A shift of six on ACCX leaves eight fractional bits on the echo estimate.
// Interleave the residuals at stride two directly in the packed FFT input.
__attribute__((always_inline)) inline void PredictQuad(const int16_t* path, const int16_t* group,
                                                        const int16_t* signal, int16_t* dst,
                                                        int16_t* gain, float step) {
#if RODAKOS_DUAL_MIC_PIE
    int16_t* g = gain;
    const auto* w = path;
    auto* src = group;
    int32_t word, sample;
    float prediction, error, update;
    asm volatile(
        "ee.vld.128.ip q0, %[w], 16\n\t"
        "ee.vld.128.ip q1, %[w], 16\n\t"
        "ee.vld.128.ip q2, %[w], 16\n\t"
        "ee.vld.128.ip q3, %[w], 16\n\t"
        "ee.vld.128.ip q4, %[w], 16\n\t"
        "movi %[sample], 4\n\t"
        "loop %[sample], 1f\n\t"
        "ee.zero.accx\n\t"
        "ee.vld.128.ip q5, %[src], 16\n\t"
        "ee.vmulas.s16.accx.ld.ip q6, %[src], 16, q0, q5\n\t"
        "ee.vmulas.s16.accx.ld.ip q5, %[src], 16, q1, q6\n\t"
        "ee.vmulas.s16.accx.ld.ip q6, %[src], 16, q2, q5\n\t"
        "ee.vmulas.s16.accx.ld.ip q5, %[src], 16, q3, q6\n\t"
        "ee.vmulas.s16.accx.ld.ip q6, %[src], 16, q4, q5\n\t"
        "ee.vld.128.ip q7, %[w], 16\n\t"
        "ee.vmulas.s16.accx.ld.ip q5, %[src], 16, q7, q6\n\t"
        "ee.vld.128.ip q7, %[w], 16\n\t"
        "ee.vmulas.s16.accx.ld.ip q6, %[src], 16, q7, q5\n\t"
        "ee.vld.128.ip q7, %[w], -32\n\t"
        "ee.vmulas.s16.accx q7, q6\n\t"
        "l16si %[sample], %[sig], 0\n\t"
        "ee.srs.accx %[word], %[shift], 0\n\t"
        "float.s %[err], %[sample], 0\n\t"
        "float.s %[pred], %[word], 8\n\t"
        "addi %[sig], %[sig], 2\n\t"
        "sub.s %[err], %[err], %[pred]\n\t"
        "mul.s %[upd], %[err], %[step]\n\t"
        "round.s %[word], %[err], 0\n\t"
        "round.s %[sample], %[upd], 0\n\t"
        "clamps %[word], %[word], 15\n\t"
        "clamps %[sample], %[sample], 15\n\t"
        "s16i %[word], %[dst], 0\n\t"
        "s16i %[sample], %[g], 0\n\t"
        "addi %[dst], %[dst], 4\n\t"
        "addi %[g], %[g], 2\n\t"
        "1:"
        : [g] "+&a"(g), [w] "+&a"(w), [src] "+&a"(src), [sig] "+&a"(signal),
          [dst] "+&a"(dst), [word] "=&a"(word), [sample] "=&a"(sample),
          [err] "=&f"(error), [pred] "=&f"(prediction), [upd] "=&f"(update)
        : [shift] "a"(6), [step] "f"(step) : "memory");
#else
    for (size_t s = 0; s < 4; ++s) {
        const float error = signal[s] - Predict(path, group + kTaps * s);
        gain[s] = Step(step * error);
        dst[2 * s] = Step(error);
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
    const auto* b = x + kTaps;
    const auto* c = x + 2 * kTaps;
    const auto* d = x + 3 * kTaps;
    asm volatile(
        "ee.vldbc.16.ip q0, %[gain], 2\n\t"
        "ee.vldbc.16.ip q1, %[gain], 2\n\t"
        "ee.vldbc.16.ip q2, %[gain], 2\n\t"
        "ee.vldbc.16.ip q3, %[gain], 2\n\t"
        "movi %[gain], 8\n\t"
        "loop %[gain], 1f\n\t"
        "ee.ldqa.u16.128.ip %[r], 0\n\t"
        "ee.vld.128.ip q4, %[a], 16\n\t"
        "ee.vmulas.s16.qacc.ld.ip q5, %[b], 16, q4, q0\n\t"
        "ee.vmulas.s16.qacc.ld.ip q4, %[c], 16, q5, q1\n\t"
        "ee.vmulas.s16.qacc.ld.ip q5, %[d], 16, q4, q2\n\t"
        "ee.vmulas.s16.qacc.ld.ip q6, %[w], 0, q5, q3\n\t"
        "ee.srcmb.s16.qacc q7, %[shift], 1\n\t"
        "ee.vadds.s16 q6, q6, q7\n\t"
        "ee.vst.128.ip q6, %[w], 16\n\t"
        "1:"
        : [w] "+&a"(path), [a] "+&a"(x), [b] "+&a"(b), [c] "+&a"(c),
          [d] "+&a"(d), [gain] "+&a"(gain)
        : [shift] "a"(15), [r] "a"(rounding) : "memory");
#else
    for (size_t i = 0; i < kTaps; ++i) {
        int64_t v = 16384;
        for (size_t n = 0; n < 4; ++n) v += x[i + n * kTaps] * gain[n];
        path[i] = Clamp(path[i] + Clamp(static_cast<int32_t>(v >> 15)));
    }
#endif
}

__attribute__((always_inline)) inline void StorePhase(const int16_t* in, int16_t* out) {
#if RODAKOS_DUAL_MIC_PIE
    asm volatile(
        "ee.ld.128.usar.ip q0, %[in], 16\n\t"
        "ee.ld.128.usar.ip q1, %[in], 16\n\t"
        "ee.src.q q2, q0, q1\n\t"
        "ee.vst.128.ip q2, %[out], 0"
        : [in] "+&a"(in), [out] "+&a"(out) :: "memory");
#else
    for (size_t i = 0; i < 8; ++i) out[i] = in[i];
#endif
}

// Moving the paths back by one vector every eight samples keeps all
// eight delay lines aligned without mirroring the full reference history.
inline void Rotate(int16_t* path) {
#if RODAKOS_DUAL_MIC_PIE
    auto* to = path;
    asm volatile(
        "ee.vld.128.ip q0, %[p], 16\n\t"
        "loop %[n], 1f\n\t"
        "ee.vld.128.ip q1, %[p], 16\n\t"
        "ee.vst.128.ip q1, %[to], 16\n\t"
        "1:\n\t"
        "ee.vst.128.ip q0, %[to], 0"
        : [p] "+&a"(path), [to] "+&a"(to)
        : [n] "a"(7) : "memory");
#else
    std::rotate(path, path + 8, path + kTaps);
#endif
}

struct Decimator {
    alignas(16) int16_t channels[3][24];

    // The four outputs share the same three rows of eight input samples.
    __attribute__((always_inline)) static inline void Filter(int16_t* row, int16_t* output) {
        // Each row advances two input samples. The odd taps mirror the
        // first four weights around the center coefficient of the wake FIR.
        alignas(16) static constexpr auto fir = [] {
            std::array<std::array<int16_t, 24>, 4> rows{};
            const auto quantize = [](float x) {
                return static_cast<int16_t>(x * 32768.f + (x < 0 ? -.5f : .5f));
            };
            const auto& h = echo_analysis::kHalfBandCoefficients;
            for (size_t j = 0; j < rows.size(); ++j) {
                const size_t mid = 10 + 2 * j;
                rows[j][mid] = quantize(h[4]);
                for (size_t i = 0; i < 4; ++i) {
                    const size_t offset = 7 - 2 * i;
                    rows[j][mid - offset] = rows[j][mid + offset] = quantize(h[i]);
                }
            }
            return rows;
        }();
#if RODAKOS_DUAL_MIC_PIE
        const auto* coeff = &fir[0][0];
        auto* next = row;
        int32_t v;
        asm volatile(
            "ee.vld.128.ip q0, %[in], 16\n\t"
            "ee.vld.128.ip q1, %[in], 16\n\t"
            "ee.vld.128.ip q2, %[in], 16\n\t"
            "ee.vst.128.ip q1, %[next], 16\n\t"
            "ee.vst.128.ip q2, %[next], 0\n\t"
            "movi %[in], 4\n\t"
            "loop %[in], 1f\n\t"
            "ee.zero.accx\n\t"
            "ee.vld.128.ip q3, %[coeff], 16\n\t"
            "ee.vmulas.s16.accx.ld.ip q4, %[coeff], 16, q3, q0\n\t"
            "ee.vmulas.s16.accx.ld.ip q5, %[coeff], 16, q4, q1\n\t"
            "ee.vmulas.s16.accx q5, q2\n\t"
            "ee.srs.accx %[v], %[shift], 0\n\t"
            "clamps %[v], %[v], 15\n\t"
            "s16i %[v], %[out], 0\n\t"
            "addi %[out], %[out], 2\n\t"
            "1:"
            : [in] "+&a"(row), [coeff] "+&a"(coeff), [v] "=&a"(v),
              [out] "+&a"(output), [next] "+&a"(next)
            : [shift] "a"(15) : "memory");
#else
        for (size_t j = 0; j < 4; ++j) {
            int64_t v = 0;
            for (size_t i = 0; i < 24; ++i) v += row[i] * fir[j][i];
            output[j] = Clamp(static_cast<int32_t>(v >> 15));
        }
        for (size_t i = 0; i < 16; ++i) row[i] = row[i + 8];
#endif
    }

    void PushInterior(const int16_t* tdm) {
#if RODAKOS_DUAL_MIC_PIE
        // All five aligned vector loads lie inside this read, including both neighbors.
        asm volatile(
            "ee.ld.128.usar.ip q0, %[in], 16\n\t"
            "ee.ld.128.usar.ip q1, %[in], 16\n\t"
            "ee.ld.128.usar.ip q2, %[in], 16\n\t"
            "ee.ld.128.usar.ip q3, %[in], 16\n\t"
            "ee.ld.128.usar.ip q4, %[in], 16\n\t"
            "ee.src.q q0, q0, q1\n\t"
            "ee.src.q q1, q1, q2\n\t"
            "ee.src.q q2, q2, q3\n\t"
            "ee.src.q q3, q3, q4\n\t"
            "ee.vunzip.16 q0, q1\n\t"
            "ee.vunzip.16 q2, q3\n\t"
            "ee.vunzip.16 q0, q2\n\t"
            "ee.vunzip.16 q1, q3\n\t"
            "ee.vst.128.ip q2, %[x], 0\n\t"
            "ee.vst.128.ip q0, %[y], 0\n\t"
            "ee.vst.128.ip q1, %[ref], 0"
            : [in] "+&a"(tdm)
            : [x] "a"(channels[0] + 16), [y] "a"(channels[1] + 16),
              [ref] "a"(channels[2] + 16) : "memory");
#else
        Push(tdm, 0, 8);
#endif
    }

    // The first and last groups must never read outside the supplied span.
    void PushBlock(const int16_t* tdm) {
#if RODAKOS_DUAL_MIC_PIE
        if ((reinterpret_cast<uintptr_t>(tdm) & 15) == 0) {
            asm volatile(
                "ee.vld.128.ip q0, %[in], 16\n\t"
                "ee.vld.128.ip q1, %[in], 16\n\t"
                "ee.vld.128.ip q2, %[in], 16\n\t"
                "ee.vld.128.ip q3, %[in], 16\n\t"
                "ee.vunzip.16 q0, q1\n\t"
                "ee.vunzip.16 q2, q3\n\t"
                "ee.vunzip.16 q0, q2\n\t"
                "ee.vunzip.16 q1, q3\n\t"
                "ee.vst.128.ip q2, %[x], 0\n\t"
                "ee.vst.128.ip q0, %[y], 0\n\t"
                "ee.vst.128.ip q1, %[ref], 0"
                : [in] "+&a"(tdm)
                : [x] "a"(channels[0] + 16), [y] "a"(channels[1] + 16),
                  [ref] "a"(channels[2] + 16) : "memory");
            return;
        }
#endif
        Push(tdm, 0, 8);
    }

    void Push(const int16_t* input, size_t offset, size_t count) {
        for (size_t n = 16 + offset; n < 16 + offset + count; ++n, input += 4) {
            channels[0][n] = input[2];
            channels[1][n] = input[0];
            channels[2][n] = input[1];
        }
    }
};
}  // namespace rodakos::dual_mic
