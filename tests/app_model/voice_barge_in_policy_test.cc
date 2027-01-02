#include "test_framework.h"
#include "phone_os/voice_barge_in_policy.h"
#include "phone_os/voice_input_power_history.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace {
using rodakos::VoiceBargeInPolicy;
using rodakos::VoicePlaybackEpochPolicy;
using rodakos::VoiceVadEndPolicy;
// 60 ms frames: 400 ms grace plus 180 ms of silence arm the policy after ten quiet frames,
// and 360 ms of speech (six frames) confirms an interruption.
constexpr int kArmFrames = 10;
constexpr int kConfirmFrames = 6;
constexpr uint32_t kLoud = 65536;

bool Frames(VoiceBargeInPolicy& policy, uint32_t& time, bool speech,
            int count, uint32_t& onset, bool valid = true, uint32_t input_power = 0) {
    bool triggered = false;
    for (int i = 0; i < count; ++i) {
        time += 60;
        triggered = policy.Observe(time, 60, valid, speech, speech ? kLoud : 0,
                                   input_power, onset) || triggered;
    }
    return triggered;
}

void Arm(VoiceBargeInPolicy& policy, uint32_t& time, uint32_t& onset) {
    Frames(policy, time, false, kArmFrames, onset);
}
}

RODAK_TEST("barge in rejects measured residual echo even when VAD labels speech") {
    VoiceBargeInPolicy policy;
    uint32_t time = 1000, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    for (uint32_t rms : {0U, 0U, 0U, 77U, 104U, 75U, 21U, 20U, 107U, 153U, 153U, 153U, 16U}) {
        time += 60;
        RODAK_CHECK_FALSE(policy.Observe(time, 60, true, true, rms * rms, 0, onset));
    }
    Frames(policy, time, false, 3, onset);
    RODAK_CHECK(Frames(policy, time, true, kConfirmFrames, onset));
}

RODAK_TEST("delayed AFE echo uses the raw microphone peak and reverberation decay tail from the same playback burst") {
    rodakos::VoiceInputPowerHistory history;
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    // Measured max-volume frame: the 80 ms mic peak was 1532522; the older burst was 415736931.
    history.Record(415736931, 1000000);
    for (int i = 1; i <= 7; ++i) history.Record(1532522, 1000000 + i * 20000);
    RODAK_CHECK_EQ(history.Peak(1140000), uint32_t{415736931});
    RODAK_CHECK_FALSE(policy.Observe(time + 60, 60, true, true, 1932486,
                                     history.Peak(1140000), onset));
    RODAK_CHECK_EQ(policy.stats().echo_rejected_ms, uint32_t{60});

    // 200..260 ms (-3 dB) and 260..320 ms (-6 dB) reverberation decay tail keeps late Vol 100
    // room-reverb residuals (e.g., 24 dB pcm_power=18829 after a loud burst) rejected, then expires at 320 ms.
    RODAK_CHECK_EQ(history.Peak(1200000), uint32_t{415736931 >> 1});
    RODAK_CHECK_EQ(history.Peak(1270000), uint32_t{415736931 >> 2});
    RODAK_CHECK_FALSE(policy.Observe(time + 120, 60, true, true, 18829,
                                     history.Peak(1270000, true), onset, true));
    RODAK_CHECK_EQ(policy.stats().echo_rejected_ms, uint32_t{120});
    RODAK_CHECK_EQ(history.Peak(1320000), uint32_t{1532522});
    RODAK_CHECK_EQ(history.Peak(1360000), uint32_t{1532522 >> 1});
    RODAK_CHECK_EQ(history.Peak(1420000), uint32_t{1532522 >> 2});
    RODAK_CHECK_EQ(history.Peak(1460000), uint32_t{0});
}

RODAK_TEST("barge in ignores speech in the playback start grace window") {
    VoiceBargeInPolicy policy;
    uint32_t time = 1000, onset = 0;
    policy.StartPlayback(time);
    // Echo that starts with the reply: AEC has not adapted yet, so it is loud and labelled speech.
    RODAK_CHECK_FALSE(Frames(policy, time, true, 6, onset));
    // Silence inside the grace window does not count towards arming.
    time = 1000;
    policy.StartPlayback(time);
    Frames(policy, time, false, 3, onset);
    RODAK_CHECK_FALSE(Frames(policy, time, true, kConfirmFrames, onset));
    Frames(policy, time, false, 3, onset);
    RODAK_CHECK(Frames(policy, time, true, kConfirmFrames, onset));
}

RODAK_TEST("barge in needs sustained speech longer than an echo burst") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    // 300 ms of loud, speech-labelled residual (the old 180 ms confirmation fired here).
    RODAK_CHECK_FALSE(Frames(policy, time, true, 5, onset));
    Frames(policy, time, false, 3, onset);
    RODAK_CHECK(Frames(policy, time, true, kConfirmFrames, onset));
}

RODAK_TEST("barge in rejects output far below the microphone input as echo residual") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    // Loud speaker echo at the microphone, 18 dB removed by AEC: output is 1/64 of input.
    RODAK_CHECK_FALSE(Frames(policy, time, true, 10, onset, true, kLoud * 64));
    RODAK_CHECK_EQ(policy.stats().echo_rejected_ms, uint32_t{600});
    RODAK_CHECK_EQ(policy.stats().vad_speech_ms, uint32_t{600});
    // Near-end speech over the same echo keeps most of its level through AEC.
    RODAK_CHECK(Frames(policy, time, true, kConfirmFrames, onset, true, kLoud * 4));
    RODAK_CHECK_EQ(policy.stats().echo_rejected_ms, uint32_t{600});
}

RODAK_TEST("barge in needs 180 ms of energy evidence inside the recent VAD run") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    const uint32_t expected_onset = time;
    // Echo residual labelled speech: one passing frame every three, as measured on hardware.
    for (int i = 0; i < 4; ++i) {
        RODAK_CHECK_FALSE(Frames(policy, time, true, 2, onset, true, kLoud * 64));
        RODAK_CHECK_FALSE(Frames(policy, time, true, 1, onset, true, kLoud * 2));
    }
    // Near-end speech adds a passing frame; three now fall inside the last 360 ms.
    RODAK_CHECK_FALSE(Frames(policy, time, true, 1, onset, true, kLoud * 64));
    RODAK_CHECK(Frames(policy, time, true, 1, onset, true, kLoud * 2));
    (void)expected_onset;
    RODAK_CHECK_EQ(onset, time - 360);
}

RODAK_TEST("barge in evidence from an earlier VAD run does not carry over") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    RODAK_CHECK_FALSE(Frames(policy, time, true, 2, onset));
    Frames(policy, time, false, 3, onset);
    RODAK_CHECK_FALSE(Frames(policy, time, true, 5, onset, true, kLoud * 64));
    RODAK_CHECK_FALSE(Frames(policy, time, true, 1, onset));
}

RODAK_TEST("barge in quiet syllable gaps inside speech do not reset confirmation") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    const uint32_t expected_onset = time;
    RODAK_CHECK_FALSE(Frames(policy, time, true, 2, onset));
    for (int i = 0; i < 3; ++i) {
        time += 60;
        RODAK_CHECK_FALSE(policy.Observe(time, 60, true, true, 100 * 100, 0, onset));
    }
    RODAK_CHECK(Frames(policy, time, true, 1, onset));
    RODAK_CHECK_EQ(onset, expected_onset);
}

RODAK_TEST("barge in stats count quiet rejections and reset with playback") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    time += 60;
    RODAK_CHECK_FALSE(policy.Observe(time, 60, true, true, 100 * 100, 0, onset));
    RODAK_CHECK_EQ(policy.stats().vad_speech_ms, uint32_t{60});
    RODAK_CHECK_EQ(policy.stats().quiet_rejected_ms, uint32_t{60});
    RODAK_CHECK_EQ(policy.stats().echo_rejected_ms, uint32_t{0});
    policy.StopPlayback();
    RODAK_CHECK_EQ(policy.stats().vad_speech_ms, uint32_t{0});
    RODAK_CHECK_EQ(policy.stats().quiet_rejected_ms, uint32_t{0});
}

RODAK_TEST("barge in energy rejects speech-labelled frames just below the floor") {
    VoiceBargeInPolicy policy;
    uint32_t time = 1000, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    for (int i = 0; i < 12; ++i) {
        time += 60;
        RODAK_CHECK_FALSE(policy.Observe(time, 60, true, true, 255 * 255, 0, onset));
    }
    Frames(policy, time, false, 3, onset);
    RODAK_CHECK(Frames(policy, time, true, kConfirmFrames, onset));
}

RODAK_TEST("barge in PCM energy excludes DC and handles full scale without overflow") {
    std::vector<int16_t> samples(960, 3000);
    RODAK_CHECK_EQ(VoiceBargeInPolicy::CalculatePcmPower(samples.data(), samples.size()), uint32_t{0});
    for (size_t i = 0; i < samples.size(); ++i) samples[i] += i % 2 ? 128 : -128;
    RODAK_CHECK_EQ(VoiceBargeInPolicy::CalculatePcmPower(samples.data(), samples.size()), uint32_t{16384});
    for (size_t i = 0; i < samples.size(); ++i) samples[i] = i % 2 ? 32767 : -32768;
    RODAK_CHECK(VoiceBargeInPolicy::CalculatePcmPower(samples.data(), samples.size()) > 1000000000U);
    RODAK_CHECK_EQ(VoiceBargeInPolicy::CalculatePcmPower(nullptr, 960), uint32_t{0});
}

namespace {
constexpr int16_t kFrameBias = 1234;

std::vector<int16_t> VoicedFrame(double hz, double fundamental, double harmonics, double phase = 0) {
    std::vector<int16_t> samples(960);
    for (size_t i = 0; i < samples.size(); ++i) {
        const double t = 6.283185307179586 * hz * i / 16000 + phase;
        samples[i] = static_cast<int16_t>(kFrameBias + fundamental * std::sin(t) +
            harmonics * (std::sin(2 * t) + .6 * std::sin(3 * t) + .4 * std::sin(5 * t)));
    }
    return samples;
}

uint32_t Evidence(const std::vector<int16_t>& samples, uint32_t input = 0) {
    const auto power = VoiceBargeInPolicy::CalculatePcmPower(samples.data(), samples.size());
    return VoiceBargeInPolicy::HeadroomEvidencePower(samples.data(), samples.size(), power, input);
}
}

