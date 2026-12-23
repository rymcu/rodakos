#include "phone_os/wake_echo_onset.h"

#include "phone_os/wake_echo_transfer.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>

namespace rodakos {
namespace {
constexpr float kPi = 3.14159265358979323846f;
constexpr size_t kHopSamples = 128;
constexpr uint64_t kStrongWindow = 512ULL * 1100 * 1100;
constexpr uint64_t kSustainedWindow = 512ULL * 3800 * 3800;
constexpr float kOnset = 2.55f;
}  // namespace

WakeEchoOnset::WakeEchoOnset() {
    static_assert(std::size(wake_echo_transfer::kBands) == kBins);
    for (size_t i = 0; i < kWindow; ++i) {
        window_[i] = .5f - .5f * std::cos(2.f * kPi * static_cast<float>(i) / (kWindow - 1));
    }
    for (size_t i = 0; i < kBins; ++i) {
        const float angle = 2.f * kPi * static_cast<float>(i + 4) / kWindow;
        roots_[i] = {std::cos(angle), std::sin(angle)};
    }
    Reset();
}

void WakeEchoOnset::Reset() {
    std::memset(&h_, 0, sizeof(h_));
}

bool WakeEchoOnset::Observe(const int16_t* tdm, size_t frames, int gain_reduction_db) {
    if (!tdm || gain_reduction_db != 12) {
        if (h_.samples) Reset();
        return false;
    }
    bool near = false;
    for (size_t i = 0; i < frames; ++i, tdm += 4) {
        const int32_t ref = tdm[1];
        h_.reference[h_.hops % 4] += static_cast<uint64_t>(ref * ref);
        // Four box filters suppress the aliases when decimating 16 kHz to 4 kHz.
        // The maximum accumulated amplitude is 256 * 32768.
        Pair next{tdm[0], tdm[2]};
        const size_t slot = h_.samples % 4;
        for (size_t j = 0; j < 4; ++j) {
            Pair& old = h_.delay[j][slot];
            h_.sum[j].x += next.x - old.x;
            h_.sum[j].y += next.y - old.y;
            old = next;
            next = h_.sum[j];
        }
        if (slot == 3) h_.signal[(h_.samples / 4) % kWindow] = next;
        if (++h_.samples % kHopSamples == 0) {
            if (Analyze()) near = true;
        }
    }
    if (near) h_.recovery_samples = 1500 * 16;
    return near;
}

bool WakeEchoOnset::RecoverSpeech(const int16_t* mr, uint64_t reference_energy,
                                   size_t count, int16_t* filtered) {
    if (!mr || !filtered || count != 512) return false;
    // Preserve the initial echo tail. Only restore the full-band microphone when
    // the physical reference confirms attenuation for two consecutive reads.
    const bool quiet = reference_energy < 1650ULL * 1650 * count;
    const bool recover = h_.recovery_samples && h_.quiet && quiet;
    h_.recovery_samples -= std::min(count, h_.recovery_samples);
    h_.quiet = quiet;
    // The first 13 delayed samples can still belong to the last loud read.
    // Keep those filtered and crossfade over 2 ms on either edge.
    constexpr int kBlend = 32;
    const bool transition = recover && h_.blend == 0;
    for (size_t i = 0; i < count; ++i) {
        auto& tap = h_.delayed[h_.position];
        if (recover && (!transition || i >= std::size(h_.delayed) - count)) {
            h_.blend = std::min(kBlend, h_.blend + 1);
        } else {
            h_.blend = std::max(0, h_.blend - 1);
        }
        if (h_.blend) {
            const int voice = std::clamp(3 * static_cast<int>(tap), -25000, 25000);
            filtered[i] = static_cast<int16_t>((voice * h_.blend + filtered[i] * (kBlend - h_.blend)) / kBlend);
        }
        tap = mr[2 * i];
        h_.position = (h_.position + 1) % std::size(h_.delayed);
    }
    return recover;
}

float WakeEchoOnset::ResidualPower(size_t bin) const {
    // Goertzel on both microphones shares the same phase convention.
    const Complex w = roots_[bin];
    const float c = w.re * 2.f;
    Complex a{}, b{};
    for (const Complex& s : block_) {
        const Complex u{s.re + c * a.re - b.re, s.im + c * a.im - b.im};
        b = a;
        a = u;
    }
    const Complex x{a.re - w.re * b.re, w.im * b.re};
    const Complex y{a.im - w.re * b.im, w.im * b.im};
    const auto& transfer = wake_echo_transfer::kBands[bin];
    const float re = x.re - (transfer.re * y.re - transfer.im * y.im);
    const float im = x.im - (transfer.re * y.im + transfer.im * y.re);
    return (re * re + im * im) * transfer.inverse_power;
}

bool WakeEchoOnset::Analyze() {
    h_.window_energy += h_.reference[h_.hops % 4];
    auto& old = h_.rolling[h_.hops % kHops];
    h_.playback_energy += h_.window_energy;
    h_.playback_energy -= old;
    old = h_.window_energy;
    const bool loud = h_.window_energy > kStrongWindow &&
                      h_.playback_energy > kHops * kSustainedWindow;
    const size_t newest = h_.hops % 4;
    ++h_.hops;
    auto& next = h_.reference[h_.hops % 4];
    h_.window_energy -= next;
    next = 0;
    if (h_.playback_energy <= kHops * kSustainedWindow || h_.hops < kHops - 2) {
        std::fill_n(h_.band_power[newest], kBins, 0.f);
        return false;
    }
    for (size_t i = 0; i < kWindow; ++i) {
        const auto& p = h_.signal[(h_.samples / 4 + i) % kWindow];
        const float window = window_[i] * (1.f / 256.f);
        block_[i] = {static_cast<float>(p.x) * window, static_cast<float>(p.y) * window};
    }
    float power[kBins];
    float total = 0.f;
    for (size_t k = 0; k < kBins; ++k) {
        h_.band_power[newest][k] = ResidualPower(k);
        power[k] = .25f * (h_.band_power[0][k] + h_.band_power[1][k] +
                           h_.band_power[2][k] + h_.band_power[3][k]);
        total += power[k];
    }
    // An ADC gain step can leave a short, pitched ring. Keep estimating
    // the spectrum but inhibit only the attenuation request during settling.
    constexpr size_t kSettlingHops = 80;  // 640 ms after entering 18 dB
    if (!loud || h_.hops < kSettlingHops) return false;
    float peak = 0.f;
    // A simultaneous fundamental and second harmonic distinguish near voice
    // from a single loud bin. Neighbours allow pitch between FFT bins.
    for (size_t k = 5; k <= 11; ++k) {
        const size_t f = k - 4;
        const size_t s = 2 * k - 4;
        const float first = .75f * power[f] + .125f * (power[f - 1] + power[f + 1]);
        const float second = .52f * power[s] + .24f * (power[s - 1] + power[s + 1]);
        peak = std::max(peak, first * second);
    }
    // A broadband impulse raises every residual bin. A voiced harmonic pair
    // must stand out from that same frame, even at very high absolute power.
    const float mean = total / kBins;
    return peak > 4.f * mean * mean &&
           peak > kOnset * kOnset * std::pow(std::max(.4f, mean), 1.36f);
}

}  // namespace rodakos
