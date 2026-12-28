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

RODAK_TEST("Q15 window, twiddles and packed bin pairs match the analytic tables") {
    constexpr double pi = 3.141592653589793;
    constexpr auto& table = rodakos::dual_mic::kTables;
    for (size_t k = 0; k < 128; ++k) {
        const auto expected = static_cast<int16_t>(32767 * std::sin(pi * (k + .5) / 128));
        RODAK_CHECK_EQ(table.window[2 * k], expected);
        RODAK_CHECK_EQ(table.window[2 * k + 1], expected);
        if (k < 64) {
            const double angle = pi * ReverseBin(k) / 128;
            RODAK_CHECK_EQ(table.twiddle[2 * k], static_cast<int16_t>(32767 * std::cos(angle)));
            RODAK_CHECK_EQ(table.twiddle[2 * k + 1], static_cast<int16_t>(32767 * std::sin(angle)));
        }
        if (k <= 64) {
            RODAK_CHECK_EQ(table.indices[k][0], 2 * ReverseBin(k));
            RODAK_CHECK_EQ(table.indices[k][1], 2 * ReverseBin((128 - k) % 128));
        }
    }
}

RODAK_TEST("Packed residual FFT agrees with independent real DFTs including DC and Nyquist") {
    constexpr double tau = 6.283185307179586;
    alignas(16) std::array<int16_t, 256> data;
    constexpr auto& table = rodakos::dual_mic::kTables;
    uint32_t seed = 53;
    for (auto& value : data) {
        seed = 1664525U * seed + 1013904223U;
        value = static_cast<int16_t>(static_cast<int>(seed >> 17) - 16384);
    }
    const auto input = data;
    rodakos::dual_mic::Transform(data.data(), table.twiddle);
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
}

RODAK_TEST("Dual mic arithmetic saturates large updates and keeps the prediction scale") {
    using namespace rodakos::dual_mic;
    alignas(16) int16_t weights[64]{};
    alignas(16) int16_t history[4 * 64]{};
    for (auto& sample : history) sample = -32768;
    weights[63] = 16384;
    RODAK_CHECK_EQ(Predict(weights, history), -32768);
    for (auto& coefficient : weights) coefficient = -32768;
    RODAK_CHECK_EQ(Predict(weights, history), 32767);
    const int16_t positive[8]{32767, -1, 32767, -1, 32767, -1, 32767, -1};
    Adapt(weights, history, positive);
    for (auto coefficient : weights) RODAK_CHECK_EQ(coefficient, -32768);
    const int16_t negative[8]{-32768, 1, -32768, 1, -32768, 1, -32768, 1};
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
        whole.Push(tdm.data(), 0, 8);
        split.Push(tdm.data(), 0, 3);
        split.Push(tdm.data() + 12, 3, 5);
        rodakos::dual_mic::Decimated a, b;
        Decimator::Filter(a, whole.buffer);
        Decimator::Filter(b, split.buffer);
        whole.Remember(whole.buffer);
        split.Remember(split.buffer);
        const int16_t* decoded[] = {a.x, a.y, a.reference};
        const int16_t* fragments[] = {b.x, b.y, b.reference};
        for (size_t k = 0; k < 3; ++k) {
            for (size_t j = 0; j < 4; ++j) {
                const auto* pair = tdm.data() + 8 * j + slots[k];
                const float expected = reference[k].Decimate(pair[0], pair[4]);
                const auto limited = std::clamp(expected, -32768.f, 32767.f);
                RODAK_CHECK_EQ(decoded[k][j], fragments[k][j]);
                RODAK_CHECK(std::abs(decoded[k][j] - limited) <= 5.f);
            }
        }
    }
}

RODAK_TEST("Eight aligned phases give the same predictions as a sliding 64-sample window") {
    using namespace rodakos::dual_mic;
    alignas(16) int16_t weights[kTaps]{};
    alignas(16) int16_t phases[8 * kTaps]{};
    alignas(16) int16_t newest[8]{};
    alignas(16) int16_t incoming[4];
    int16_t taps[kTaps]{};
    int16_t samples[kTaps]{};
    uint32_t seed = 317;
    for (size_t j = 0; j < kTaps; ++j) {
        taps[j] = static_cast<int16_t>(127 * static_cast<int>(j) - 4000);
        weights[j ^ 7] = taps[j];
    }
    size_t pos = 0;
    for (size_t n = 0; n < 1024; n += 4) {
        const size_t first = n % 8;
        if (first == 0) {
            Rotate(weights);
            pos = (pos + kTaps - 8) % kTaps;
        }
        for (auto& now : incoming) {
            seed = seed * 1664525U + 1013904223U;
            now = static_cast<int16_t>(static_cast<int>(seed >> 16) - 32768);
        }
        auto* group = phases + first * kTaps;
        StorePhases(newest, incoming, group + pos);
        for (size_t i = 0; i < 4; ++i) {
            std::move_backward(samples, samples + kTaps - 1, samples + kTaps);
            samples[0] = incoming[i];
            int64_t expected = 0;
            for (size_t j = 0; j < kTaps; ++j) expected += taps[j] * samples[j];
            RODAK_CHECK_EQ(Predict(weights, group + i * kTaps), Clamp(static_cast<int32_t>((expected + 8192) >> 14)));
        }
    }
}

RODAK_TEST("Dual mic computes independent gains for four residual pairs") {
    using namespace rodakos::dual_mic;
    Decimated signals{{-3, 17, 32767, -32768}, {}, {4, 2, -32768, 32767}};
    alignas(16) int16_t predicted[8]{-11, 10, 8, 5, 10000, -5000, -32768, 32767};
    alignas(16) int16_t residual[8], gains[8];
    Errors(signals, predicted, residual, gains, 2.5f);
    const int16_t expected[8]{15, -13, -6, 12, -32768, 32767, 32767, -32768};
    for (size_t i = 0; i < 8; ++i) {
        RODAK_CHECK_EQ(residual[i], expected[i]);
        RODAK_CHECK_EQ(gains[i], Clamp(static_cast<int32_t>(std::floor(2.5 * expected[i] + .5))));
    }
}

RODAK_TEST("Q12 and Q14 rounding retains products on both sides of a half step") {
    using namespace rodakos::dual_mic;
    Decimated signals{{2047, 2048, 2049, -2049}, {}, {-3145, -2048, -2047, 32767}};
    alignas(16) int16_t predicted[8]{}, residual[8], gains[8];
    for (int step : {1, 3, 16, 519, 4096, 17803}) {
        Errors(signals, predicted, residual, gains, static_cast<float>(step) / 4096.f);
        for (size_t i = 0; i < 8; ++i) {
            RODAK_CHECK_EQ(gains[i], Clamp((step * residual[i] + 2048) >> 12));
        }
    }
    alignas(16) int16_t weights[kTaps]{}, history[4 * kTaps]{};
    alignas(16) const int16_t unit[8]{1};
    for (size_t i = 0; i < kTaps; ++i) history[i] = static_cast<int16_t>(16352 + i);
    Adapt(weights, history, unit);
    for (size_t i = 0; i < kTaps; ++i) RODAK_CHECK_EQ(weights[i], i < 32 ? 0 : 1);
}