RODAK_TEST("A narrow playback resonance cannot supply the third headroom speech frame") {
    for (double frequency : {1800., 1850., 1950.}) {
        auto samples = VoicedFrame(frequency, 600., 0.);
        const auto before = samples;
        const auto raw = VoiceBargeInPolicy::CalculatePcmPower(samples.data(), samples.size());
        const auto power = Evidence(samples, 2153683);
        RODAK_CHECK_EQ(samples, before);
        RODAK_CHECK(power < 16384U);
        RODAK_CHECK_EQ(Evidence(samples, 1499999), raw);
        RODAK_CHECK_EQ(Evidence(samples), raw);
        const auto near = VoicedFrame(frequency, 800., 0.);
        RODAK_CHECK_EQ(Evidence(near, 2000000), Evidence(near));

        VoiceBargeInPolicy policy;
        uint32_t time = 0, onset = 0;
        policy.StartPlayback(time);
        Arm(policy, time, onset);
        for (uint32_t pcm : {70566U, 84913U, power, 0U, 0U, 0U}) {
            RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, pcm, 2153683, onset, true));
        }
        const auto voice = VoicedFrame(185., 400., 270.);
        for (size_t i = 0; i < samples.size(); ++i) samples[i] += voice[i] - kFrameBias;
        RODAK_CHECK_EQ(Evidence(samples, 3000000),
                       VoiceBargeInPolicy::CalculatePcmPower(samples.data(), samples.size()));
    }
}

RODAK_TEST("Mixed playback ringing cannot complete a short 24 dB speech window") {
    // COM6 Vol 90 had a second peak near 470 Hz alongside the 1.9 kHz
    // resonance. The notch left about 30% of a 134,927-power frame.
    constexpr uint32_t input = 2326185;
    const auto mixture = [](double gain, double phase) {
        auto samples = VoicedFrame(1900., gain * 425., 0., phase);
        const auto low = VoicedFrame(450., gain * 300., 0.);
        for (size_t i = 0; i < samples.size(); ++i) samples[i] += low[i] - kFrameBias;
        return samples;
    };
    for (double phase : {0., .5, 1.5, 3.}) {
        const auto samples = mixture(1., phase);
        const auto raw = VoiceBargeInPolicy::CalculatePcmPower(samples.data(), samples.size());
        const auto power = Evidence(samples, input);
        RODAK_CHECK(raw > 130000U && raw < 140000U);
        RODAK_CHECK(power * 8U > raw && power * 3U < raw);
        RODAK_CHECK_EQ(Evidence(samples, raw * 16U), power);
        RODAK_CHECK_EQ(Evidence(samples, raw * 16U - 1U), raw);
        RODAK_CHECK_EQ(Evidence(samples, 1499999), raw);

        VoiceBargeInPolicy policy;
        uint32_t time = 0, onset = 0;
        policy.StartPlayback(time);
        Arm(policy, time, onset);
        for (uint32_t pcm : {0U, 0U, 0U, 106000U, 118000U, power}) {
            RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, pcm, input, onset, true));
        }
        RODAK_CHECK(policy.Observe(time += 60, 60, true, true, 350000, input, onset, true));

        const auto strong = mixture(1.5, phase);
        const auto strong_raw = VoiceBargeInPolicy::CalculatePcmPower(strong.data(), strong.size());
        RODAK_CHECK_EQ(Evidence(strong, strong_raw * 16U), strong_raw);
    }
}

RODAK_TEST("A single tone at the microphone cannot become a low-loss speech anchor") {
    // COM6 recorded narrow lines near 433 Hz and 583 Hz with very different
    // input levels. Both survived VAD through the entire confirmation window.
    for (const auto [hz, amplitude, input] : {
             std::array<uint32_t, 3>{433, 220, 100960}, {583, 463, 1303968}}) {
        VoiceBargeInPolicy policy;
        uint32_t time = 0, onset = 0;
        policy.StartPlayback(time);
        Arm(policy, time, onset);
        for (int i = 0; i < 8; ++i) {
            auto frame = VoicedFrame(hz, amplitude, 0., i * .7);
            const auto noise = VoicedFrame(1050., amplitude / 35., 0., i * .3);
            for (size_t j = 0; j < frame.size(); ++j) frame[j] += noise[j] - kFrameBias;
            const auto before = frame;
            const auto raw = VoiceBargeInPolicy::CalculatePcmPower(frame.data(), frame.size());
            const auto power = Evidence(frame, input);
            RODAK_CHECK(raw > 16384U);
            RODAK_CHECK(power < 3072U);
            RODAK_CHECK_EQ(frame, before);
            RODAK_CHECK_EQ(Evidence(frame), raw);
            RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, power, input, onset, true));
        }
        RODAK_CHECK_EQ(policy.stats().quiet_rejected_ms, 480U);
        // Two low-loss frames with independent harmonics can still use
        // the sparse confirmation path during the same sustained VAD run.
        for (int i = 1; i <= 2; ++i) {
            const auto voice = VoicedFrame(hz, amplitude, 365., i * .3);
            const auto raw = VoiceBargeInPolicy::CalculatePcmPower(voice.data(), voice.size());
            const auto power = Evidence(voice, input);
            RODAK_CHECK_EQ(power, raw);
            RODAK_CHECK(raw * 8U > input);
            RODAK_CHECK_EQ(policy.Observe(time += 60, 60, true, true, power, input, onset, true),
                           i == 2);
        }
    }
}

RODAK_TEST("A narrow tone can drift across a follow-up reply without anchoring a second abort") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    for (int i = 0; i < 10; ++i) {
        auto frame = VoicedFrame(483. - 5. * i, 400., 0., i * .45);
        const auto noise = VoicedFrame(1200., 20., 0.);
        for (size_t j = 0; j < frame.size(); ++j) frame[j] += noise[j] - kFrameBias;
        const auto raw = VoiceBargeInPolicy::CalculatePcmPower(frame.data(), frame.size());
        const auto power = Evidence(frame, 318846);
        RODAK_CHECK(power * 128U > raw && power * 64U < raw);
        RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, power, 318846, onset, true));
        const auto voiced = VoicedFrame(185., 400., 250., i * .3);
        for (size_t j = 0; j < frame.size(); ++j) frame[j] += voiced[j] - kFrameBias;
        RODAK_CHECK_EQ(Evidence(frame, 318846),
                       VoiceBargeInPolicy::CalculatePcmPower(frame.data(), frame.size()));
    }
    RODAK_CHECK_EQ(policy.stats().quiet_rejected_ms, 600U);
}

RODAK_TEST("Quiet playback tones with a lower pitch cannot form a sparse speech pair") {
    for (double hz : {270., 300., 320.}) {
        VoiceBargeInPolicy policy;
        uint32_t time = 0, onset = 0;
        policy.StartPlayback(time);
        Arm(policy, time, onset);
        for (int i = 0; i < 4; ++i) {
            RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 0, 52966, onset, true));
        }
        for (int i = 0; i < 2; ++i) {
            auto frame = VoicedFrame(hz, 200., 0., i * .8);
            const auto noise = VoicedFrame(1200., 12., 0., i * .3);
            for (size_t j = 0; j < frame.size(); ++j) frame[j] += noise[j] - kFrameBias;
            const auto raw = VoiceBargeInPolicy::CalculatePcmPower(frame.data(), frame.size());
            const auto power = Evidence(frame, 52966);
            RODAK_CHECK(power * 64U > raw && power * 32U < raw);
            RODAK_CHECK_EQ(Evidence(frame, 200000), power);
            RODAK_CHECK_EQ(Evidence(frame, 200001), raw);
            RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, power, 52966, onset, true));
        }
        for (int i = 0; i < 2; ++i) {
            const auto voice = VoicedFrame(hz, 200., 100., i * .8);
            const auto raw = VoiceBargeInPolicy::CalculatePcmPower(voice.data(), voice.size());
            const auto power = Evidence(voice, 52966);
            RODAK_CHECK_EQ(power, raw);
            RODAK_CHECK_EQ(policy.Observe(time += 60, 60, true, true, power, 52966, onset, true),
                           i == 1);
        }
    }
}

RODAK_TEST("The single-tone fit tolerates DC, clipping and frame length extremes") {
    for (size_t count : {320U, 960U, 16000U}) {
        std::vector<int16_t> samples(count);
        for (size_t i = 0; i < count; ++i) {
            samples[i] = static_cast<int16_t>(30000. + 2400. *
                std::sin(6.283185307179586 * 520. * i / 16000));
        }
        RODAK_CHECK(Evidence(samples, 1000000) < 3072U);
        for (size_t i = 0; i < count; ++i) samples[i] = i % 2 ? 32767 : -32768;
        RODAK_CHECK_EQ(Evidence(samples, 1000000), Evidence(samples));
        std::fill(samples.begin(), samples.end(), 32000);
        samples.front() = -32000;
        RODAK_CHECK_EQ(Evidence(samples, 1000000), Evidence(samples));
    }
}

RODAK_TEST("headroom rejects low rumble even when VAD stays positive throughout a playback pause") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    for (int i = 0; i < 8; ++i) {
        const auto samples = VoicedFrame(i % 2 ? 50 : 60, 210, 0, i * .4);
        const auto copy = samples;
        const auto raw = VoiceBargeInPolicy::CalculatePcmPower(samples.data(), samples.size());
        RODAK_CHECK(raw > 16000);
        const auto power = Evidence(samples);
        RODAK_CHECK(samples == copy);
        RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, power, 23000, onset, true));
    }
    RODAK_CHECK_EQ(policy.stats().quiet_rejected_ms, 480U);
}

RODAK_TEST("strong rumble can exceed the short AC floor without supplying speech detail") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    for (int i = 0; i < 8; ++i) {
        const auto samples = VoicedFrame(i % 2 ? 50 : 60, i % 2 ? 1120 : 800, 0, i * .45);
        const auto copy = samples;
        const auto raw = VoiceBargeInPolicy::CalculatePcmPower(samples.data(), samples.size());
        RODAK_CHECK(raw > 300000U);
        const auto power = Evidence(samples);
        RODAK_CHECK(samples == copy);
        RODAK_CHECK(power < 3072U);
        RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, power, raw, onset, true));
    }
    RODAK_CHECK_EQ(policy.stats().quiet_rejected_ms, 480U);
}

RODAK_TEST("Strong low-frequency vibration cannot establish speech over active playback") {
    constexpr uint32_t input = 3871144;
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    for (int n = 0; n < 10; ++n) {
        auto frame = VoicedFrame(67., 1314., 0., n * .53);
        const auto noise = VoicedFrame(750., 82., 0., n * .37);
        for (size_t i = 0; i < frame.size(); ++i) frame[i] += noise[i] - kFrameBias;
        const auto raw = VoiceBargeInPolicy::CalculatePcmPower(frame.data(), frame.size());
        const auto power = Evidence(frame, input);
        RODAK_CHECK(raw > 800000U);
        RODAK_CHECK(power < 16384U);
        RODAK_CHECK_EQ(Evidence(frame, 200000), raw);
        RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, power, input, onset, true));

        const auto voiced = VoicedFrame(67., 1314., 500., n * .53);
        RODAK_CHECK_EQ(Evidence(voiced, input),
                       VoiceBargeInPolicy::CalculatePcmPower(voiced.data(), voiced.size()));
        const auto speech = VoicedFrame(150., 450., 250.);
        for (size_t i = 0; i < frame.size(); ++i) frame[i] += speech[i] - kFrameBias;
        RODAK_CHECK_EQ(Evidence(frame, input),
                       VoiceBargeInPolicy::CalculatePcmPower(frame.data(), frame.size()));
    }
    RODAK_CHECK_EQ(policy.stats().quiet_rejected_ms, 600U);
}

