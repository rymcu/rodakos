#include "test_framework.h"
#include "phone_os/voice_dual_mic_fft.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace {
size_t ReverseBin(size_t index) {
    size_t result = 0;
    for (unsigned bit = 0; bit < 7; ++bit) result = (result << 1) | ((index >> bit) & 1U);
    return result;
}
}  // namespace

RODAK_TEST("Packed residual FFT agrees with independent real DFTs including DC and Nyquist") {
    constexpr double tau = 6.283185307179586;
    alignas(16) std::array<int16_t, 256> data;
    alignas(16) std::array<int16_t, 128> roots;
    uint32_t seed = 53;
    for (auto& value : data) {
        seed = 1664525U * seed + 1013904223U;
        value = static_cast<int16_t>(static_cast<int>(seed >> 17) - 16384);
    }
    const auto input = data;
    for (size_t k = 0; k < 64; ++k) {
        const double angle = tau * ReverseBin(k) / 256;
        roots[2 * k] = static_cast<int16_t>(32767 * std::cos(angle));
        roots[2 * k + 1] = static_cast<int16_t>(32767 * std::sin(angle));
    }
    rodakos::dual_mic::Transform(data.data(), roots.data());
    for (size_t k = 0; k <= 64; ++k) {
        const auto a = 2 * ReverseBin(k);
        const auto b = 2 * ReverseBin((128 - k) % 128);
        const auto spectra = rodakos::dual_mic::Unpack(data.data() + a, data.data() + b);
        const double re[] = {spectra.x.re * 32., spectra.y.re * 32.};
        const double im[] = {spectra.x.im * 32., spectra.y.im * 32.};
        for (unsigned mic = 0; mic < 2; ++mic) {
            double real = 0, imaginary = 0;
            for (size_t n = 0; n < 128; ++n) {
                const double phase = tau * k * n / 128;
                real += input[2 * n + mic] * std::cos(phase);
                imaginary -= input[2 * n + mic] * std::sin(phase);
            }
            // Each of the seven Q15 stages can lose a fractional bit.
            RODAK_CHECK(std::abs(re[mic] - real / 128) < 9.);
            RODAK_CHECK(std::abs(im[mic] - imaginary / 128) < 9.);
        }
    }
}  // namespace

RODAK_TEST("Dual mic arithmetic saturates large updates and keeps the prediction scale") {
    using namespace rodakos::dual_mic;
    alignas(16) int16_t weights[64]{};
    alignas(16) int16_t history[4 * 64]{};
    for (auto& sample : history) sample = -32768;
    weights[63] = 16384;
    RODAK_CHECK_EQ(Predict(weights, history), -32768.f);
    for (auto& coefficient : weights) coefficient = -32768;
    RODAK_CHECK_EQ(Predict(weights, history), 4194304.f);
    const int16_t positive[4]{32767, 32767, 32767, 32767};
    Adapt(weights, history, positive);
    for (auto coefficient : weights) RODAK_CHECK_EQ(coefficient, -32768);
    const int16_t negative[4]{-32768, -32768, -32768, -32768};
    for (auto& coefficient : weights) coefficient = 30000;
    Adapt(weights, history, negative);
    for (auto coefficient : weights) RODAK_CHECK_EQ(coefficient, 32767);
}

RODAK_TEST("The Q15 decimator follows the wake half-band filter on MIC1, MIC2 and MIC3") {
    using rodakos::dual_mic::Decimator;
    Decimator whole{};
    Decimator split{};
    rodakos::echo_analysis::HalfBand reference[3]{};
    constexpr size_t slots[] = {2, 0, 1};
    alignas(16) std::array<int16_t, 32> tdm{};
    uint32_t seed = 719;
    for (int group = 0; group < 160; ++group) {
        for (auto& value : tdm) {
            seed = seed * 1664525U + 1013904223U;
            value = static_cast<int16_t>(static_cast<int>(seed >> 16) - 32768);
        }
        whole.PushBlock(tdm.data());
        split.Push(tdm.data(), 0, 3);
        split.Push(tdm.data() + 12, 3, 5);
        for (size_t k = 0; k < 3; ++k) {
            int16_t a[4], b[4];
            Decimator::Filter(whole.channels[k], a);
            Decimator::Filter(split.channels[k], b);
            for (size_t j = 0; j < 4; ++j) {
                const auto* pair = tdm.data() + 8 * j + slots[k];
                const float expected = reference[k].Decimate(pair[0], pair[4]);
                const auto limited = std::clamp(expected, -32768.f, 32767.f);
                RODAK_CHECK_EQ(a[j], b[j]);
                RODAK_CHECK(std::abs(a[j] - limited) <= 5.f);
            }
        }
    }
}  // namespace

RODAK_TEST("Eight aligned phases give the same predictions as a sliding 64-sample window") {
    using namespace rodakos::dual_mic;
    alignas(16) int16_t weights[kTaps]{};
    alignas(16) int16_t phases[8][kTaps]{};
    alignas(16) int16_t newest[16]{};
    int16_t taps[kTaps]{};
    int16_t samples[kTaps]{};
    uint32_t seed = 317;
    for (size_t j = 0; j < kTaps; ++j) weights[j] = taps[j] = static_cast<int16_t>(127 * static_cast<int>(j) - 4000);
    size_t pos = 0;
    for (size_t n = 0; n < 1024; ++n) {
        const size_t phase = n % 8;
        if (phase == 0) {
            Rotate(weights);
            pos = (pos + kTaps - 8) % kTaps;
        }
        seed = seed * 1664525U + 1013904223U;
        const auto now = static_cast<int16_t>(static_cast<int>(seed >> 16) - 32768);
        newest[7 - phase] = newest[15 - phase] = now;
        StorePhase(newest + 7 - phase, phases[phase] + pos);
        std::move_backward(samples, samples + kTaps - 1, samples + kTaps);
        samples[0] = now;
        int64_t expected = 0;
        for (size_t j = 0; j < kTaps; ++j) expected += taps[j] * samples[j];
        RODAK_CHECK_EQ(Predict(weights, phases[phase]), static_cast<float>(expected >> 6) / 256.f);
    }
}
