#pragma once

#include "phone_os/voice_echo_analysis.h"

#ifdef ESP_PLATFORM
#include <esp_attr.h>
#include <sdkconfig.h>
#define RODAKOS_DUAL_MIC_HOT IRAM_ATTR
#else
#define RODAKOS_DUAL_MIC_HOT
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
static_assert(kTaps == 64);  // Sixteen rows of four pairs of coefficients.

inline int16_t Clamp(int32_t value) {
    return static_cast<int16_t>(std::clamp<int32_t>(value, -32768, 32767));
}

struct alignas(16) Decimated {
    int16_t y[4], reference[4], x[4];
};

// Suppress low-frequency motion before adaptation. A fixed four-sample
// delay alone would also cancel 2 kHz at the 8 kHz analysis rate.
struct alignas(16) MicHistory {
    int16_t last[8];

    void Filter(const Decimated& samples, int16_t* dst) {
        const auto* x = samples.x;
        const auto* y = samples.y;
#if RODAKOS_DUAL_MIC_PIE
        // Keep both sums in the wide accumulator through the division.
        // Adding full-scale samples in a 16-bit lane would clip first.
        const int16_t one = 1;
        asm volatile(
            "ee.vld.l.64.ip q0, %[x], 0\n\t"
            "ee.vld.l.64.ip q1, %[y], 0\n\t"
            "ee.vld.128.ip q3, %[prev], 0\n\t"
            "ee.vzip.16 q0, q1\n\t"
            "ee.zero.qacc\n\t"
            "ee.vst.128.ip q0, %[prev], 0\n\t"
            "ee.vldbc.16.ip q1, %[one], 0\n\t"
            "ee.vmulas.s16.qacc q3, q1\n\t"
            "ee.srci.2q q0, q3, 3\n\t"
            "ee.vmulas.s16.qacc.ld.ip q0, %[prev], 0, q3, q1\n\t"
            "ee.srcmb.s16.qacc q2, %[shift], 0\n\t"
            "ee.vsubs.s16 q4, q0, q2\n\t"
            "ee.vst.128.ip q4, %[out], 0"
            :: [out] "a"(dst), [x] "a"(x), [y] "a"(y),
               [prev] "a"(last), [one] "a"(&one), [shift] "a"(1) : "memory");
#else
        for (size_t j = 0; j < 4; ++j) {
            for (size_t ch = 0; ch < 2; ++ch) {
                const size_t k = 2 * j + ch;
                const int16_t sample = ch == 0 ? x[j] : y[j];
                const int mean = (last[k] + last[(k + 2) % 8]) >> 1;
                last[k] = sample;
                dst[k] = Clamp(sample - mean);
            }
        }
#endif
    }
};


// In each 4 x 4 tile, row j holds four successive samples for one
// prediction. Time runs forward both within a row and between rows, so
// column j contains the same values as row j. Duplicate each sample for
// the two microphone paths. One traversal predicts four pairs of echoes.
struct alignas(16) Paths {
    int16_t taps[2 * kTaps];
    // Both loops prefetch two whole vectors on the final iteration.
    int16_t history[8 * kTaps + 16];
    int16_t previous[4];
    size_t offset;

    __attribute__((always_inline)) inline void ClearHistory() {
        // Keep offset and the learned taps in the same rotation across a pause,
        // without emitting a Flash libc memset call when called from IRAM.
        for (size_t i = 0; i < sizeof(history) / sizeof(history[0]); ++i) {
            history[i] = 0;
#ifdef __XTENSA__
            asm volatile("" ::: "memory");
#endif
        }
        for (size_t i = 0; i < sizeof(previous) / sizeof(previous[0]); ++i) {
            previous[i] = 0;
        }
    }

    void Append(const int16_t* block) {
        auto* dst = history + 8 * offset;
        offset = (offset + 4) % kTaps;
#if RODAKOS_DUAL_MIC_PIE
        asm volatile(
            "ee.vld.l.64.ip q0, %[prev], 0\n\t"
            "ee.vld.l.64.ip q1, %[prev], 0\n\t"
            "ee.vld.l.64.ip q2, %[next], 0\n\t"
            "ee.vld.l.64.ip q3, %[next], 0\n\t"
            "ee.vzip.16 q0, q1\n\t"
            "ee.vst.l.64.ip q2, %[prev], 0\n\t"
            "ee.vzip.16 q2, q3\n\t"
            "loop %[count], 1f\n\t"
            "ee.srci.2q q2, q0, 3\n\t"
            "ee.vst.128.ip q0, %[out], 16\n\t"
            "1:"
            : [out] "+&a"(dst)
            : [prev] "a"(previous), [next] "a"(block), [count] "a"(4)
            : "memory");
#else
        for (size_t j = 0; j < 4; ++j) {
            std::move(previous + 1, previous + 4, previous);
            previous[3] = block[j];
            for (size_t k = 0; k < 4; ++k) {
                *dst++ = previous[k];
                *dst++ = previous[k];
            }
        }
#endif
    }