RODAK_TEST("strong low fundamentals and independent harmonics retain full headroom evidence") {
    auto unchanged = [](const auto& samples) {
        const auto raw = VoiceBargeInPolicy::CalculatePcmPower(samples.data(), samples.size());
        RODAK_CHECK_EQ(Evidence(samples), raw);
    };
    for (int i = 0; i < 16; ++i) {
        unchanged(VoicedFrame(65, 700, 0, i * .4));
        auto samples = VoicedFrame(50, 1100, 0, i * .4);
        const auto voice = VoicedFrame(95, 100, 65, i * .35);
        for (size_t j = 0; j < samples.size(); ++j) samples[j] += voice[j] - kFrameBias;
        unchanged(samples);
    }
    std::vector<int16_t> full(16000);
    const auto period = VoicedFrame(50, 30000, 0);
    for (size_t i = 0; i < full.size(); ++i) full[i] = period[i % period.size()];
    unchanged(full);
    for (size_t i = 0; i < full.size(); ++i) full[i] = i % 2 ? 32767 : -32768;
    unchanged(full);
}

RODAK_TEST("low fundamentals with speech harmonics retain full evidence and confirmation time") {
    for (const double hz : {65., 75., 85., 100., 120.}) {
        VoiceBargeInPolicy policy;
        uint32_t time = 0, onset = 0;
        policy.StartPlayback(time);
        Arm(policy, time, onset);
        for (int i = 1; i <= 4; ++i) {
            const auto samples = VoicedFrame(hz, 225, 105, i * .5);
            const auto raw = VoiceBargeInPolicy::CalculatePcmPower(samples.data(), samples.size());
            const auto power = Evidence(samples);
            RODAK_CHECK_EQ(power, raw);
            const bool hit = policy.Observe(time += 60, 60, true, true, power, 48000, onset, true);
            RODAK_CHECK_EQ(hit, i == 4);
        }
        RODAK_CHECK_EQ(onset, 600U);
    }
}

RODAK_TEST("overlapping windows retain on-boundary changes and speech mixed with strong rumble") {
    auto samples = VoicedFrame(50, 1100, 0);
    for (size_t i = 0; i < samples.size(); ++i) samples[i] += (i / 8) % 2 ? 100 : -100;
    auto check = [&] {
        const auto raw = VoiceBargeInPolicy::CalculatePcmPower(samples.data(), samples.size());
        RODAK_CHECK_EQ(Evidence(samples), raw);
    };
    check();
    for (size_t i = 0; i < samples.size(); ++i) samples[i] = (i / 32) % 2 ? 210 : -210;
    check();
    for (size_t i = 0; i < samples.size(); ++i) samples[i] = i % 2 ? 32767 : -32768;
    check();
    samples.resize(319);
    check();
    RODAK_CHECK_EQ(VoiceBargeInPolicy::HeadroomEvidencePower(nullptr, 960, 0), 0U);
}

RODAK_TEST("playback epoch rejects interrupted start audio stop and accepts fresh response") {
    VoicePlaybackEpochPolicy policy;
    RODAK_CHECK(policy.AcceptStart(1));
    RODAK_CHECK(policy.AcceptAudioOrStop(1));
    policy.Interrupt();
    RODAK_CHECK_FALSE(policy.AcceptStart(1));
    RODAK_CHECK_FALSE(policy.AcceptAudioOrStop(1));
    RODAK_CHECK_FALSE(policy.AcceptStart(0));
    RODAK_CHECK_FALSE(policy.AcceptAudioOrStop(0));
    RODAK_CHECK_FALSE(policy.AcceptAudioOrStop(2));
    RODAK_CHECK(policy.AcceptStart(2));
    RODAK_CHECK(policy.AcceptAudioOrStop(2));
    RODAK_CHECK_FALSE(policy.AcceptStart(1));
    RODAK_CHECK_FALSE(policy.AcceptAudioOrStop(1));
}

RODAK_TEST("playback epoch rejects stop tagged with next cancellation epoch") {
    VoicePlaybackEpochPolicy policy;
    RODAK_CHECK(policy.AcceptStart(4));
    RODAK_CHECK_FALSE(policy.AcceptAudioOrStop(5));
    RODAK_CHECK_EQ(policy.current_epoch(), uint32_t{4});
    RODAK_CHECK(policy.AcceptAudioOrStop(4));
    policy.Interrupt();
    RODAK_CHECK(policy.AcceptStart(6));
    RODAK_CHECK_FALSE(policy.AcceptAudioOrStop(5));
    RODAK_CHECK(policy.AcceptAudioOrStop(6));
}

RODAK_TEST("playback epoch permits normal same epoch turns and legacy manual fallback") {
    VoicePlaybackEpochPolicy policy;
    RODAK_CHECK(policy.AcceptStart(0));
    policy.Interrupt();
    RODAK_CHECK(policy.AcceptStart(0));
    RODAK_CHECK(policy.AcceptAudioOrStop(0));
    RODAK_CHECK(policy.AcceptStart(7));
    RODAK_CHECK(policy.AcceptAudioOrStop(7));
    RODAK_CHECK(policy.AcceptStart(7));
    RODAK_CHECK_FALSE(policy.AcceptStart(0));
    policy.Reset();
    RODAK_CHECK_EQ(policy.current_epoch(), uint32_t{0});
    RODAK_CHECK(policy.AcceptStart(1));
}

RODAK_TEST("explicit interruption preserves previous vad end and blocks newly interrupted epoch") {
    VoicePlaybackEpochPolicy playback;
    VoiceVadEndPolicy vad_end;
    RODAK_CHECK(playback.AcceptStart(1));
    playback.Interrupt();
    vad_end.Start(1000);
    RODAK_CHECK(playback.AcceptStart(2));
    RODAK_CHECK(vad_end.pending());
    playback.Interrupt();
    RODAK_CHECK_FALSE(playback.AcceptStart(2));
    RODAK_CHECK_FALSE(playback.AcceptAudioOrStop(2));
    RODAK_CHECK(vad_end.pending());
    uint32_t time = 1000;
    for (int i = 0; i < 9; ++i) {
        time += 60;
        RODAK_CHECK_FALSE(vad_end.Observe(time, 60, true, false));
    }
    RODAK_CHECK(vad_end.Observe(time + 60, 60, true, false));
    RODAK_CHECK_FALSE(vad_end.pending());
    RODAK_CHECK(playback.AcceptStart(3));
    RODAK_CHECK(playback.AcceptAudioOrStop(3));
}

RODAK_TEST("barge in requires fresh silence then sustained speech and fires once") {
    VoiceBargeInPolicy policy;
    uint32_t time = 1000, onset = 0;
    policy.StartPlayback(time);
    RODAK_CHECK_FALSE(Frames(policy, time, true, 12, onset));
    RODAK_CHECK_FALSE(Frames(policy, time, false, 3, onset));
    const uint32_t expected_onset = time;
    RODAK_CHECK_FALSE(Frames(policy, time, true, kConfirmFrames - 1, onset));
    RODAK_CHECK(Frames(policy, time, true, 1, onset));
    RODAK_CHECK_EQ(onset, expected_onset);
    RODAK_CHECK_FALSE(Frames(policy, time, false, 6, onset));
    RODAK_CHECK_FALSE(Frames(policy, time, true, 8, onset));
}

RODAK_TEST("barge in ignores short noise and requires silence rearm") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    RODAK_CHECK_FALSE(Frames(policy, time, true, 5, onset));
    Frames(policy, time, false, 1, onset);
    RODAK_CHECK_FALSE(Frames(policy, time, true, 7, onset));
    Frames(policy, time, false, 3, onset);
    RODAK_CHECK(Frames(policy, time, true, kConfirmFrames, onset));
}

RODAK_TEST("barge in invalid vad or missing capture breaks confirmation") {
    for (bool gap : {false, true}) {
        VoiceBargeInPolicy policy;
        uint32_t time = 0, onset = 0;
        policy.StartPlayback(time);
        Arm(policy, time, onset);
        Frames(policy, time, true, 5, onset);
        if (gap) time += 120;
        RODAK_CHECK_FALSE(Frames(policy, time, true, 1, onset, gap));
        RODAK_CHECK_FALSE(Frames(policy, time, true, 5, onset));
        Frames(policy, time, false, 3, onset);
        RODAK_CHECK(Frames(policy, time, true, kConfirmFrames, onset));
    }
}

RODAK_TEST("barge in rejects queued frames before playback and resets for next playback") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(1000);
    Frames(policy, time, false, 3, onset);
    time = 1000;
    RODAK_CHECK_FALSE(Frames(policy, time, true, kConfirmFrames, onset));
    Arm(policy, time, onset);
    RODAK_CHECK(Frames(policy, time, true, kConfirmFrames, onset));
    policy.StopPlayback();
    Arm(policy, time, onset);
    RODAK_CHECK_FALSE(Frames(policy, time, true, kConfirmFrames, onset));
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    RODAK_CHECK(Frames(policy, time, true, kConfirmFrames, onset));
}

RODAK_TEST("barge in timestamp rollover preserves onset") {
    VoiceBargeInPolicy policy;
    uint32_t time = UINT32_MAX - 800, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    const uint32_t expected = time;
    RODAK_CHECK(Frames(policy, time, true, kConfirmFrames, onset));
    RODAK_CHECK_EQ(onset, expected);
}

RODAK_TEST("vad end waits for fresh sustained silence then fires once") {
    VoiceVadEndPolicy policy;
    policy.Start(1000);
    RODAK_CHECK_FALSE(policy.Observe(900, 60, true, false));
    RODAK_CHECK_FALSE(policy.Observe(1060, 60, true, true));
    uint32_t time = 1060;
    for (int i = 0; i < 9; ++i) {
        time += 60;
        RODAK_CHECK_FALSE(policy.Observe(time, 60, true, false));
    }
    time += 60;
    RODAK_CHECK(policy.Observe(time, 60, true, false));
    RODAK_CHECK_FALSE(policy.Observe(time + 60, 60, true, false));
    policy.Start(time + 60);
    RODAK_CHECK_FALSE(policy.Observe(time + 120, 60, true, false));
    policy.Reset();
    RODAK_CHECK_FALSE(policy.Observe(time + 180, 60, true, false));
}

