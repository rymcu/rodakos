#include "test_framework.h"
#include "phone_os/voice_dual_mic_sidechannel.h"
#include "phone_os/voice_dual_mic_window.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <esp_heap_caps.h>

namespace {
using rodakos::VoiceDualMicSidechannel;
constexpr size_t kHop = 160;

struct Room {
    VoiceDualMicSidechannel detector;
    size_t clock = 0;

    Room() { RODAK_CHECK(detector.Start(true)); }

    template <size_t Frames = kHop>
    std::array<int16_t, Frames * 4> Samples(float outside, bool reference = true, bool knock = false) {
        std::array<int16_t, Frames * 4> block{};
        for (size_t n = 0; n < Frames; ++n, ++clock) {
            const double t = static_cast<double>(clock) * 6.283185307179586 / 16000;
            const double level = .65 + .3 * std::sin(3 * t);
            const double loopback = 5000 * level * (std::sin(375 * t) + .4 * std::sin(875 * t));
            // Products generated beyond the loopback have opposite polarity on the two mics.
            const double distortion = 800 * level * level *
                (std::cos(750 * t) + std::sin(1250 * t) + .6 * std::cos(1750 * t));
            const double voice = outside * (std::sin(500 * t) + std::sin(1000 * t) +
                                            std::cos(1500 * t) + std::sin(2000 * t));
            block[n * 4] = static_cast<int16_t>(-.24 * loopback - .8 * distortion + .85 * voice);
            block[n * 4 + 1] = reference ? static_cast<int16_t>(loopback) : 0;
            block[n * 4 + 2] = static_cast<int16_t>(.3 * loopback + distortion + voice);
            block[n * 4 + 3] = static_cast<int16_t>((n % 128) * 137);
        }
        if (knock) block[2] = block[0] = 30000;
        return block;
    }

    bool Step(float outside = 0, int volume = 100, bool active = true,
              bool transition = false, bool reference = true, bool knock = false) {
        const auto samples = Samples(outside, reference, knock);
        const auto before = samples;
        const bool held = detector.Process(samples.data(), kHop, volume, active, transition);
        RODAK_CHECK(before == samples);
        return held;
    }

    void Train() {
        for (int i = 0; i < 150; ++i) RODAK_CHECK_FALSE(Step());
    }
};
}  // namespace

RODAK_TEST("Dual mic rejects coherent nonlinear harmonics, isolated knocks and silent reference") {
    Room room;
    room.Train();
    for (int i = 0; i < 400; ++i) {
        RODAK_CHECK_FALSE(room.Step(0, 90, true, false, true, i % 67 == 1));
    }
    for (int i = 0; i < 60; ++i) RODAK_CHECK_FALSE(room.Step(1350, 100, true, false, false));
    RODAK_CHECK_EQ(room.detector.stats().candidates, 0U);
}

RODAK_TEST("A common low-frequency pulse cannot borrow the loudspeaker harmonics") {
    for (int hz : {50, 60, 120}) {
        Room room;
        room.Train();
        for (int hop = 0; hop < 126; ++hop) {
            auto block = room.Samples(0);
            for (size_t i = 0; i < kHop; ++i) {
                const auto n = hop * kHop + i;
                if (n >= 9600) break;
                const double phase = 6.283185307179586 * hz * n / 16000;
                const double edge = std::min({1., n / 256., (9600 - n) / 256.});
                // Include a distorted fundamental, a hard edge and a smooth burst.
                const double wave = hz == 60 ? std::cos(phase) :
                    edge * (hz == 50 ? std::tanh(3. * std::sin(phase)) : std::sin(phase));
                block[4 * i] += static_cast<int16_t>(.86 * 8192 * wave);
                block[4 * i + 2] += static_cast<int16_t>(8192 * wave);
            }
            RODAK_CHECK_FALSE(room.detector.Process(block.data(), kHop, 100, true, false));
        }
        RODAK_CHECK(room.detector.stats().reference_windows > 0);
    }
}