    alignas(16) static constexpr uint16_t kPredictBias[8]{
        8192, 8192, 8192, 8192, 8192, 8192, 8192, 8192};
    alignas(16) static constexpr uint16_t kAdaptBias[8]{
        16384, 16384, 16384, 16384, 16384, 16384, 16384, 16384};

    void Predict(int16_t* prediction, const uint16_t* bias = kPredictBias) const {
#if RODAKOS_DUAL_MIC_PIE
        auto* w = taps;
        auto* src = history;
        asm volatile(
            "ee.ldqa.u16.128.ip %[bias], 0\n\t"
            "ee.vld.128.ip q0, %[src], 16\n\t"
            "ee.vld.128.ip q1, %[src], 16\n\t"
            "loop %[count], 1f\n\t"
            "ee.vldbc.32.ip q2, %[w], 4\n\t"
            "ee.vldbc.32.ip q3, %[w], 4\n\t"
            "ee.vmulas.s16.qacc.ld.ip q0, %[src], 16, q0, q2\n\t"
            "ee.vmulas.s16.qacc.ld.ip q1, %[src], 16, q1, q3\n\t"
            "1:\n\t"
            "ee.srcmb.s16.qacc q0, %[shift], 0\n\t"
            "ee.vst.128.ip q0, %[out], 0"
            : [w] "+&a"(w), [src] "+&a"(src)
            : [bias] "a"(bias), [shift] "a"(14), [out] "a"(prediction), [count] "a"(32)
            : "memory");
#else
        (void)bias;
        for (size_t j = 0; j < 8; ++j) {
            int64_t value = 8192;
            for (size_t i = 0; i < kTaps; ++i) {
                value += taps[2 * i + (j & 1U)] * history[8 * i + j];
            }
            prediction[j] = Clamp(static_cast<int32_t>(value >> 14));
        }
#endif
    }

    // Each new tile displaces the oldest one. Move the weights forward
    // by one tile as the update is stored, wrapping the last one to zero.
    // Q7 holds the previous update while the next one is computed.
    void Adapt(const int16_t* gain, const uint16_t* bias = kAdaptBias) {
#if RODAKOS_DUAL_MIC_PIE
        auto* w = taps;
        auto* src = history;
        asm volatile(
            "ee.zero.q q7\n\t"
            "ee.vldbc.32.ip q0, %[d], 4\n\t"
            "ee.vldbc.32.ip q1, %[d], 4\n\t"
            "ee.vldbc.32.ip q2, %[d], 4\n\t"
            "ee.vldbc.32.ip q3, %[d], 4\n\t"
            "ee.vld.128.ip q4, %[src], 16\n\t"
            "ee.vld.128.ip q5, %[src], 16\n\t"
            "loop %[count], 1f\n\t"
            "ee.ldqa.u16.128.ip %[bias], 0\n\t"
            "ee.vmulas.s16.qacc.ld.ip q4, %[src], 16, q4, q0\n\t"
            "ee.vmulas.s16.qacc.ld.ip q5, %[src], 16, q5, q1\n\t"
            "ee.vmulas.s16.qacc.ld.ip q6, %[w], 0, q4, q2\n\t"
            "ee.vmulas.s16.qacc.ld.ip q4, %[src], 16, q5, q3\n\t"
            "ee.srcmb.s16.qacc q5, %[shift], 0\n\t"
            "ee.vadds.s16.st.incp q7, %[w], q7, q6, q5\n\t"
            "ee.vld.128.ip q5, %[src], 16\n\t"
            "1:\n\t"
            "ee.vst.128.ip q7, %[first], 0"
            : [w] "+&a"(w), [src] "+&a"(src), [d] "+&a"(gain)
            : [bias] "a"(bias), [first] "a"(taps), [count] "a"(16), [shift] "a"(15)
            : "memory");
#else
        (void)bias;
        for (size_t i = 0; i < kTaps; ++i) {
            for (size_t ch = 0; ch < 2; ++ch) {
                int64_t delta = 16384;
                for (size_t j = ch; j < 8; j += 2) delta += history[8 * i + j] * gain[j];
                auto& w = taps[2 * i + ch];
                w = Clamp(w + Clamp(static_cast<int32_t>(delta >> 15)));
            }
        }
        Rotate();
#endif
    }

    __attribute__((always_inline)) inline void Rotate() {
#if RODAKOS_DUAL_MIC_PIE
        auto* p = taps;
        auto* w = taps + 8;
        asm volatile(
            "ee.vld.128.ip q0, %[p], 16\n\t"
            "loop %[count], 1f\n\t"
            "ee.vld.128.ip q1, %[p], 16\n\t"
            "ee.vst.128.ip q0, %[w], 16\n\t"
            "ee.vld.128.ip q0, %[p], 16\n\t"
            "ee.vst.128.ip q1, %[w], 16\n\t"
            "1:\n\t"
            "ee.vld.128.ip q1, %[p], 0\n\t"
            "ee.vst.128.ip q0, %[w], 0\n\t"
            "ee.vst.128.ip q1, %[first], 0"
            : [w] "+&a"(w), [p] "+&a"(p)
            : [count] "a"(7), [first] "a"(taps) : "memory");
#else
        std::rotate(taps, taps + 2 * kTaps - 8, taps + 2 * kTaps);
#endif
    }
};