RODAK_TEST("vad end survives a short pause inside the utterance") {
    VoiceVadEndPolicy policy;
    policy.Start(0);
    uint32_t time = 0;
    // A 300 ms pause between words (the old 180 ms rule ended the utterance here).
    for (int i = 0; i < 5; ++i) RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true));
    for (int i = 0; i < 9; ++i) RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false));
    RODAK_CHECK(policy.Observe(time += 60, 60, true, false));
}

RODAK_TEST("vad end invalid frame and capture gap reset silence evidence") {
    VoiceVadEndPolicy policy;
    policy.Start(0);
    uint32_t time = 0;
    for (int i = 0; i < 9; ++i) RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, false, false));
    for (int i = 0; i < 9; ++i) RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false));
    time += 180;
    for (int i = 0; i < 9; ++i) RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false));
    RODAK_CHECK(policy.Observe(time += 60, 60, true, false));
}

RODAK_TEST("barge in duplicate timestamps cannot accumulate evidence") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    Frames(policy, time, true, 5, onset);
    RODAK_CHECK_FALSE(policy.Observe(time, 60, true, true, kLoud, 0, onset));
    RODAK_CHECK_FALSE(Frames(policy, time, true, 5, onset));
    Frames(policy, time, false, 3, onset);
    RODAK_CHECK(Frames(policy, time, true, kConfirmFrames, onset));
}

RODAK_TEST("barge in reanchors onset past pure echo prefix when real speech follows") {
    VoiceBargeInPolicy policy;
    uint32_t time = 1000, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    // 600 ms of pure echo mislabelled as VAD speech.
    RODAK_CHECK_FALSE(Frames(policy, time, true, 10, onset, true, kLoud * 64));
    const uint32_t speech_start = time;
    RODAK_CHECK(Frames(policy, time, true, 3, onset, true, kLoud * 4));
    RODAK_CHECK_EQ(onset, speech_start);
}

RODAK_TEST("barge in confirms strong near-end speech over loud speaker echo") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    constexpr uint32_t kLoudSpeakerMic = 20000000;
    // Weak residual echo (150,000 < 262,144) is still rejected under loud playback.
    for (int i = 0; i < 6; ++i) {
        time += 60;
        RODAK_CHECK_FALSE(policy.Observe(time, 60, true, true, 150000, kLoudSpeakerMic, onset));
    }
    Frames(policy, time, false, 3, onset);
    // Strong post-AEC near-end speech (300,000 >= 262,144) confirms despite 20e6 echo on mic.
    for (int i = 0; i < 5; ++i) {
        time += 60;
        RODAK_CHECK_FALSE(policy.Observe(time, 60, true, true, 300000, kLoudSpeakerMic, onset));
    }
    time += 60;
    RODAK_CHECK(policy.Observe(time, 60, true, true, 300000, kLoudSpeakerMic, onset));
}

RODAK_TEST("playback epoch AcceptStop accepts epochless stop only before interruption") {
    VoicePlaybackEpochPolicy policy;
    RODAK_CHECK(policy.AcceptStart(3));
    RODAK_CHECK(policy.AcceptStop(0));
    RODAK_CHECK(policy.AcceptStop(3));
    RODAK_CHECK_FALSE(policy.AcceptStop(2));
    policy.Interrupt();
    RODAK_CHECK_FALSE(policy.AcceptStop(0));
    RODAK_CHECK_FALSE(policy.AcceptStop(3));
    RODAK_CHECK(policy.AcceptStart(4));
    RODAK_CHECK(policy.AcceptStop(0));
}

RODAK_TEST("barge in and vad end survive assembler clock pullback without losing evidence") {
    VoiceBargeInPolicy barge;
    uint32_t time = 1000, onset = 0;
    barge.StartPlayback(time);
    // 8 quiet frames reach 480 ms, then a 45 ms assembler pullback shrinks frame 9 delta to 15 ms.
    Frames(barge, time, false, 8, onset);
    time += 15;
    RODAK_CHECK_FALSE(barge.Observe(time, 60, true, false, 0, 0, onset));
    Frames(barge, time, false, 1, onset);
    RODAK_CHECK_FALSE(Frames(barge, time, true, 3, onset));
    time += 15;
    RODAK_CHECK_FALSE(barge.Observe(time, 60, true, true, kLoud, 0, onset));
    RODAK_CHECK(Frames(barge, time, true, 2, onset));

    VoiceVadEndPolicy vad_end;
    vad_end.Start(1000);
    uint32_t end_ts = 1000;
    for (int i = 0; i < 8; ++i) RODAK_CHECK_FALSE(vad_end.Observe(end_ts += 60, 60, true, false));
    RODAK_CHECK_FALSE(vad_end.Observe(end_ts += 15, 60, true, false));
    RODAK_CHECK(vad_end.Observe(end_ts += 60, 60, true, false));
}

RODAK_TEST("barge in onset advances to earliest passing frame inside confirmation window") {
    VoiceBargeInPolicy policy;
    uint32_t time = 1000, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    // Frame 1 passes, frames 2..5 fail, frames 6, 8, 10 pass -> confirms at frame 10 with onset at frame 6 start.
    RODAK_CHECK_FALSE(Frames(policy, time, true, 1, onset, true, kLoud * 2));
    RODAK_CHECK_FALSE(Frames(policy, time, true, 4, onset, true, kLoud * 64));
    const uint32_t frame6_start = time;
    RODAK_CHECK_FALSE(Frames(policy, time, true, 1, onset, true, kLoud * 2));
    RODAK_CHECK_FALSE(Frames(policy, time, true, 1, onset, true, kLoud * 64));
    RODAK_CHECK_FALSE(Frames(policy, time, true, 1, onset, true, kLoud * 2));
    RODAK_CHECK_FALSE(Frames(policy, time, true, 1, onset, true, kLoud * 64));
    RODAK_CHECK(Frames(policy, time, true, 1, onset, true, kLoud * 2));
    RODAK_CHECK_EQ(onset, frame6_start);
}

namespace {
struct HeadroomRun {
    bool fired = false;
    rodakos::VoiceBargeInPolicy::Stats stats;
};

// Arms a fresh playback, then feeds six 60 ms speech frames at a fixed power.
HeadroomRun RunSpeech(uint32_t pcm_power, uint32_t input_power, bool adc_headroom) {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    HeadroomRun run;
    for (int i = 0; i < kConfirmFrames; ++i) {
        time += 60;
        run.fired = policy.Observe(time, 60, true, true, pcm_power, input_power, onset,
                                   adc_headroom) || run.fired;
    }
    run.stats = policy.stats();
    return run;
}
}

RODAK_TEST("barge in effective speech power scales every floor by -6 dB under ADC headroom") {
    static_assert(VoiceBargeInPolicy::EffectiveSpeechPower(
        VoiceBargeInPolicy::kMinimumSpeechPower, false) == 65536U);
    RODAK_CHECK_EQ(VoiceBargeInPolicy::EffectiveSpeechPower(
        VoiceBargeInPolicy::kMinimumSpeechPower, false), uint32_t{65536});
    RODAK_CHECK_EQ(VoiceBargeInPolicy::EffectiveSpeechPower(
        VoiceBargeInPolicy::kMinimumSpeechPower, true), uint32_t{16384});
    RODAK_CHECK_EQ(VoiceBargeInPolicy::EffectiveSpeechPower(
        VoiceBargeInPolicy::kMinimumListeningSpeechPower, false), uint32_t{16384});
    RODAK_CHECK_EQ(VoiceBargeInPolicy::EffectiveSpeechPower(
        VoiceBargeInPolicy::kMinimumListeningSpeechPower, true), uint32_t{4096});
    RODAK_CHECK_EQ(VoiceBargeInPolicy::EffectiveSpeechPower(
        VoiceBargeInPolicy::kStrongSpeechPower, false), uint32_t{262144});
    RODAK_CHECK_EQ(VoiceBargeInPolicy::EffectiveSpeechPower(
        VoiceBargeInPolicy::kStrongSpeechPower, true), uint32_t{65536});
}

RODAK_TEST("barge in accepts -6 dB speech under ADC headroom that the 30 dB floor rejects") {
    for (const uint32_t power : {20000U, 16384U}) {
        const auto attenuated = RunSpeech(power, 0, true);
        RODAK_CHECK(attenuated.fired);
        RODAK_CHECK_EQ(attenuated.stats.quiet_rejected_ms, uint32_t{0});
        const auto normal = RunSpeech(power, 0, false);
        RODAK_CHECK_FALSE(normal.fired);
        RODAK_CHECK_EQ(normal.stats.quiet_rejected_ms, uint32_t{360});
    }
    const auto below = RunSpeech(16383, 0, true);
    RODAK_CHECK_FALSE(below.fired);
    RODAK_CHECK_EQ(below.stats.quiet_rejected_ms, uint32_t{360});
    // The default argument keeps existing callers on the 30 dB floor.
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    time += 60;
    RODAK_CHECK_FALSE(policy.Observe(time, 60, true, true, 20000, 0, onset));
    RODAK_CHECK_EQ(policy.stats().quiet_rejected_ms, uint32_t{60});
}

RODAK_TEST("barge in ADC headroom limits strong echo at 64x and keeps the weak 32x ratio") {
    constexpr uint32_t kStrongHeadroom = 65536;
    constexpr uint32_t kEchoAtStrongRatio = kStrongHeadroom * 64;
    // Strong tier at 24 dB: 64x echo headroom applies from 65,536.
    const auto strong = RunSpeech(kStrongHeadroom, kEchoAtStrongRatio, true);
    RODAK_CHECK(strong.fired);
    RODAK_CHECK_EQ(strong.stats.echo_rejected_ms, uint32_t{0});
    // The same frame at 30 dB is below the strong tier and fails the 32x ratio.
    const auto normal = RunSpeech(kStrongHeadroom, kEchoAtStrongRatio, false);
    RODAK_CHECK_FALSE(normal.fired);
    RODAK_CHECK_EQ(normal.stats.echo_rejected_ms, uint32_t{360});
    // Just below the scaled strong tier, the 32x residual ratio still applies.
    const auto weak = RunSpeech(kStrongHeadroom - 1, (kStrongHeadroom - 1) * 64, true);
    RODAK_CHECK_FALSE(weak.fired);
    RODAK_CHECK_EQ(weak.stats.echo_rejected_ms, uint32_t{360});
    RODAK_CHECK(RunSpeech(kStrongHeadroom - 1, (kStrongHeadroom - 1) * 32, true).fired);
    const auto weak_echo = RunSpeech(kStrongHeadroom - 1, (kStrongHeadroom - 1) * 32 + 1, true);
    RODAK_CHECK_FALSE(weak_echo.fired);
    RODAK_CHECK_EQ(weak_echo.stats.echo_rejected_ms, uint32_t{360});
    // Pure echo just beyond the 64x ratio is still rejected exactly.
    const auto echo = RunSpeech(kStrongHeadroom, kEchoAtStrongRatio + 1, true);
    RODAK_CHECK_FALSE(echo.fired);
    RODAK_CHECK_EQ(echo.stats.echo_rejected_ms, uint32_t{360});
    RODAK_CHECK_EQ(echo.stats.quiet_rejected_ms, uint32_t{0});
    const auto quiet_echo = RunSpeech(20000, 20000U * 32 + 1, true);
    RODAK_CHECK_FALSE(quiet_echo.fired);
    RODAK_CHECK_EQ(quiet_echo.stats.echo_rejected_ms, uint32_t{360});
}