RODAK_TEST("A broadband strike with a decaying tail cannot sustain a duck request") {
    auto reject_strike = [](int delay_hops, int decay_ms) {
        Room room;
        room.Train();
        for (int i = 0; i < delay_hops; ++i) RODAK_CHECK_FALSE(room.Step());
        uint32_t seed = 123;
        for (int hop = 0; hop < 100; ++hop) {
            auto block = room.Samples(0);
            for (size_t i = 0; i < kHop; ++i) {
                const double n = static_cast<double>(hop * kHop + i);
                const double t = n * 6.283185307179586 / 16000;
                seed = seed * 1664525U + 1013904223U;
                const double noise = (static_cast<int>(seed >> 16) - 32768) / 32768.;
                const double ring = 4096 * std::exp(-n / (16. * decay_ms)) *
                    (.45 * noise + .33 * std::cos(1350 * t) + .22 * std::cos(500 * t));
                block[4 * i] += static_cast<int16_t>(.86 * ring);
                block[4 * i + 2] += static_cast<int16_t>(ring);
            }
            RODAK_CHECK_FALSE(room.detector.Process(block.data(), kHop, 100, true, false));
        }
        RODAK_CHECK(room.detector.stats().reference_windows > 0);
    };
    reject_strike(0, 18);
    reject_strike(12, 40);
}

RODAK_TEST("Saturated spatial counts still need margin above the measured loudspeaker echo") {
    using rodakos::dual_mic::SpatialWindow;
    using Result = SpatialWindow::Result;
    // COM6, volume 90, hop 99. Energy rose over five hops, so the
    // decay guard could not distinguish this window from speech.
    SpatialWindow window{15, 10, 5, 0, 18.29f, 100.f, 52.f, 96.f, 100.f};
    RODAK_CHECK(window.Evaluate() == Result::kRising);
    window.score = 24.f;
    RODAK_CHECK(window.Evaluate() == Result::kRising);
    window.score = 24.01f;
    RODAK_CHECK(window.Evaluate() == Result::kCandidate);

    // After a reference pause the first active window can be steady
    // throughout even though the score has not recovered to 24.
    window = {15, 10, 5, 1, 19.955f, 100.f, 98.62f, 99.85f, 99.6f};
    RODAK_CHECK(window.Evaluate() == Result::kCandidate);
    window.first = 75.f;
    RODAK_CHECK(window.Evaluate() == Result::kCandidate);
    window.first = 74.99f;
    RODAK_CHECK(window.Evaluate() == Result::kRising);
    window.score = 18.f;
    RODAK_CHECK(window.Evaluate() == Result::kNone);

    // A three-sample inter-microphone lag reduces in-phase energy, but
    // the last two hops stay level.
    window = {15, 10, 5, 1, 25.824f, 1687.68f, 902.49f, 664.84f, 668.f};
    RODAK_CHECK(window.Evaluate() == Result::kCandidate);
    window.previous = 710.f;
    RODAK_CHECK(window.Evaluate() == Result::kFading);
    window.score = 36.f;
    RODAK_CHECK(window.Evaluate() == Result::kCandidate);
    // The optimized build can see two broadband hops on the onset and
    // first confirm lateral speech two hops later, below a score of 19.
    window = {15, 10, 5, 0, 18.412f, 100.f, 100.f, 39.5f, 39.74f};
    RODAK_CHECK(window.Evaluate() == Result::kCandidate);
    window.first = 52.f;
    window.previous = 60.f;
    RODAK_CHECK(window.Evaluate() == Result::kFading);
}

