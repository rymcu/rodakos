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
        const size_t index = 8 * ((k % 64) / 4) + 4 * (k / 64) + k % 4;
        RODAK_CHECK_EQ(table.window[index], expected);
        RODAK_CHECK_EQ(table.flat_window[k], expected);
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

RODAK_TEST("The packed sine window keeps the two half-overlaps in chronological order") {
    using namespace rodakos::dual_mic;
    alignas(16) int16_t previous[128]{}, block[256]{};
    constexpr double pi = 3.141592653589793;
    for (int hop = 0; hop < 4; ++hop) {
        auto sample = [](int step, int i) {
            return step < 0 ? 0 : ((step * 19237 + i * 1579) % 65536) - 32768;
        };
        for (int i = 0; i < 128; ++i) block[i + 128] = static_cast<int16_t>(sample(hop, i));
        Window(block, previous, kTables.window);
        for (int i = 0; i < 256; ++i) {
            const int x = sample(hop - 1 + i / 128, i % 128);
            const int w = static_cast<int>(32767. * std::sin(pi * (i / 2 + .5) / 128));
            RODAK_CHECK_EQ(block[i], (x * w) >> 15);
        }
    }
    alignas(16) int16_t raw[256]{}, strided[256]{};
    for (int i = 0; i < 256; ++i) raw[i] = static_cast<int16_t>(((i * 19237 + 1579) % 65536) - 32768);
    WindowStride(strided, raw, kTables.flat_window, 12);
    WindowStride(strided + 96, raw + 96, kTables.flat_window + 48, 20);
    for (int i = 0; i < 256; ++i) {
        const int w = static_cast<int>(32767. * std::sin(pi * (i / 2 + .5) / 128));
        RODAK_CHECK_EQ(strided[i], (raw[i] * w) >> 15);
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
    Paths paths{};
    for (auto& sample : paths.history) sample = -32768;
    alignas(16) int16_t predicted[8]{};
    paths.taps[0] = 16384;
    paths.Predict(predicted);
    for (size_t i = 0; i < 8; ++i) RODAK_CHECK_EQ(predicted[i], (i % 2 == 0 ? -32768 : 0));
    for (auto& coefficient : paths.taps) coefficient = -32768;
    paths.Predict(predicted);
    for (auto sample : predicted) RODAK_CHECK_EQ(sample, 32767);
    alignas(16) const int16_t gains[8]{32767, -32768, 32767, -32768, 32767, -32768, 32767, -32768};
    for (size_t j = 1; j < 2 * kTaps; j += 2) paths.taps[j] = 30000;
    paths.Adapt(gains);
    for (size_t j = 0; j < 2 * kTaps; ++j) {
        RODAK_CHECK_EQ(paths.taps[j], (j % 2 == 0 ? -32768 : 32767));
    }
}

RODAK_TEST("Mic prefilter uses the last four input pairs without changing the loopback") {
    using namespace rodakos::dual_mic;
    MicHistory history{};
    constexpr int16_t x[]{32767, 32767, 32767, -32768, -32768, 13, -21, 32767,
                          32767, -1, 0, 1, 3, 3, 3, 3, 3, 3, 3, 3};
    constexpr int16_t y[]{-32768, -32768, -32768, 32767, 32767, -12, 20, -32768,
                          -32768, 11, 1, 1, -5, -5, -5, -5, -5, -5, -5, -5};
    auto expected = [](const int16_t* signal, size_t n) {
        int sum = n >= 3 ? signal[n - 3] : 0;
        if (n >= 4) sum += signal[n - 4];
        const int mean = static_cast<int>(std::floor(.5 * sum));
        return std::clamp(signal[n] - mean, -32768, 32767);
    };
    for (size_t start = 0; start < std::size(x); start += 4) {
        Decimated samples{};
        for (size_t j = 0; j < 4; ++j) {
            samples.x[j] = x[start + j];
            samples.y[j] = y[start + j];
            samples.reference[j] = static_cast<int16_t>(1600 + start + j);
        }
        alignas(16) int16_t pairs[8];
        history.Filter(samples, pairs);
        for (size_t j = 0; j < 4; ++j) {
            RODAK_CHECK_EQ(pairs[2 * j], expected(x, start + j));
            RODAK_CHECK_EQ(pairs[2 * j + 1], expected(y, start + j));
            RODAK_CHECK_EQ(samples.reference[j], static_cast<int>(1600 + start + j));
        }
    }
}

RODAK_TEST("Quiet reference checks both polarities only in the current loopback group") {
    using rodakos::dual_mic::Decimator;
    Decimator input{};
    std::fill_n(input.buffer, 24 * 4, 1200);
    for (size_t i = 16; i < 24; ++i) input.buffer[4 * i + 1] = 0;
    RODAK_CHECK(Decimator::QuietReference(input.buffer));
    for (int value : {-1200, 1200}) {
        for (size_t i = 16; i < 24; ++i) {
            input.buffer[4 * i + 1] = static_cast<int16_t>(value);
            RODAK_CHECK_FALSE(Decimator::QuietReference(input.buffer));
            input.buffer[4 * i + 1] = 0;
        }
    }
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

RODAK_TEST("Paired predictions and updates match two independent sliding 64-tap filters") {
    using namespace rodakos::dual_mic;
    Paths paths{};
    int16_t taps[2][kTaps]{};
    int16_t samples[kTaps]{};
    uint32_t seed = 317;
    auto random = [&] {
        seed = seed * 1664525U + 1013904223U;
        return static_cast<int16_t>(static_cast<int>(seed >> 16) - 32768);
    };
    for (size_t n = 0; n < 1024; ++n) {
        if (n % 79 == 63) {
            paths.ClearHistory();
            std::fill_n(samples, kTaps, 0);
        }
        const bool hold = n % 11 == 0 || n % 13 == 3;
        alignas(16) int16_t input[4], gains[8], predicted[8];
        for (auto& value : input) value = random();
        for (auto& gain : gains) gain = hold ? 0 : random() / 128;
        paths.Append(input);
        paths.Predict(predicted);
        int64_t updates[2][kTaps]{};
        for (size_t i = 0; i < 4; ++i) {
            std::move_backward(samples, samples + kTaps - 1, samples + kTaps);
            samples[0] = input[i];
            for (size_t ch = 0; ch < 2; ++ch) {
                int64_t expected = 8192;
                for (size_t j = 0; j < kTaps; ++j) {
                    expected += taps[ch][j] * samples[j];
                    updates[ch][j] += gains[2 * i + ch] * samples[j];
                }
                RODAK_CHECK_EQ(predicted[2 * i + ch], Clamp(static_cast<int32_t>(expected >> 14)));
            }
        }
        if (hold) {
            paths.Rotate();
        } else {
            paths.Adapt(gains);
        }
        for (size_t ch = 0; ch < 2; ++ch) {
            for (size_t j = 0; j < kTaps; ++j) {
                int16_t delta = Clamp(static_cast<int32_t>((updates[ch][j] + 16384) >> 15));
                taps[ch][j] = Clamp(taps[ch][j] + delta);
            }
        }
    }
}

RODAK_TEST("Dual mic computes independent gains for four residual pairs") {
    using namespace rodakos::dual_mic;
    alignas(16) int16_t residual[8]{4, -3, 2, 17, -32768, 32767, 32767, -32768};
    alignas(16) int16_t sub_only[8]{4, -3, 2, 17, -32768, 32767, 32767, -32768};
    alignas(16) int16_t predicted[8]{-11, 10, 8, 5, 10000, -5000, -32768, 32767};
    alignas(16) int16_t gains[8];
    Errors(residual, predicted, gains, 2.5f);
    Subtract(sub_only, predicted);
    const int16_t expected[8]{15, -13, -6, 12, -32768, 32767, 32767, -32768};
    for (size_t i = 0; i < 8; ++i) {
        RODAK_CHECK_EQ(residual[i], expected[i]);
        RODAK_CHECK_EQ(sub_only[i], expected[i]);
        RODAK_CHECK_EQ(gains[i], Clamp(static_cast<int32_t>(std::floor(2.5 * expected[i] + .5))));
    }
}

RODAK_TEST("Q12 and Q14 rounding retains products on both sides of a half step") {
    using namespace rodakos::dual_mic;
    alignas(16) int16_t predicted[8]{}, gains[8];
    for (int step : {1, 3, 16, 519, 4096, 17803}) {
        alignas(16) int16_t residual[8]{-3145, 2047, -2048, 2048, -2047, 2049, 32767, -2049};
        Errors(residual, predicted, gains, static_cast<float>(step) / 4096.f);
        for (size_t i = 0; i < 8; ++i) {
            RODAK_CHECK_EQ(gains[i], Clamp((step * residual[i] + 2048) >> 12));
        }
    }
    Paths paths{};
    alignas(16) const int16_t unit[8]{1};
    for (size_t i = 0; i < kTaps; ++i) paths.history[8 * i] = static_cast<int16_t>(16352 + i);
    paths.Adapt(unit);
    for (size_t i = 0; i < kTaps; ++i) {
        const size_t k = 2 * ((i + 4) % kTaps);
        RODAK_CHECK_EQ(paths.taps[k], i < 32 ? 0 : 1);
        RODAK_CHECK_EQ(paths.taps[k + 1], 0);
    }
}