RODAK_TEST("input power history normalizes 30 dB and settled 24 dB reads without inflating unsettled DMA blocks") {
    rodakos::VoiceInputPowerHistory history;
    // Read 0 at 30 dB: raw power = 120,000 -> 30 dB peak = 120,000, 24 dB peak = 30,000.
    history.Record(120000, 1000000, false);
    // Read 1 during 64 ms RX DMA settle after 30->24 dB: still carries 30 dB DMA tail (110,000),
    // settled_24db=false prevents false 4x inflation to 440,000.
    history.Record(110000, 1020000, false);
    // Read 2 at settled 24 dB: raw power = 40,000 -> 30 dB equivalent = 160,000.
    history.Record(40000, 1080000, true);
    RODAK_CHECK_EQ(history.Peak(1100000, false), uint32_t{160000});
    RODAK_CHECK_EQ(history.Peak(1100000, true), uint32_t{40000});

    // After Read 2 ages out, a settled 24 dB read of 25,000 scales back up to 100,000 when
    // the AFE output returns to 30 dB.
    history.Record(25000, 1250000, true);
    RODAK_CHECK_EQ(history.Peak(1300000, true), uint32_t{25000});
    RODAK_CHECK_EQ(history.Peak(1300000, false), uint32_t{100000});
}

RODAK_TEST("barge in exempts gain transition frames without disarming and enforces 240 ms on loud residuals") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);

    // 1. Loud residual burst (input >= 4096^2, pcm <= input / 8): 3 passing frames (180 ms) inside
    //    360 ms VAD run are rejected; 4 passing frames (240 ms) confirm barge-in.
    constexpr uint32_t kLoudInput = 5000U * 5000U;
    constexpr uint32_t kResidualPassPcm = kLoudInput / 16;  // Passes 32x gate, but <= input / 8.
    for (int i = 0; i < 3; ++i) {
        time += 60;
        RODAK_CHECK_FALSE(policy.Observe(time, 60, true, true, kResidualPassPcm, kLoudInput, onset));
    }
    for (int i = 0; i < 3; ++i) {
        time += 60;
        RODAK_CHECK_FALSE(policy.Observe(time, 60, true, true, kLoudInput / 128, kLoudInput, onset));
    }
    // Now 3 old passing frames aged out as 3 new ones enter; 4 consecutive passing frames = 240 ms -> confirms.
    for (int i = 0; i < 3; ++i) {
        time += 60;
        RODAK_CHECK_FALSE(policy.Observe(time, 60, true, true, kResidualPassPcm, kLoudInput, onset));
    }
    time += 60;
    RODAK_CHECK(policy.Observe(time, 60, true, true, kResidualPassPcm, kLoudInput, onset));

    // 2. Gain transition exemption: transition frames cannot confirm barge-in on echo transients,
    //    yet keep armed_ intact so real speech continuing after settling confirms normally.
    policy.StartPlayback(2000);
    time = 2000;
    Arm(policy, time, onset);
    for (int i = 0; i < 6; ++i) {
        time += 60;
        RODAK_CHECK_FALSE(
            policy.Observe(time, 60, true, true, kLoud, kLoud * 2, onset, true, true));
    }
    RODAK_CHECK_EQ(policy.stats().transition_exempted_ms, uint32_t{360});
    // Settled 24 dB speech continues immediately without silence gap: confirms after 3 clear frames.
    for (int i = 0; i < 2; ++i) {
        time += 60;
        RODAK_CHECK_FALSE(
            policy.Observe(time, 60, true, true, 20000, 40000, onset, true, false));
    }
    time += 60;
    RODAK_CHECK(policy.Observe(time, 60, true, true, 20000, 40000, onset, true, false));

    // 3. Marginal 24 dB post-transition echo residual below strong speech tier (pcm=17,062,
    //    input=426,686, ratio=25x >= 16x) requires 300 ms (5 frames) at 24 dB instead of 180 ms.
    policy.StartPlayback(4000);
    time = 4000;
    Arm(policy, time, onset);
    for (int i = 0; i < 4; ++i) {
        time += 60;
        RODAK_CHECK_FALSE(
            policy.Observe(time, 60, true, true, 17062, 426686, onset, true, false));
    }
    for (int i = 0; i < 2; ++i) {
        time += 60;
        RODAK_CHECK_FALSE(
            policy.Observe(time, 60, true, true, 2500, 426686, onset, true, false));
    }
    for (int i = 0; i < 4; ++i) {
        time += 60;
        RODAK_CHECK_FALSE(
            policy.Observe(time, 60, true, true, 17062, 426686, onset, true, false));
    }
    time += 60;
    RODAK_CHECK(policy.Observe(time, 60, true, true, 17062, 426686, onset, true, false));

}

RODAK_TEST("barge in rejects deep 24 dB echo beyond 64x on either side of the old exemption") {
    for (const auto run : {RunSpeech(76398, 6847664, true), RunSpeech(542471, 37199656, true)}) {
        RODAK_CHECK_FALSE(run.fired);
        RODAK_CHECK_EQ(run.stats.echo_rejected_ms, uint32_t{360});
    }
    RODAK_CHECK(RunSpeech(542471, 37199656, false).fired);
}

namespace {
struct PowerFrame {
    uint32_t pcm;
    uint32_t input;
};

bool ConfirmWindow(const std::array<PowerFrame, kConfirmFrames>& frames, bool adc_headroom) {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    for (const auto& frame : frames) {
        if (policy.Observe(time += 60, 60, true, true, frame.pcm, frame.input, onset, adc_headroom)) {
            return true;
        }
    }
    return false;
}

bool ConfirmHeadroomWindow(const std::array<PowerFrame, kConfirmFrames>& frames) {
    return ConfirmWindow(frames, true);
}
}

RODAK_TEST("barge in rejects the Vol 90 counting tail at 24 dB") {
    // 5015a3a1: aligned 60 ms AFE powers and reconstructed MIC1 peaks, ending at the logged trigger.
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{
        {408965, 22995099}, {53083, 21107497}, {3825, 10553748},
        {13798, 5276874}, {223801, 4179120}, {254782, 4179120},
    }}));
}

RODAK_TEST("barge in requires a full window for high power deep echo at 24 dB") {
    constexpr PowerFrame low{522000, 33600000};
    constexpr PowerFrame high{567000, 33600000};
    constexpr PowerFrame gap{0, 33600000};
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{low, high, gap, high, low, high}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{high, high, gap, high, high, high}}));
}

RODAK_TEST("barge in separates sparse low ERLE echo from far field double talk at 24 dB") {
    constexpr PowerFrame gap{};
    for (const PowerFrame echo : {PowerFrame{600000, 3300000}, PowerFrame{1000000, 7700000}}) {
        RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{echo, gap, gap, echo, gap, echo}}));
    }
    constexpr PowerFrame far1{167000, 2321300};
    constexpr PowerFrame far2{179000, 2523900};
    RODAK_CHECK(ConfirmHeadroomWindow({{far1, gap, far2, gap, gap, far1}}));
}

RODAK_TEST("barge in keeps deep headroom peaks out of shorter mixed windows") {
    constexpr PowerFrame gap{};
    constexpr PowerFrame deep{300000, 14400000};
    constexpr PowerFrame loud{300000, 14399999};
    constexpr PowerFrame clear{167000, 2321300};
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{deep, gap, loud, loud, loud, loud}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{deep, loud, loud, loud, loud, loud}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{deep, gap, deep, gap, deep, clear}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{deep, gap, deep, clear, clear, clear}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{deep, deep, deep, deep, deep, deep}}));
}

RODAK_TEST("barge in unknown input cannot lower the 24 dB residual threshold") {
    constexpr PowerFrame gap{};
    constexpr PowerFrame residual{532886, 532886 * 32};
    constexpr PowerFrame unknown{532886, 0};
    constexpr PowerFrame clear{532886, 532886 * 2};
    constexpr std::array<PowerFrame, kConfirmFrames> mixed{{
        residual, residual, unknown, gap, gap, gap,
    }};
    RODAK_CHECK(ConfirmWindow(mixed, false));
    RODAK_CHECK(ConfirmHeadroomWindow({{residual, residual, clear, gap, gap, gap}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow(mixed));
}

RODAK_TEST("barge in sustained 24 dB speech with unknown input confirms at 360 ms") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    for (int i = 1; i <= kConfirmFrames; ++i) {
        RODAK_CHECK_EQ(policy.Observe(time += 60, 60, true, true, 532886, 0, onset, true),
                       i == kConfirmFrames);
    }
}

RODAK_TEST("barge in headroom loud input and low ERLE boundaries are inclusive") {
    constexpr PowerFrame gap{};
    constexpr PowerFrame echo{600000, 3000000};
    constexpr PowerFrame below{500000, 2999999};
    constexpr PowerFrame strong{600001, 3000000};
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{echo, gap, echo, gap, echo, echo}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{echo, gap, echo, echo, echo, echo}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{below, gap, below, gap, gap, below}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{strong, gap, strong, gap, gap, strong}}));
}

RODAK_TEST("barge in recovers sparse low attenuation speech in sustained 24 dB room traces") {
    // 90-room-01 and 100-room-03 have only two clear frames in the last 360 ms.
    RODAK_CHECK(ConfirmHeadroomWindow({{
        {1775, 1623122}, {1029, 1623122}, {1223, 1623122},
        {854, 811561}, {86985, 547548}, {110704, 1140882},
    }}));
    RODAK_CHECK(ConfirmHeadroomWindow({{
        {773, 54129}, {23871, 54129}, {6431, 54129},
        {3329, 36116}, {10806, 36116}, {19399, 36116},
    }}));
    // 100-room-05 has one low-attenuation frame. The count-90-08-A tail has none.
    RODAK_CHECK(ConfirmHeadroomWindow({{
        {5722, 2728338}, {202, 1364169}, {11203, 752877},
        {106741, 608606}, {30793, 1573785}, {76354, 1573785},
    }}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{
        {4754, 3655810}, {7854, 1827905}, {827, 1650528},
        {297, 1650528}, {109974, 1650528}, {84743, 1650528},
    }}));
}

