#include "test_framework.h"
#include "phone_os/voice_dual_mic_sidechannel.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <esp_heap_caps.h>

namespace {
using rodakos::VoiceDualMicSidechannel;
constexpr size_t kHop = 128;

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

RODAK_TEST("Dual mic waits for sustained off-axis speech and bounds renewal and cooldown") {
    Room room;
    room.Train();
    for (int i = 0; i < 5; ++i) RODAK_CHECK_FALSE(room.Step(1100));
    int onset = 5;
    while (onset < 20 && !room.Step(1100)) ++onset;
    RODAK_CHECK(onset < 20);
    int held = 1;
    while (held < 200 && room.Step(1100)) ++held;
    RODAK_CHECK(held > 56 && held <= 125);
    for (int i = 0; i < 80; ++i) RODAK_CHECK_FALSE(room.Step(1100));
    RODAK_CHECK_EQ(room.detector.stats().candidates, 1U);
}

RODAK_TEST("Dual mic clears stale evidence on playback, gain and volume changes") {
    Room room;
    for (int i = 0; i < 50; ++i) RODAK_CHECK_FALSE(room.Step(i < 40 ? 0 : 1300));
    room.Train();
    for (int i = 0; i < 4; ++i) RODAK_CHECK_FALSE(room.Step(1300));
    for (int i = 0; i < 16; ++i) RODAK_CHECK_FALSE(room.Step(1300, 100, true, true));
    for (int i = 0; i < 5; ++i) RODAK_CHECK_FALSE(room.Step(1300));
    RODAK_CHECK_FALSE(room.Step(1300, 100, false));
    for (int i = 0; i < 70; ++i) RODAK_CHECK_FALSE(room.Step(1300, 84));
    room.Train();
    for (int i = 0; i < 20; ++i) room.Step(1300, 85);
    RODAK_CHECK_EQ(room.detector.stats().candidates, 1U);
    RODAK_CHECK_FALSE(room.Step(1300, 86));
    for (int i = 0; i < 4; ++i) RODAK_CHECK_FALSE(room.Step(1300, 86));
    RODAK_CHECK_EQ(room.detector.stats().candidates, 1U);
    RODAK_CHECK_FALSE(room.Step(1300, 84));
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
    RODAK_CHECK_EQ(other.stats().hops, 250U);
    RODAK_CHECK_EQ(other.stats().candidates, 1U);
    RODAK_CHECK(other.stats().longest_run >= 6U);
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

RODAK_TEST("An unrenewed request lasts 400 ms and a playback reset needs a fresh baseline") {
    Room room;
    room.Train();
    int onset = 0;
    while (onset < 20 && !room.Step(1200)) ++onset;
    RODAK_CHECK(onset >= 5 && onset < 20);
    int held = 1;
    while (held < 100 && room.Step(0, 90, true, false, false)) ++held;
    // The decimator can keep the reference active into the first silent hop.
    RODAK_CHECK(held == 50 || held == 51);
    room.detector.ResetPlayback();
    for (int i = 0; i < 54; ++i) RODAK_CHECK_FALSE(room.Step(i < 40 ? 0 : 1200));
    RODAK_CHECK_EQ(room.detector.stats().candidates, 1U);
}