RODAK_TEST("Sparse direction evidence needs a rising or sustained source") {
    using rodakos::dual_mic::SpatialWindow;
    using Result = SpatialWindow::Result;
    // Five-hop summaries from a tone over playback, two replay gain
    // variants and a real loudspeaker onset. Powers share a common scale.
    const SpatialWindow tone{1, 10, 3, 0, 58.408f, 99.547f, 93.05f, 67.49f, 70.191f};
    const SpatialWindow tail{2, 9, 3, 0, 62.147f, 24.091f, 24.091f, 12.21f, 5.035f};
    const SpatialWindow strike{3, 9, 5, 3, 56.108f, 607.25f, 13.89f, 607.25f, 437.461f};
    const SpatialWindow onset{1, 8, 3, 0, 56.798f, 244.116f, 4.43f, 244.116f, 100.476f};
    RODAK_CHECK(tone.Evaluate() == Result::kFading);
    RODAK_CHECK(tail.Evaluate() == Result::kFading);
    RODAK_CHECK(strike.Evaluate() == Result::kFading);
    RODAK_CHECK(onset.Evaluate() == Result::kCandidate);

    auto window = tone;
    window.last = .75f * window.peak;
    RODAK_CHECK(window.Evaluate() == Result::kCandidate);
    window.last -= .01f;
    RODAK_CHECK(window.Evaluate() == Result::kFading);
    window.peaks = 5;
    RODAK_CHECK(window.Evaluate() == Result::kCandidate);
    window.peaks = 3;
    window.score = 90.f;
    RODAK_CHECK(window.Evaluate() == Result::kCandidate);
    window.score = 89.99f;
    RODAK_CHECK(window.Evaluate() == Result::kFading);
    window.lateral = 4;
    RODAK_CHECK(window.Evaluate() == Result::kCandidate);
    window.score = 56.f;
    RODAK_CHECK(window.Evaluate() == Result::kNone);

    window = strike;
    window.first = window.peak * .25f;
    RODAK_CHECK(window.Evaluate() == Result::kCandidate);
    window = strike;
    window.previous = .9f * window.peak;
    RODAK_CHECK(window.Evaluate() == Result::kCandidate);
}

RODAK_TEST("Fading speaker intermodulation cannot trigger ducking with full spatial counts") {
    Room room;
    for (int i = 0; i < 60; ++i) RODAK_CHECK_FALSE(room.Step());
    for (int hop = 0; hop < 20; ++hop) {
        auto block = room.Samples(0);
        // Difference, second harmonic and sum products of the 375/875 Hz
        // playback can ring in phase after a change in enclosure response.
        for (size_t i = 0; i < kHop; ++i) {
            const double n = static_cast<double>(hop * kHop + i);
            const double t = 6.283185307179586 * n / 16000;
            const double ring = 4800. * std::exp(-n / (16. * 80.)) *
                (std::cos(500 * t) + .75 * std::sin(750 * t) +
                 .55 * std::sin(1250 * t) + .5 * std::cos(1750 * t));
            block[4 * i] += static_cast<int16_t>(.85 * ring);
            block[4 * i + 2] += static_cast<int16_t>(ring);
        }
        RODAK_CHECK_FALSE(room.detector.Process(block.data(), kHop, 100, true, false));
    }
    for (int i = 0; i < 70; ++i) RODAK_CHECK_FALSE(room.Step());
    RODAK_CHECK(room.detector.stats().longest_run >= 5);
    RODAK_CHECK(room.detector.stats().fading_windows > 0);
    RODAK_CHECK_EQ(room.detector.stats().candidates, 0U);
    RODAK_CHECK_EQ(room.detector.stats().first_candidate.hop, 0U);
    bool triggered = false;
    for (int i = 0; i < 25; ++i) triggered |= room.Step(1200);
    RODAK_CHECK(triggered);
    RODAK_CHECK_EQ(room.detector.stats().candidates, 1U);
    const auto first = room.detector.stats().first_candidate;
    RODAK_CHECK(first.hop >= 155U && first.hop <= 175U);
    RODAK_CHECK(first.lateral >= 1 && first.low >= 2 && first.peaks >= 3);
    RODAK_CHECK(first.score > 18.f && first.score <= 120.f);
    RODAK_CHECK(first.first_pct <= 100 && first.previous_pct <= 100);
    RODAK_CHECK(first.last_pct >= 20 && first.last_pct <= 100);
    room.detector.ResetPlayback();
    RODAK_CHECK_EQ(room.detector.stats().first_candidate.hop, first.hop);
}