RODAK_TEST("barge in sparse evidence needs two measured frames including the current frame") {
    constexpr PowerFrame gap{};
    constexpr PowerFrame clear{100000, 799999};
    constexpr PowerFrame moderate{80000, 80000 * 32 - 1};
    constexpr PowerFrame marginal{80000, 80000 * 32};
    constexpr PowerFrame boundary{100000, 800000};
    constexpr PowerFrame loud{800000, 3000000};
    constexpr PowerFrame unknown{100000, 0};
    RODAK_CHECK(ConfirmHeadroomWindow({{gap, gap, gap, gap, clear, clear}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{gap, gap, gap, gap, clear, moderate}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{gap, gap, gap, gap, boundary, moderate}}));
    RODAK_CHECK_FALSE(ConfirmWindow({{gap, gap, gap, gap, clear, clear}}, false));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{gap, gap, gap, clear, clear, gap}}));
    for (const auto other : {marginal, loud, unknown}) {
        RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{gap, gap, gap, gap, other, clear}}));
        RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{gap, gap, gap, gap, clear, other}}));
    }
}

RODAK_TEST("barge in sparse evidence cannot use a prefix, one long frame or a gain transition") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    auto restart = [&]() {
        policy.StartPlayback(time);
        Arm(policy, time, onset);
    };
    auto quiet = [&](int count) {
        for (int i = 0; i < count; ++i) {
            RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 0, 0, onset, true));
        }
    };
    auto clear = [&](uint32_t duration, bool vad, bool transition) {
        return policy.Observe(time += duration, duration, true, vad, 100000, 200000,
                              onset, true, transition);
    };

    restart();
    RODAK_CHECK_FALSE(clear(60, false, false));
    quiet(4);
    RODAK_CHECK_FALSE(clear(60, true, false));

    restart();
    quiet(4);
    RODAK_CHECK_FALSE(clear(120, true, false));

    restart();
    quiet(3);
    RODAK_CHECK_FALSE(clear(60, true, false));
    RODAK_CHECK_FALSE(clear(60, true, true));
    RODAK_CHECK_FALSE(clear(60, true, false));
}

RODAK_TEST("barge in sparse speech restarts its stable window on an unarmed normal gain frame") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 0, 0, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false, 0, 0, onset, true));
    for (int i = 0; i < 4; ++i) {
        RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 0, 0, onset, true));
    }
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 100000, 200000, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 0, 0, onset, false));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 100000, 200000, onset, true));
}

RODAK_TEST("barge in anchors a short headroom interruption after the deep echo prefix") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    for (int i = 0; i < 3; ++i) {
        RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 408965, 22995099, onset, true));
    }
    const uint32_t start = time;
    for (int i = 0; i < 3; ++i) {
        RODAK_CHECK_EQ(policy.Observe(time += 60, 60, true, true, 167000, 2321300, onset, true),
                       i == 2);
    }
    RODAK_CHECK_EQ(onset, start);
}

RODAK_TEST("barge in stays armed across brief 24 dB silence dips while clearing run evidence") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 26211, 51504, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 29906, 51504, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false, 192, 3413218, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false, 57885, 3413218, onset, true));
    const uint32_t utterance_start = time;
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 26211, 51504, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 29906, 51504, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 5558, 46913, onset, true));
    RODAK_CHECK(policy.Observe(time += 60, 60, true, true, 18253, 44338, onset, true));
    RODAK_CHECK_EQ(onset, utterance_start);
}

RODAK_TEST("barge in folds clear 24 dB pre-onset frames on VAD start and ignores echo pre-onset") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    const uint32_t pre_start = time;
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false, 108856, 292818, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false, 91025, 787400, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 15180, 1052268, onset, true));
    RODAK_CHECK(policy.Observe(time += 60, 60, true, true, 211675, 2452129, onset, true));
    RODAK_CHECK_EQ(onset, pre_start);

    policy.StartPlayback(2000);
    time = 2000;
    Arm(policy, time, onset);
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false, 493018, 10195611, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 234083, 10195611, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 35880, 8739502, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 20370, 4369751, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 4180, 2184875, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 24334, 214946, onset, true));

    policy.StartPlayback(4000);
    time = 4000;
    Arm(policy, time, onset);
    for (int i = 0; i < 6; ++i) {
        RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false, 108856, 292818, onset, true));
    }
}

RODAK_TEST("barge in rejects Vol 100 four-frame loud residual harmonic bursts at 24 dB") {
    constexpr PowerFrame gap{};
    constexpr PowerFrame h1{532886, 9041238};
    constexpr PowerFrame h2{578379, 6553037};
    constexpr PowerFrame h3{424561, 5345815};
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{h1, h2, gap, h3, h1, gap}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{h1, h2, h3, h1, gap, gap}}));
}

RODAK_TEST("barge in does not reuse the frames that complete initial arming") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Frames(policy, time, false, kArmFrames - 2, onset);
    for (int i = 0; i < 2; ++i) {
        RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false, 108856, 292818, onset, true));
    }
    const uint32_t speech_start = time;
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 108856, 292818, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 0, 0, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 108856, 292818, onset, true));
    RODAK_CHECK(policy.Observe(time += 60, 60, true, true, 108856, 292818, onset, true));
    RODAK_CHECK_EQ(onset, speech_start);
}

RODAK_TEST("barge in pre-onset cannot promote residual or unmeasured speech") {
    for (const uint32_t input : {9041238U, 0U}) {
        VoiceBargeInPolicy policy;
        uint32_t time = 0, onset = 0;
        policy.StartPlayback(time);
        Arm(policy, time, onset);
        for (int i = 0; i < 2; ++i) {
            RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false, 108856, 292818, onset, true));
        }
        RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 532886, input, onset, true));
        for (int i = 0; i < 5; ++i) {
            RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 0, 0, onset, true));
        }
    }
}

RODAK_TEST("barge in counts only VAD-positive residuals toward residual confirmation") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    for (int i = 0; i < 2; ++i) {
        RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false, 108856, 292818, onset, true));
    }
    const uint32_t speech_start = time;
    for (int i = 0; i < 5; ++i) {
        RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 532886, 9041238, onset, true));
    }
    RODAK_CHECK(policy.Observe(time += 60, 60, true, true, 532886, 9041238, onset, true));
    RODAK_CHECK_EQ(onset, speech_start);
}

RODAK_TEST("barge in delayed pre-onset credit preserves the full 20 ms frame history") {
    constexpr PowerFrame gap{};
    constexpr PowerFrame residual{532886, 9041238};
    constexpr PowerFrame clear{108856, 292818};
    // At 380 ms, frame 2 is still needed for 180 ms of evidence. Both prefixes have expired.
    constexpr std::array<PowerFrame, 19> speech{{
        gap, residual, clear, residual, residual, residual, residual,
        gap, gap, gap, gap, gap, gap, gap, gap, gap, residual, residual, residual,
    }};
    for (int prefix_frames : {0, 1, 2}) {
        VoiceBargeInPolicy policy;
        uint32_t time = 0, onset = 0;
        policy.StartPlayback(time);
        Arm(policy, time, onset);
        for (int i = 0; i < prefix_frames; ++i) {
            RODAK_CHECK_FALSE(policy.Observe(time += 20, 20, true, false, clear.pcm, clear.input,
                                             onset, true));
        }
        const uint32_t speech_start = time;
        for (size_t i = 0; i < speech.size(); ++i) {
            const auto& frame = speech[i];
            RODAK_CHECK_EQ(policy.Observe(time += 20, 20, true, true, frame.pcm, frame.input,
                                          onset, true), i + 1 == speech.size());
        }
        RODAK_CHECK_EQ(onset, speech_start + 20);
    }
}

RODAK_TEST("barge in caps pre-onset at 120 ms even with longer frames") {
    for (const uint32_t first : {60U, 120U}) {
        VoiceBargeInPolicy policy;
        uint32_t time = 0, onset = 0;
        policy.StartPlayback(time);
        Arm(policy, time, onset);
        RODAK_CHECK_FALSE(policy.Observe(time += first, first, true, false, 108856, 292818, onset, true));
        const uint32_t last_pre_start = time;
        RODAK_CHECK_FALSE(policy.Observe(time += 120, 120, true, false, 108856, 292818, onset, true));
        RODAK_CHECK_FALSE(policy.Observe(time += 120, 120, true, true, 0, 0, onset, true));
        RODAK_CHECK(policy.Observe(time += 60, 60, true, true, 108856, 292818, onset, true));
        RODAK_CHECK_EQ(onset, last_pre_start);
    }
}

RODAK_TEST("barge in drops unverified pre-onset at a new silence dip") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false, 108856, 292818, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 0, 0, onset, true));
    const uint32_t last_pre_start = time;
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false, 108856, 292818, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 108856, 292818, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 108856, 292818, onset, true));
    RODAK_CHECK(policy.Observe(time += 60, 60, true, true, 0, 0, onset, true));
    RODAK_CHECK_EQ(onset, last_pre_start);
}

RODAK_TEST("barge in waits for the clear second onset in the Vol 100 room trace") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    auto next = [&](bool vad, uint32_t pcm, uint32_t input) {
        return policy.Observe(time += 60, 60, true, vad, pcm, input, onset, true);
    };
    // room-100-09-A: the two strong preframes precede a single marginal pass.
    RODAK_CHECK_FALSE(next(false, 177136, 532896));
    RODAK_CHECK_FALSE(next(false, 206352, 532896));
    RODAK_CHECK_FALSE(next(true, 31608, 532896));
    RODAK_CHECK_FALSE(next(true, 520, 266448));
    RODAK_CHECK_FALSE(next(true, 115, 133224));
    RODAK_CHECK_FALSE(next(true, 76, 25869));
    RODAK_CHECK_FALSE(next(true, 57, 679));
    RODAK_CHECK_FALSE(next(false, 37, 348));
    RODAK_CHECK_FALSE(next(false, 29, 328));
    RODAK_CHECK_FALSE(next(false, 47, 32514));
    RODAK_CHECK_FALSE(next(false, 30, 95628));
    RODAK_CHECK_FALSE(next(false, 258, 95628));
    const uint32_t second_start = time;
    RODAK_CHECK_FALSE(next(false, 68652, 95628));
    RODAK_CHECK_FALSE(next(true, 62624, 288985));
    RODAK_CHECK_FALSE(next(true, 4294, 331667));
    RODAK_CHECK(next(true, 67035, 331667));
    RODAK_CHECK_EQ(onset, second_start);
}

RODAK_TEST("barge in cannot verify a pending prefix across a gain transition") {
    VoiceBargeInPolicy policy;
    uint32_t time = UINT32_MAX - 780, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    for (int i = 0; i < 2; ++i) {
        RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false, 108856, 292818, onset, true));
    }
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 0, 0, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 108856, 292818, onset, true, true));
    const uint32_t settled_start = time;
    for (int i = 0; i < 2; ++i) {
        RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 108856, 292818, onset, true));
    }
    RODAK_CHECK(policy.Observe(time += 60, 60, true, true, 108856, 292818, onset, true));
    RODAK_CHECK_EQ(onset, settled_start);
}