inline void Subtract(int16_t* pairs, const int16_t* prediction) {
#if RODAKOS_DUAL_MIC_PIE
    asm volatile(
        "ee.vld.128.ip q0, %[pairs], 0\n\t"
        "ee.vld.128.ip q2, %[est], 0\n\t"
        "ee.vsubs.s16 q4, q0, q2\n\t"
        "ee.vst.128.ip q4, %[pairs], 0"
        :: [pairs] "a"(pairs), [est] "a"(prediction)
        : "memory");
#else
    for (size_t i = 0; i < 8; ++i) {
        pairs[i] = Clamp(pairs[i] - prediction[i]);
    }
#endif
}

alignas(16) inline constexpr uint16_t kErrorBias[8]{
    2048, 2048, 2048, 2048, 2048, 2048, 2048, 2048};

// The regularization term bounds the step below 7.5. Q12 precision
// retains both sign and headroom across the eight errors in this update.
inline void Errors(int16_t* pairs, const int16_t* prediction, int16_t* gains, float learning,
                   const uint16_t* bias = kErrorBias) {
    const float clamped = std::clamp(learning, 0.f, 7.5f);
    const int16_t step = static_cast<int16_t>(clamped * 4096.f + .5f);
#if RODAKOS_DUAL_MIC_PIE
    // Use exact arithmetic shifts throughout. The other SRCMB mode
    // perturbs values near half steps and accumulates error in Q14 taps.
    asm volatile(
        "ee.vld.128.ip q0, %[pairs], 0\n\t"
        "ee.vld.128.ip q2, %[est], 0\n\t"
        "ee.vldbc.16.ip q3, %[step], 0\n\t"
        "ee.vsubs.s16 q4, q0, q2\n\t"
        "ee.ldqa.u16.128.ip %[bias], 0\n\t"
        "ee.vmulas.s16.qacc q4, q3\n\t"
        "ee.vst.128.ip q4, %[pairs], 0\n\t"
        "ee.srcmb.s16.qacc q5, %[shift], 0\n\t"
        "ee.vst.128.ip q5, %[gains], 0"
        :: [pairs] "a"(pairs), [est] "a"(prediction), [step] "a"(&step),
           [bias] "a"(bias), [shift] "a"(12), [gains] "a"(gains)
        : "memory");
#else
    (void)bias;
    for (size_t i = 0; i < 8; ++i) {
        pairs[i] = Clamp(pairs[i] - prediction[i]);
        gains[i] = Clamp((pairs[i] * step + 2048) >> 12);
    }
#endif
}

struct Decimator {
    // Two frames per vector. Only read boundaries need a private FIR window.
    alignas(16) int16_t buffer[24 * 4];

    __attribute__((always_inline)) inline void Push(
        const int16_t* tdm, size_t offset, size_t count) {
        auto* dst = buffer + (16 + offset) * 4;
        const size_t samples = count * 4;
        for (size_t i = 0; i < samples; ++i) {
            dst[i] = tdm[i];
#if RODAKOS_DUAL_MIC_PIE
            asm volatile("" ::: "memory");
#endif
        }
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

    static bool QuietReference(const int16_t* buffer, bool include_history = false) {
        // Filter() can still see samples 3..15 of the FIR window when the
        // newest eight frames are silent and the decimated norm is small.
        for (size_t i = include_history ? 3 : 16; i < 24; ++i) {
            const auto ref = buffer[i * 4 + 1];
            if (ref > 40 || ref < -40) return false;
        }
        return true;
    }

    // The eight odd taps precede the center tap in the coefficient table.
    alignas(16) static constexpr auto kFir = [] {
        std::array<int16_t, 9> taps{};
        const auto& h = echo_analysis::kHalfBandCoefficients;
        for (size_t i = 0; i < taps.size(); ++i) {
            const float x = h[i == 8 ? 4 : std::min(i, 7 - i)];
            taps[i] = static_cast<int16_t>(x * 32768.f + (x < 0 ? -.5f : .5f));
        }
        return taps;
    }();

    __attribute__((always_inline)) static inline void Filter(
        Decimated& out, const int16_t* buffer, const int16_t* fir = kFir.data()) {
#if RODAKOS_DUAL_MIC_PIE
        // Load frames 3/5 through 17/19, then 7/9 through 21/23.
        // Each accumulator lane covers one slot at one output time.
        static_assert(offsetof(Decimated, reference) == 8 && offsetof(Decimated, x) == 16);
        auto* output = &out;
        const auto* coeff = fir;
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