RODAK_TEST("Reference windows require five usable hops after warmup and gain changes") {
    Room room;
    for (int i = 0; i < 100; ++i) RODAK_CHECK_FALSE(room.Step(0, 90, true, false, false));
    RODAK_CHECK_EQ(room.detector.stats().reference_windows, 0U);
    for (int i = 0; i < 80; ++i) RODAK_CHECK_FALSE(room.Step(0, 90, true, true));
    for (int i = 0; i < 4; ++i) RODAK_CHECK_FALSE(room.Step());
    RODAK_CHECK_EQ(room.detector.stats().reference_windows, 0U);
    RODAK_CHECK_FALSE(room.Step());
    RODAK_CHECK_EQ(room.detector.stats().reference_windows, 1U);
    RODAK_CHECK_FALSE(room.Step(0, 90, true, true));
    for (int i = 0; i < 4; ++i) RODAK_CHECK_FALSE(room.Step());
    RODAK_CHECK_EQ(room.detector.stats().reference_windows, 1U);
    room.detector.ResetPlayback();
    for (int i = 0; i < 47; ++i) RODAK_CHECK_FALSE(room.Step());
    RODAK_CHECK_EQ(room.detector.stats().reference_windows, 1U);
    RODAK_CHECK_FALSE(room.Step());
    RODAK_CHECK_EQ(room.detector.stats().reference_windows, 2U);
}

RODAK_TEST("A quiet playback start cannot train the spatial predictor") {
    Room room;
    for (int i = 0; i < 50; ++i) RODAK_CHECK_FALSE(room.Step(0, 90, true, false, false));
    // The first 19 active hops only train. The fifth usable hop ends at hop 24.
    for (int i = 0; i < 23; ++i) RODAK_CHECK_FALSE(room.Step());
    RODAK_CHECK_EQ(room.detector.stats().reference_windows, 0U);
    RODAK_CHECK_FALSE(room.Step());
    RODAK_CHECK_EQ(room.detector.stats().reference_windows, 1U);
}

RODAK_TEST("A missing read clears partial decimation groups and unfinished hops") {
    for (size_t prefix : {7U, 8U, 127U}) {
        Room room;
        const auto input = room.Samples(0);
        RODAK_CHECK_FALSE(room.detector.Process(input.data(), prefix, 90, true, false));
        RODAK_CHECK_FALSE(room.detector.Process(nullptr, 0, 90, true, false));
        RODAK_CHECK_FALSE(room.detector.Process(input.data(), kHop - 1, 90, true, false));
        RODAK_CHECK_EQ(room.detector.stats().hops, 0U);
        RODAK_CHECK_FALSE(room.detector.Process(input.data() + 4 * (kHop - 1), 1, 90, true, false));
        RODAK_CHECK_EQ(room.detector.stats().hops, 1U);
        room.detector.Stop();
        room.detector.ResetPlayback();
        RODAK_CHECK_EQ(room.detector.stats().hops, 0U);
    }
}

RODAK_TEST("Dual mic waits for sustained off-axis speech and bounds renewal and cooldown") {
    Room room;
    room.Train();
    for (int i = 0; i < 4; ++i) RODAK_CHECK_FALSE(room.Step(1100));
    int onset = 4;
    while (onset < 20 && !room.Step(1100)) ++onset;
    RODAK_CHECK(onset < 20);
    int held = 1;
    while (held < 200 && room.Step(1100)) ++held;
    RODAK_CHECK(held > 64 && held <= 121);
    for (int i = 0; i < 64; ++i) RODAK_CHECK_FALSE(room.Step(1100));
    RODAK_CHECK_EQ(room.detector.stats().candidates, 1U);
}