RODAK_TEST("barge in preserves measured clear status on 32x to 47x strong 24 dB speech below 2.6M") {
    constexpr PowerFrame strong37x{69688, 2557600};
    constexpr PowerFrame gap{};
    RODAK_CHECK(ConfirmHeadroomWindow({{strong37x, strong37x, strong37x, gap, gap, gap}}));
}

RODAK_TEST("Strongly attenuated frames near the Vol 90 input peak require residual evidence") {
    constexpr PowerFrame gap{};
    constexpr PowerFrame tail{83486, 2874215};
    constexpr PowerFrame below{80000, 2599999};
    constexpr PowerFrame at_limit{80000, 2600000};
    constexpr PowerFrame tail_90{147967, 2898229};
    constexpr PowerFrame boundary{167000, 167000 * 16};
    constexpr PowerFrame speech{167000, 167000 * 16 - 1};
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{gap, gap, gap, tail, tail, tail}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{gap, gap, gap, tail_90, tail_90, tail_90}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{gap, gap, gap, boundary, boundary, boundary}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{gap, gap, gap, at_limit, at_limit, at_limit}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{gap, gap, gap, below, below, below}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{gap, gap, gap, speech, speech, speech}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{gap, tail, tail, tail, tail, tail}}));
}

RODAK_TEST("barge in rejects Vol 100 single-moderate-clear residual and quiet tails at 24 dB") {
    constexpr PowerFrame moderate{80000, 1600000};       // 20x: Clarity::kNearCandidate.
    constexpr PowerFrame loud_res{532886, 9041238};      // 17x at >3M: loud_residual.
    constexpr PowerFrame weak_res{20342, 618715};        // 30.4x (<65,536): 100-count-04 tail.
    constexpr PowerFrame quiet_tail{511, 2103126};       // 100-count-17 quiet tail.
    constexpr PowerFrame gap{};

    // One 8x..32x frame cannot promote two loud_residual frames on a residual or quiet tail.
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow(
        {{gap, moderate, loud_res, gap, gap, weak_res}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow(
        {{moderate, loud_res, loud_res, quiet_tail, quiet_tail, quiet_tail}}));
    // Pure 300 ms loud_residual evidence must also confirm on a passing frame, not a quiet tail.
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow(
        {{loud_res, loud_res, loud_res, loud_res, loud_res, quiet_tail}}));

    // Culminating on a fresh measured-clear frame (room-90-03-A) or having >=120 ms clear passes.
    RODAK_CHECK(ConfirmHeadroomWindow(
        {{gap, gap, gap, {235617, 3637305}, {73799, 2797924}, {76214, 2412895}}}));
    RODAK_CHECK(ConfirmHeadroomWindow(
        {{moderate, moderate, loud_res, quiet_tail, quiet_tail, quiet_tail}}));
}

RODAK_TEST("A quiet pair on the Vol 90 playback tail cannot trigger the sparse speech shortcut") {
    // COM6: VAD stayed positive as the microphone peak decayed below the normal speech floor.
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{
        {12, 674166}, {2, 427437}, {8, 125715},
        {2259, 20371}, {3360, 7978}, {4942, 7978},
    }}));
    constexpr PowerFrame gap{};
    constexpr PowerFrame soft{16383, 30000};
    constexpr PowerFrame regular{16384, 30000};
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{gap, gap, gap, gap, soft, soft}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{gap, gap, gap, gap, regular, soft}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{gap, gap, gap, gap, soft, regular}}));
}

RODAK_TEST("Two near-floor frames cannot use a weak power ratio as the only speech anchor") {
    // Use the Vol 100 decision frame and a controlled preceding frame
    // at the same microphone peak. Both passed the old 8x test.
    constexpr PowerFrame gap{};
    constexpr PowerFrame first{19110, 139195};
    constexpr PowerFrame last{22602, 139195};
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{gap, gap, gap, gap, first, last}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{gap, gap, gap, gap, last, first}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{gap, gap, gap, gap, {32767, 131068}, last}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{gap, gap, gap, gap, {32767, 131067}, last}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{gap, gap, gap, gap, {32768, 139195}, last}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{gap, gap, gap, first, last, first}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{gap, gap, gap, gap, {17247, 40477}, {3448, 40477}}}));
}

RODAK_TEST("An echo rejection cannot finish a short 24 dB interruption on the playback tail") {
    // Pair the COM6 decision frames with a controlled prefix to exercise
    // both short confirmation paths.
    constexpr PowerFrame echo{31083, 2241776};
    constexpr PowerFrame repeated_echo{36687, 2077795};
    constexpr PowerFrame masked{158, 2757436};
    constexpr PowerFrame quiet{700, 1000000};
    constexpr PowerFrame clear{100000, 2241776};
    constexpr PowerFrame residual{182000, 4000000};
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{clear, clear, clear, echo, quiet, quiet}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{clear, clear, clear, repeated_echo, quiet, quiet}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{quiet, clear, clear, residual, echo, quiet}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{clear, clear, clear, masked, quiet, quiet}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{echo, clear, residual, clear, residual, masked}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{clear, clear, clear, quiet, quiet, quiet}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{clear, clear, clear, echo, quiet, clear}}));
}

RODAK_TEST("Two clear syllable frames can confirm before the next Vol 90 playback burst") {
    // COM6: the 360 ms frame was already masked by the next number in the count.
    constexpr PowerFrame first{159212, 308464};
    constexpr PowerFrame second{63069, 308464};
    RODAK_CHECK(ConfirmHeadroomWindow({{
        {276, 8571}, {392, 308464}, {74, 308464}, first, second, {7178, 435198},
    }}));
    constexpr PowerFrame gap{};
    constexpr PowerFrame marginal{65536, 65536 * 4};
    constexpr PowerFrame weak{65535, 65535 * 2};
    RODAK_CHECK(ConfirmHeadroomWindow({{gap, gap, gap, second, first, gap}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{gap, gap, first, second, gap, gap}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{gap, gap, gap, marginal, second, gap}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{gap, gap, gap, weak, second, gap}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{gap, gap, first, gap, second, gap}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{gap, gap, gap, first, {5000, 8000}, gap}}));
}

RODAK_TEST("An isolated loud peak cannot complete a short mixed playback window at 24 dB") {
    // Match the COM6 Vol 90 decision frame and the 240/120/0 ms
    // passing/clear/low-loss totals. The preceding powers are synthetic.
    constexpr PowerFrame gap{};
    constexpr PowerFrame residual{1725459, 25571840};
    constexpr PowerFrame clear{5650661, 25571840};
    constexpr PowerFrame peak{16003263, 25571840};
    constexpr std::array<PowerFrame, kConfirmFrames> mixed{{
        gap, gap, residual, residual, clear, peak,
    }};
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow(mixed));
    RODAK_CHECK(ConfirmWindow(mixed, false));
    RODAK_CHECK(ConfirmHeadroomWindow({{gap, gap, residual, residual, peak, peak}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{gap, gap, residual, clear, clear, peak}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{gap, gap, residual, residual, {100000, 250000}, peak}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{residual, residual, residual, residual, residual, peak}}));
}

RODAK_TEST("A fading peak needs fresh speech even when its tail supplies the fifth frame") {
    constexpr PowerFrame peak{8388608, 16777216};
    constexpr PowerFrame residual{1000000, 16777216};
    for (const auto tail : {2097152U, 2097153U}) {
        VoiceBargeInPolicy policy;
        uint32_t time = 0, onset = 0;
        policy.StartPlayback(time);
        Arm(policy, time, onset);
        for (int i = 0; i < 2; ++i) {
            RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 0, 0, onset, true));
        }
        for (const auto frame : {residual, residual, residual, peak}) {
            RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, frame.pcm, frame.input,
                                             onset, true));
        }
        RODAK_CHECK_EQ(policy.Observe(time += 60, 60, true, true, tail, peak.input, onset, true),
                       tail > 2097152U);
        if (tail == 2097152U) {
            RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 0, 0, onset, true));
            RODAK_CHECK(policy.Observe(time += 60, 60, true, true, 100000, 250000, onset, true));
        }
    }
}

RODAK_TEST("The peak guard preserves the ordinary loud and attenuated speech boundaries") {
    constexpr PowerFrame gap{};
    constexpr PowerFrame residual{1000000, 16777216};
    for (const auto frame : {PowerFrame{8388608, 16777215}, PowerFrame{8388607, 16777216}}) {
        RODAK_CHECK(ConfirmHeadroomWindow({{gap, gap, gap, residual, residual, frame}}));
    }
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    for (int i = 0; i < 16; ++i) {
        RODAK_CHECK_FALSE(policy.Observe(time += 20, 20, true, true, i < 9 ? 0 : residual.pcm,
                                         residual.input, onset, true));
    }
    for (int i = 0; i < 2; ++i) {
        RODAK_CHECK_FALSE(policy.Observe(time += 20, 20, true, true, 8388608, 16777216, onset, true));
    }
    RODAK_CHECK(policy.Observe(time += 60, 60, true, true, 100000, 250000, onset, true));
}

RODAK_TEST("Confirmation reports only the current evidence window and resets between replies") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    for (int i = 0; i < 6; ++i) {
        RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 0, 0, onset, true));
    }
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 159212, 308464, onset, true));
    RODAK_CHECK_EQ(policy.stats().window_pass_ms, 0U);
    RODAK_CHECK(policy.Observe(time += 60, 60, true, true, 63069, 308464, onset, true));
    RODAK_CHECK_EQ(policy.stats().vad_speech_ms, 480U);
    RODAK_CHECK_EQ(policy.stats().window_pass_ms, 120U);
    RODAK_CHECK_EQ(policy.stats().window_clear_ms, 120U);
    RODAK_CHECK_EQ(policy.stats().window_low_loss_ms, 120U);
    policy.StartPlayback(time);
    RODAK_CHECK_EQ(policy.stats().window_pass_ms, 0U);
    RODAK_CHECK_EQ(policy.stats().window_clear_ms, 0U);
    RODAK_CHECK_EQ(policy.stats().window_low_loss_ms, 0U);
}

RODAK_TEST("A weak playback tail needs independent evidence before short confirmation") {
    // Use the Vol 100 decision frame after a controlled window with the
    // measured 240 ms of passes, 180 ms clear and no low-loss frames.
    constexpr PowerFrame residual{300000, 4500000};
    constexpr PowerFrame clear{94000, 1100000};
    constexpr PowerFrame quiet{9200, 100000};
    constexpr PowerFrame tail{3470, 21758};
    constexpr PowerFrame near{100000, 450000};
    constexpr PowerFrame gap{};
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{residual, clear, quiet, tail, gap, gap}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{residual, clear, quiet, {6143, 21758}, gap, gap}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{residual, clear, quiet, {6144, 21758}, gap, gap}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{residual, near, quiet, tail, gap, gap}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{residual, clear, quiet, tail, tail, gap}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{residual, clear, quiet, tail, gap, near}}));

    // The other observed tails were below the speech floor at the measured input level.
    for (const auto masked : {PowerFrame{1776, 113539}, PowerFrame{14745, 459566},
                              PowerFrame{11960, 1253002}}) {
        RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{clear, clear, clear, masked, gap, gap}}));
        RODAK_CHECK(ConfirmHeadroomWindow({{near, clear, clear, masked, gap, gap}}));
    }
}