RODAK_TEST("Dual mic clears stale evidence on playback, gain and volume changes") {
    Room room;
    for (int i = 0; i < 40; ++i) RODAK_CHECK_FALSE(room.Step(i < 32 ? 0 : 1300));
    room.Train();
    for (int i = 0; i < 3; ++i) RODAK_CHECK_FALSE(room.Step(1300));
    for (int i = 0; i < 16; ++i) RODAK_CHECK_FALSE(room.Step(1300, 100, true, true));
    for (int i = 0; i < 4; ++i) RODAK_CHECK_FALSE(room.Step(1300));
    RODAK_CHECK_FALSE(room.Step(1300, 100, false));
    for (int i = 0; i < 60; ++i) RODAK_CHECK_FALSE(room.Step(1300, 59));
    room.Train();
    for (int i = 0; i < 20; ++i) room.Step(1300, 80);
    RODAK_CHECK_EQ(room.detector.stats().candidates, 1U);
    RODAK_CHECK(room.Step(1300, 85));
    RODAK_CHECK_FALSE(room.Step(1300, 86));
    for (int i = 0; i < 3; ++i) RODAK_CHECK_FALSE(room.Step(1300, 86));
    RODAK_CHECK_EQ(room.detector.stats().candidates, 1U);
    RODAK_CHECK_FALSE(room.Step(1300, 59));
}

RODAK_TEST("Two-slot capture and PSRAM exhaustion cannot enable the detector") {
    VoiceDualMicSidechannel detector;
    const int16_t two_slots[2]{1, 2};
    const auto allocations = rodakos_test::aligned_allocations;
    RODAK_CHECK_FALSE(detector.Start(false));
    RODAK_CHECK_EQ(rodakos_test::aligned_allocations, allocations);
    RODAK_CHECK_FALSE(detector.Process(two_slots, 1, 100, true, false));
    rodakos_test::fail_large_aligned_allocation = true;
    const bool active = detector.Start(true);
    rodakos_test::fail_large_aligned_allocation = false;
    RODAK_CHECK_FALSE(active);
    RODAK_CHECK_FALSE(detector.Process(two_slots, 1, 100, true, false));
    RODAK_CHECK(detector.Start(true));
    RODAK_CHECK_EQ(rodakos_test::aligned_allocations, allocations + 1);
    RODAK_CHECK_EQ(rodakos_test::aligned_caps, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    RODAK_CHECK(rodakos_test::aligned_bytes <= 7 * 1024);
    detector.Stop();
    RODAK_CHECK_FALSE(detector.Process(two_slots, 1, 100, true, false));
}

RODAK_TEST("Dual mic preserves hop boundaries across 320-frame reads and irregular fragments") {
    Room room;
    VoiceDualMicSidechannel other;
    RODAK_CHECK(other.Start(true));
    const auto allocations = rodakos_test::aligned_allocations;
    for (int i = 0; i < 100; ++i) {
        const auto read = room.Samples<320>(i >= 60 && i < 65 ? 1100 : 0);
        const bool held = room.detector.Process(read.data(), 320, 90, true, false);
        other.Process(read.data(), 11, 90, true, false);
        other.Process(read.data() + 44, 142, 90, true, false);
        const bool split = other.Process(read.data() + 153 * 4, 167, 90, true, false);
        RODAK_CHECK_EQ(held, split);
        RODAK_CHECK_EQ(room.detector.stats().evidence_hops, other.stats().evidence_hops);
    }
    RODAK_CHECK_EQ(rodakos_test::aligned_allocations, allocations);
    RODAK_CHECK_EQ(other.stats().hops, 200U);
    RODAK_CHECK_EQ(other.stats().candidates, 1U);
    RODAK_CHECK(other.stats().longest_run >= 5U);
}

RODAK_TEST("Dual mic rejects a sustained single note and DC on the reference") {
    Room room;
    room.Train();
    for (int i = 0; i < 100; ++i) {
        auto block = room.Samples(0);
        for (size_t j = 0; j < kHop; ++j) {
            const int16_t tone = static_cast<int16_t>(3500 * std::sin(6.283185307179586 * 8 * j / kHop));
            block[4 * j] += tone;
            block[4 * j + 2] += tone;
        }
        RODAK_CHECK_FALSE(room.detector.Process(block.data(), kHop, 100, true, false));
    }
    for (int i = 0; i < 50; ++i) {
        auto block = room.Samples(1200);
        for (size_t j = 0; j < kHop; ++j) block[4 * j + 1] = 3500;
        RODAK_CHECK_FALSE(room.detector.Process(block.data(), kHop, 100, true, false));
    }
}

RODAK_TEST("One narrow difference tone cannot trigger during a change in speaker distortion") {
    for (int amplitude : {1400, 1800}) {
        Room room;
        room.Train();
        for (int hop = 0; hop < 30; ++hop) {
            const size_t start = room.clock;
            auto block = room.Samples(0);
            // The 875 Hz and 375 Hz drive tones produce a 500 Hz difference
            // component. Its phase can agree at both mics even when the other
            // nonlinear products have opposite polarities.
            if (hop < 18) {
                for (size_t j = 0; j < kHop; ++j) {
                    const double t = 6.283185307179586 * (start + j) / 16000;
                    const double tone = amplitude * std::cos(500 * t);
                    block[4 * j] += static_cast<int16_t>(.85 * tone);
                    block[4 * j + 2] += static_cast<int16_t>(tone);
                }
            }
            RODAK_CHECK_FALSE(room.detector.Process(block.data(), kHop, 100, true, false));
        }
        RODAK_CHECK_EQ(room.detector.stats().candidates, 0U);
    }
}

RODAK_TEST("An unrenewed request lasts 640 ms and a playback reset needs a fresh baseline") {
    Room room;
    room.Train();
    int onset = 0;
    while (onset < 20 && !room.Step(1200)) ++onset;
    RODAK_CHECK(onset >= 4 && onset < 20);
    int held = 1;
    while (held < 100 && room.Step(0, 90, true, false, false)) ++held;
    // The decimator can keep the reference active into the first silent hop.
    RODAK_CHECK(held == 64 || held == 65);
    room.detector.ResetPlayback();
    for (int i = 0; i < 43; ++i) RODAK_CHECK_FALSE(room.Step(i < 30 ? 0 : 1200));
    RODAK_CHECK_EQ(room.detector.stats().candidates, 1U);
}

RODAK_TEST("Frontal and lateral external sources are detected across small and large lags") {
    for (int lag : {-3, -1, 0, 1, 3}) {
        Room room;
        room.Train();
        constexpr double omega = 6.283185307179586 * 500 / 16000;
        const auto voice = [](double phase) {
            return 1150. * (std::sin(phase) + std::sin(2 * phase) +
                            std::cos(3 * phase) + std::sin(4 * phase));
        };
        int first_request = -1;
        for (int hop = 0; hop < 30; ++hop) {
            auto samples = room.Samples(0);
            for (size_t j = 0; j < kHop; ++j) {
                const double n = static_cast<double>(hop * kHop + j);
                samples[4 * j] += static_cast<int16_t>(.87 * voice(omega * (n - lag)));
                samples[4 * j + 2] += static_cast<int16_t>(voice(omega * n));
            }
            if (room.detector.Process(samples.data(), kHop, 90, true, false) &&
                first_request < 0) first_request = hop;
        }
        RODAK_CHECK(first_request >= 4 && first_request < 20);
        RODAK_CHECK_EQ(room.detector.stats().candidates, 1U);
    }
}

RODAK_TEST("Reference pauses advance the hold and cooldown identically across split reads") {
    Room whole;
    Room split;
    whole.Train();
    split.Train();
    bool seen = false;
    for (int i = 0; i < 140; ++i) {
        auto samples = whole.Samples<320>(i < 10 || i >= 90 ? 1200 : 0);
        if (i >= 10 && i < 90) samples.fill(0);
        const bool actual = whole.detector.Process(samples.data(), 320, 90, true, false);
        split.detector.Process(samples.data(), 3, 90, true, false);
        split.detector.Process(samples.data() + 12, 90, 90, true, false);
        const bool fragmented = split.detector.Process(samples.data() + 4 * 93, 227, 90, true, false);
        RODAK_CHECK_EQ(actual, fragmented);
        RODAK_CHECK_EQ(whole.detector.stats().hops, split.detector.stats().hops);
        RODAK_CHECK_EQ(whole.detector.stats().candidates, split.detector.stats().candidates);
        if (i < 10) seen |= actual;
        if (i >= 46 && i < 90) RODAK_CHECK_FALSE(actual);
    }
    RODAK_CHECK(seen);
    RODAK_CHECK_EQ(whole.detector.stats().candidates, 2U);
}

RODAK_TEST("Gain changes immediately revoke an active request and start the release cooldown") {
    Room room;
    room.Train();
    for (int hop = 0; hop < 10; ++hop) room.Step(1300);
    RODAK_CHECK(room.Step(1300));
    RODAK_CHECK_FALSE(room.Step(1300, 90, true, true));
    for (int hop = 0; hop < 65; ++hop) RODAK_CHECK_FALSE(room.Step(1300));
    RODAK_CHECK_EQ(room.detector.stats().candidates, 1U);
}

RODAK_TEST("A read can start on any halfword and split a decimation group after seven frames") {
    for (size_t offset = 0; offset < 8; ++offset) {
        Room room;
        VoiceDualMicSidechannel split;
        RODAK_CHECK(split.Start(true));
        for (size_t i = 0; i < 128; ++i) {
            const auto samples = room.Samples<320>(i >= 80 ? 1400 : 0);
            alignas(16) std::array<int16_t, 320 * 4 + 7> storage{};
            int16_t* start = storage.data() + offset;
            std::copy(samples.begin(), samples.end(), start);
            const bool whole = room.detector.Process(samples.data(), 320, 100, true, false);
            split.Process(start, 7, 100, true, false);
            const bool fragmented = split.Process(start + 28, 313, 100, true, false);
            RODAK_CHECK_EQ(whole, fragmented);
            RODAK_CHECK(std::equal(samples.begin(), samples.end(), start));
        }
        RODAK_CHECK_EQ(split.stats().candidates, 1U);
        RODAK_CHECK_EQ(room.detector.stats().candidates, split.stats().candidates);
        RODAK_CHECK_EQ(room.detector.stats().evidence_hops, split.stats().evidence_hops);
    }
}

RODAK_TEST("QuietQuad preserves hop energy from an impulse at the start of an 80-sample hop") {
    VoiceDualMicSidechannel detector;
    RODAK_CHECK(detector.Start(true));
    std::array<int16_t, kHop * 4> block{};
    block[1] = 10000;
    for (int hop = 0; hop < 60; ++hop) {
        RODAK_CHECK_FALSE(detector.Process(block.data(), kHop, 100, true, false));
    }
    RODAK_CHECK_EQ(detector.stats().hops, 60U);
    RODAK_CHECK(detector.stats().reference_windows >= 13U);
}

RODAK_TEST("An impulse at the end of a hop survives the FIR delay into a quiet group") {
    for (size_t tail = 1; tail <= 7; ++tail) {
        VoiceDualMicSidechannel detector;
        RODAK_CHECK(detector.Start(true));
        std::array<int16_t, kHop * 4> block{};
        block[(kHop - tail) * 4 + 1] = -10000;
        for (int hop = 0; hop < 60; ++hop) {
            RODAK_CHECK_FALSE(detector.Process(block.data(), kHop, 100, true, false));
        }
        RODAK_CHECK_EQ(detector.stats().reference_windows, 13U);
    }
}

RODAK_TEST("Silent benchmark runs without leaking temporary PSRAM buffers") {
    VoiceDualMicSidechannel::BenchmarkResult result{};
    RODAK_CHECK(VoiceDualMicSidechannel::RunSilentBenchmark(result));
    RODAK_CHECK(result.state_bytes > 0U && result.state_bytes <= 5U * 1024U);
    RODAK_CHECK(result.warm_evidence_hops > 0U);
    RODAK_CHECK(result.cold_evidence_hops > 0U);
}