RODAK_TEST("Quiet playback below both normal floors cannot confirm the short speech window") {
    // Vol 100 ended with this power pair after 240 ms clear and no
    // low-loss frame. Both powers are below the normal 24 dB floor.
    constexpr PowerFrame soft{8100, 12000};
    constexpr PowerFrame tail{6151, 9516};
    constexpr PowerFrame gap{};
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{soft, soft, soft, tail, gap, gap}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{soft, soft, soft, {9000, 16383}, gap, gap}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{soft, soft, soft, {9000, 16384}, gap, gap}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{soft, soft, soft, {16384, 16383}, gap, gap}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{soft, {20000, 33000}, soft, tail, gap, gap}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{soft, soft, soft, tail, tail, gap}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{soft, soft, soft, tail, gap, {26000, 33000}}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{gap, gap, gap, soft, soft, tail}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{gap, gap, soft, soft, tail, gap}}));
}

RODAK_TEST("A soft fourth frame needs stronger evidence before early confirmation") {
    // Two Vol 90 tails ended on 7,148 and 13,996. Use a controlled
    // four-frame window with and without an earlier low-loss syllable.
    constexpr PowerFrame first{20575, 110000};
    constexpr PowerFrame peak{36594, 110000};
    constexpr PowerFrame third{21341, 110000};
    constexpr PowerFrame tail{13996, 71835};
    constexpr PowerFrame gap{};
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{first, peak, third, tail, gap, gap}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{first, third, first, {7148, 73925}, gap, gap}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{first, {65535, 110000}, third, tail, gap, gap}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{first, {65536, 110000}, third, tail, gap, gap}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{first, peak, third, {16384, 71835}, gap, gap}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{first, peak, third, {13996, 55984}, gap, gap}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{first, peak, third, {13996, 55983}, gap, gap}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{first, peak, third, tail, tail, gap}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{first, peak, third, tail, gap, first}}));
}

RODAK_TEST("The soft near-end syllable after a delayed VAD edge retains its original onset") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    const uint32_t first = time;
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false, 21264, 57793, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false, 31084, 57793, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 6133, 56730, onset, true));
    RODAK_CHECK(policy.Observe(time += 60, 60, true, true, 11230, 38083, onset, true));
    RODAK_CHECK_EQ(onset, first);
}

RODAK_TEST("Strong pre-onset power cannot promote a weak tail to early confirmation") {
    VoiceBargeInPolicy policy;
    uint32_t time = UINT32_MAX - 800, onset = 0;
    policy.StartPlayback(time);
    Arm(policy, time, onset);
    for (int i = 0; i < 2; ++i) {
        RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false, 99000, 110000, onset, true));
    }
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 20575, 110000, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 13996, 71835, onset, true));
    RODAK_CHECK(policy.Observe(time += 60, 60, true, true, 13996, 71835, onset, true));
    RODAK_CHECK_EQ(policy.stats().window_clear_ms, 300U);
}

RODAK_TEST("An active microphone with a silent AFE output cannot confirm a stale mixed window") {
    constexpr PowerFrame residual{300000, 4500000};
    constexpr PowerFrame clear{94000, 1100000};
    constexpr PowerFrame near{100000, 450000};
    constexpr PowerFrame suppressed{9, 593087};  // COM6 Vol 100, 180 ms passed and 120 ms clear.
    constexpr PowerFrame gap{};
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{residual, near, clear, suppressed, gap, gap}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{gap, gap, residual, near, clear, suppressed}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{residual, near, clear, suppressed, gap, near}}));
}

RODAK_TEST("A strong Vol 90 residual cannot finish the 240 ms clear-speech shortcut") {
    // Only the last power pair and the 240/180/0 ms window totals came
    // from COM6. Use synthetic predecessors with no low-loss anchor.
    constexpr PowerFrame clear{220000, 2640979};
    constexpr PowerFrame tail{137106, 2640979};
    constexpr PowerFrame gap{};
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{clear, clear, clear, tail, gap, gap}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{clear, clear, clear, tail, gap, clear}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{clear, clear, {100000, 400000}, tail, gap, gap}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{clear, clear, clear, tail, tail, gap}}));
}

RODAK_TEST("The 24 dB echo-tail band uses the same 16x ratio for classification and confirmation") {
    constexpr PowerFrame clear{220000, 2640979};
    constexpr PowerFrame gap{};
    for (const auto frame : {PowerFrame{162500, 2600000}, PowerFrame{170000, 2999999}}) {
        RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{gap, gap, gap, clear, clear, frame}}));
    }
    for (const auto frame : {PowerFrame{150000, 2599999}, PowerFrame{162501, 2600000},
                             PowerFrame{170000, 3000000}}) {
        RODAK_CHECK(ConfirmHeadroomWindow({{gap, gap, gap, clear, clear, frame}}));
    }
}

RODAK_TEST("Marginal residuals require sustained speech or an independent near-end frame") {
    constexpr PowerFrame quiet{688, 697916};
    constexpr PowerFrame clear{98000, 1798831};
    constexpr PowerFrame marginal{60150, 1798831};
    constexpr PowerFrame near{300000, 1798831};
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{quiet, quiet, quiet, clear, clear, marginal}}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{quiet, quiet, clear, clear, marginal, quiet}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{quiet, quiet, quiet, clear, near, marginal}}));
    RODAK_CHECK(ConfirmHeadroomWindow({{quiet, marginal, marginal, marginal, marginal, marginal}}));
    // The last weak syllable in the COM6 loudspeaker trace followed two
    // low-attenuation frames. A blanket veto on a weak tail loses this phrase.
    RODAK_CHECK(ConfirmHeadroomWindow({{
        {686, 1010645}, {165, 1010645}, {261582, 1010645},
        {341549, 1010645}, {36304, 1010645}, quiet,
    }}));
}

RODAK_TEST("barge in lowers 24 dB speech floor only on quiet-reference VAD-positive speech") {
    // 100-room-06: latched 24 dB during TTS pause (input=40,477 <= 200,000), second syllable 3,448.
    RODAK_CHECK(ConfirmHeadroomWindow({{
        {16841, 538000}, {2656, 51095}, {1751, 40477},
        {2486, 40477}, {17247, 40477}, {3448, 40477},
    }}));
    RODAK_CHECK(ConfirmHeadroomWindow({{
        {16841, 400000}, {2000, 200000}, {1500, 200000},
        {1200, 200000}, {17247, 200000}, {12501, 200000},
    }}));
    // >=16x attenuation, <3,072 PCM, or >200,000 input below 16,384 PCM remains rejected.
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{
        {16841, 538000}, {2656, 51095}, {1751, 40477},
        {2486, 40477}, {17247, 40477}, {3448, 3448 * 16},
    }}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{
        {16841, 538000}, {2656, 51095}, {1751, 40477},
        {2486, 40477}, {17247, 40477}, {3071, 40477},
    }}));
    RODAK_CHECK_FALSE(ConfirmHeadroomWindow({{
        {16841, 400000}, {2000, 200000}, {1500, 200000},
        {1200, 200000}, {17247, 200000}, {15000, 200001},
    }}));

    // VAD-negative sibilants below 16,384 during quiet reference must not seed pre_onset_.
    VoiceBargeInPolicy policy;
    uint32_t time = 2000, onset = 0;
    policy.StartPlayback(2000);
    Arm(policy, time, onset);
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false, 11023, 60591, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false, 14521, 47118, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 20000, 50000, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 0, 50000, onset, true));
}

RODAK_TEST("barge in does not arm 24 dB headroom across a gain transition without post-grace silence") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    // Grace period consumes early silence, then continuous echo VAD spans 30->24 dB transition.
    for (int i = 0; i < 6; ++i) {
        RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false, 0, 75000, onset, false));
    }
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 14000, 85000, onset, false, true));
    RODAK_CHECK_FALSE(
        policy.Observe(time += 60, 60, true, true, 94000, 17790000, onset, true, true));
    // Without 180 ms of post-grace silence, settled 24 dB frames remain unarmed (no self-interrupt).
    for (int i = 0; i < kConfirmFrames; ++i) {
        RODAK_CHECK_FALSE(
            policy.Observe(time += 60, 60, true, true, 157079, 456817, onset, true, false));
    }
}

RODAK_TEST("barge in requests early ducking only on armed measured-clear near-end speech") {
    VoiceBargeInPolicy policy;
    uint32_t time = 0, onset = 0;
    policy.StartPlayback(time);
    RODAK_CHECK_FALSE(policy.early_duck_requested());

    // Unarmed speech during playback grace never requests early ducking.
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 108856, 292818, onset, true));
    RODAK_CHECK_FALSE(policy.early_duck_requested());

    Arm(policy, time, onset);
    RODAK_CHECK_FALSE(policy.early_duck_requested());

    // Unmeasured speech (input_power == 0), loud residual, echo, and gain transitions stay false.
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 108856, 0, onset, true));
    RODAK_CHECK_FALSE(policy.early_duck_requested());
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false, 0, 50000, onset, true));
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 532886, 9041238, onset, true));
    RODAK_CHECK_FALSE(policy.early_duck_requested());
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false, 0, 50000, onset, true));
    RODAK_CHECK_FALSE(
        policy.Observe(time += 60, 60, true, true, 108856, 292818, onset, true, true));
    RODAK_CHECK_FALSE(policy.early_duck_requested());
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false, 0, 50000, onset, true));

    // A single armed 60 ms measured-clear frame requests early ducking without aborting yet.
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 108856, 292818, onset, true));
    RODAK_CHECK(policy.early_duck_requested());

    // A brief false start ending before confirmation releases early ducking with zero abort.
    RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, false, 0, 50000, onset, true));
    RODAK_CHECK_FALSE(policy.early_duck_requested());

    // Sustained clear speech holds early ducking across the confirmation window, then clears on fire.
    for (int i = 0; i < 3; ++i) {
        RODAK_CHECK_FALSE(policy.Observe(time += 60, 60, true, true, 108856, 292818, onset, true));
        RODAK_CHECK(policy.early_duck_requested());
    }
    RODAK_CHECK(policy.Observe(time += 60, 60, true, true, 108856, 292818, onset, true));
    RODAK_CHECK_FALSE(policy.early_duck_requested());
}
