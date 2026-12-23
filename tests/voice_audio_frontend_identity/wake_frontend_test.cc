#include "test_framework.h"
#include "wake_frontend_runtime.h"
#include "phone_os/voice_wake_frontend.h"
#include "phone_os/wake_echo_onset.h"

#include <esp_heap_caps.h>
#include <esp_timer.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace {
using rodakos::VoiceWakeFrontend;
namespace runtime = rodakos_test::wake_frontend;

// Interleaved TDM read: slot 2 microphone, slot 1 loopback, as on BigSmart.
std::vector<int16_t> Tdm(size_t frames, int16_t microphone, int16_t reference) {
    std::vector<int16_t> tdm(frames * 4, 0);
    for (size_t i = 0; i < frames; ++i) {
        tdm[i * 4 + 1] = reference;
        tdm[i * 4 + 2] = microphone;
    }
    return tdm;
}

std::vector<int16_t> Run(VoiceWakeFrontend& frontend, size_t frames, int16_t microphone,
                         int16_t reference) {
    const auto tdm = Tdm(frames, microphone, reference);
    std::vector<int16_t> output;
    frontend.Process(tdm.data() + 2, 4, tdm.data() + 1, 4, frames, output);
    return output;
}
}  // namespace

RODAK_TEST("Wake frontend cancels against the loopback slot, then applies 10 ms AGC") {
    runtime::Reset();
    VoiceWakeFrontend frontend;
    RODAK_CHECK(frontend.Start(true, true));
    RODAK_CHECK_EQ(runtime::AecFormat(), "MR");
    RODAK_CHECK(runtime::AgcGainDb() > 0);

    // 320 frames: one 256-sample AEC frame -> 256 samples -> one 160-sample AGC block. The
    // 300-LSB loopback is above the playback gate, so AEC runs.
    auto output = Run(frontend, 320, 1000, 300);
    RODAK_CHECK_EQ(output.size(), 160U);
    for (const auto sample : output) RODAK_CHECK_EQ(sample, (1000 - 300) * 2);
    RODAK_CHECK_EQ(runtime::AecFrames(), 1U);
    RODAK_CHECK_EQ(runtime::AgcBlocks(), 1U);

    // Carried-over samples are not lost: after 1024 more frames all 1344 frames have
    // passed AEC (5 frames = 1280) and every complete AGC block is emitted.
    output = Run(frontend, 1024, 1000, 300);
    RODAK_CHECK_EQ(runtime::AecFrames(), 5U);
    RODAK_CHECK_EQ(160U + output.size(), 1280U / 160U * 160U);
}

RODAK_TEST("Wake frontend without AEC passes the microphone, not the loopback, to AGC") {
    runtime::Reset();
    VoiceWakeFrontend frontend;
    RODAK_CHECK(frontend.Start(false, true));
    RODAK_CHECK_FALSE(frontend.aec_active());
    const auto output = Run(frontend, 320, 1000, 300);
    RODAK_CHECK_EQ(output.size(), 320U);
    for (const auto sample : output) RODAK_CHECK_EQ(sample, 2000);
}

RODAK_TEST("Wake frontend AEC-only output keeps the microphone timeline") {
    runtime::Reset();
    VoiceWakeFrontend frontend;
    RODAK_CHECK(frontend.Start(true, false));
    size_t total = 0;
    for (int i = 0; i < 10; ++i) total += Run(frontend, 320, 1000, 300).size();
    // 3200 input frames -> 12 full AEC frames (3072); the remainder waits for the next read.
    RODAK_CHECK_EQ(total, 3072U);
}

RODAK_TEST("Wake frontend runs AEC only while the loopback carries playback, plus a tail") {
    runtime::Reset();
    VoiceWakeFrontend frontend;
    RODAK_CHECK(frontend.Start(true, false));
    // Silent loopback: frames bypass AEC and keep the raw microphone.
    auto output = Run(frontend, 512, 1000, 0);
    RODAK_CHECK_EQ(runtime::AecFrames(), 0U);
    RODAK_CHECK_EQ(frontend.stats().bypassed_frames, 2U);
    RODAK_CHECK_EQ(frontend.stats().quiet_reference_samples, 512U);
    for (const auto sample : output) RODAK_CHECK_EQ(sample, 1000);
    // Playback starts: AEC runs.
    output = Run(frontend, 512, 1000, 300);
    RODAK_CHECK_EQ(runtime::AecFrames(), 2U);
    RODAK_CHECK_EQ(frontend.stats().quiet_reference_samples, 512U);
    for (const auto sample : output) RODAK_CHECK_EQ(sample, 700);
    // Playback stops: AEC keeps running for the 1 s echo tail, then bypasses again.
    Run(frontend, 16000 + 512, 1000, 0);
    // The final 128 samples wait for the next complete 256-sample AEC frame.
    RODAK_CHECK_EQ(frontend.stats().quiet_reference_samples, 512U + 64U * 256U);
    const size_t tail_frames = runtime::AecFrames();
    // 1 s of tail is 62.5 frames of 256 samples; the gate counts whole frames.
    RODAK_CHECK(tail_frames >= 2U + 62U && tail_frames <= 2U + 63U);
    output = Run(frontend, 2048, 1000, 0);
    RODAK_CHECK_EQ(runtime::AecFrames(), tail_frames);
    for (const auto sample : output) RODAK_CHECK_EQ(sample, 1000);
}

RODAK_TEST("Wake frontend failed AEC frames pass the raw microphone through") {
    runtime::Reset();
    VoiceWakeFrontend frontend;
    RODAK_CHECK(frontend.Start(true, false));
    runtime::SetAecFails(true);
    const auto output = Run(frontend, 256, 1000, 300);
    RODAK_CHECK_EQ(output.size(), 256U);
    for (const auto sample : output) RODAK_CHECK_EQ(sample, 1000);
    RODAK_CHECK_EQ(frontend.stats().failures, 1U);
}

RODAK_TEST("Wake frontend stages that cannot be created are skipped and released") {
    runtime::Reset();
    {
        VoiceWakeFrontend frontend;
        runtime::SetCreatable(false, true);
        RODAK_CHECK(frontend.Start(true, true));
        RODAK_CHECK_FALSE(frontend.aec_active());
        RODAK_CHECK(frontend.agc_active());
        runtime::SetCreatable(false, false);
        RODAK_CHECK_FALSE(frontend.Start(true, true));
        RODAK_CHECK_FALSE(frontend.IsActive());
        RODAK_CHECK_EQ(runtime::LiveAgc(), 0U);
        runtime::SetCreatable(true, true);
        RODAK_CHECK(frontend.Start(true, true));
        RODAK_CHECK_EQ(runtime::LiveAec(), 1U);
        RODAK_CHECK_EQ(runtime::LiveAgc(), 1U);
    }
    RODAK_CHECK_EQ(runtime::LiveAec(), 0U);
    RODAK_CHECK_EQ(runtime::LiveAgc(), 0U);
}

RODAK_TEST("Wake echo filter rejects delayed loopback, passes independent speech and resets its latency") {
    constexpr size_t count = 16000 * 2;
    constexpr size_t delay = rodakos::WakeEchoFilter::kDelay;
    std::vector<int16_t> mr(2 * count), second(4 * count), output(count), repeat(count);
    uint32_t seed = 73;
    for (size_t i = 0; i < count; ++i) {
        seed = seed * 1664525u + 1013904223u;
        mr[i * 2 + 1] = static_cast<int16_t>(static_cast<int>(seed >> 18) - 8192);
        if (i < 18) continue;
        const auto speech = i >= 16000 && i < 24000
            ? static_cast<int>(2700 * std::sin(i * .247) + 1750 * std::sin(i * .369)) : 0;
        mr[i * 2] = static_cast<int16_t>(mr[(i - 6) * 2 + 1] + speech);
        second[i * 4] = static_cast<int16_t>(-mr[(i - 17) * 2 + 1] + speech);
    }
    rodakos::WakeEchoFilter filter;
    RODAK_CHECK_FALSE(filter.Process(mr.data(), second.data(), 4, count, 1.f, output.data()));
    RODAK_CHECK(filter.Init());
    RODAK_CHECK_FALSE(filter.Process(mr.data(), second.data(), 4, count - 1, 1.f, output.data()));
    RODAK_CHECK(filter.Process(mr.data(), second.data(), 4, count, 1.f, output.data()));
    RODAK_CHECK(std::all_of(output.begin(), output.begin() + delay, [](int16_t x) { return !x; }));
    auto power = [&](size_t first, size_t last) {
        int64_t sum = 0;
        for (size_t i = first; i < last; ++i) {
            const int32_t value = output[i + delay];
            sum += value * value;
        }
        return sum / static_cast<int64_t>(last - first);
    };
    RODAK_CHECK(power(10000, 15000) < 500 * 500);
    RODAK_CHECK(power(16500, 22000) > 1000 * 1000);
    filter.Reset();
    for (size_t i = 0; i < count; i += 128) {
        RODAK_CHECK(filter.Process(mr.data() + 2 * i, second.data() + 4 * i, 4, 128, 1.f, repeat.data() + i));
    }
    RODAK_CHECK(output == repeat);
    filter.Stop();
    RODAK_CHECK_FALSE(filter.Process(mr.data(), second.data(), 4, count, 1.f, output.data()));
}

RODAK_TEST("Complementary unity reconstruction matches delayed raw input across even/odd impulses and block boundaries") {
    constexpr size_t kTotalDelay = rodakos::WakeEchoFilter::kTotalDelay;
    RODAK_CHECK_EQ(kTotalDelay, 525U);

    rodakos::WakeEchoFilter filter;
    RODAK_CHECK(filter.Init());
    filter.SetMode(rodakos::WakeEchoFilter::Mode::kUnityReconstruction);

    // 1. Even impulse at sample 0 and odd impulse at sample 1.
    for (size_t impulse_pos : {size_t{0}, size_t{1}, size_t{127}, size_t{128}}) {
        filter.Reset();
        constexpr size_t kLen = 1024;
        std::vector<int16_t> mr(2 * kLen, 0), other(4 * kLen, 0), out(kLen, -1);
        mr[impulse_pos * 2] = 16000;
        RODAK_CHECK(filter.Process(mr.data(), other.data(), 4, kLen, 1.f, out.data()));
        RODAK_CHECK(filter.last_unity_max_error() < 0.05f);
        for (size_t n = 0; n < kLen; ++n) {
            const int16_t expected = (n == impulse_pos + kTotalDelay) ? 16000 : 0;
            RODAK_CHECK_EQ(out[n], expected);
        }
    }

    // 2. Broadband random + swept high-frequency signal across irregular multi-hop chunks and 2x scale.
    filter.Reset();
    constexpr size_t kStreamLen = 4096;
    std::vector<int16_t> mr(2 * kStreamLen, 0), other(4 * kStreamLen, 0);
    std::vector<int16_t> out_whole(kStreamLen, 0), out_chunked(kStreamLen, 0);
    uint32_t seed = 0x12345678u;
    for (size_t i = 0; i < kStreamLen; ++i) {
        seed = seed * 1664525u + 1013904223u;
        const int noise = static_cast<int>(seed >> 20) - 2048;
        const int chirp = static_cast<int>(6000.0 * std::sin(0.0012 * static_cast<double>(i * i)));
        mr[i * 2] = static_cast<int16_t>(noise + chirp);
        mr[i * 2 + 1] = static_cast<int16_t>(-noise);
        other[i * 4] = static_cast<int16_t>(chirp / 2);
    }
    RODAK_CHECK(filter.Process(mr.data(), other.data(), 4, kStreamLen, 2.f, out_whole.data()));
    RODAK_CHECK(filter.last_unity_max_error() < 0.1f);

    filter.Reset();
    const size_t hops[] = {128, 256, 384, 512, 128, 640, 256, 1792};
    size_t cursor = 0;
    for (size_t step : hops) {
        RODAK_CHECK(filter.Process(mr.data() + 2 * cursor, other.data() + 4 * cursor, 4,
                                   step, 2.f, out_chunked.data() + cursor));
        cursor += step;
    }
    RODAK_CHECK_EQ(cursor, kStreamLen);
    RODAK_CHECK(out_whole == out_chunked);
    for (size_t n = 0; n < kStreamLen; ++n) {
        const int16_t expected = n >= kTotalDelay
            ? static_cast<int16_t>(static_cast<int>(mr[(n - kTotalDelay) * 2]) * 2)
            : 0;
        RODAK_CHECK_EQ(out_chunked[n], expected);
    }
}

RODAK_TEST("Complementary dual-band filter preserves 3.5 to 6.5 kHz aspirated speech for axial talkers and profiles 4 stages") {
    constexpr size_t kCount = 16000 * 2;
    constexpr size_t kTotalDelay = rodakos::WakeEchoFilter::kTotalDelay;
    std::vector<int16_t> mr(2 * kCount, 0), other(4 * kCount, 0);
    std::vector<int16_t> out_dual(kCount, 0), out_low_only(kCount, 0);

    // Loudspeaker plays 250 Hz..2.6 kHz music echo while an axial near-end talker (equal
    // in-phase amplitude on both microphones) produces a 3.8 kHz + 5.9 kHz aspirated consonant
    // burst ("hao / ke") between samples 18000 and 22000.
    for (size_t i = 0; i < kCount; ++i) {
        const double t = static_cast<double>(i);
        const int ref = static_cast<int>(
            3800.0 * std::sin(2.0 * 3.141592653589793 * 420.0 * t / 16000.0) +
            2600.0 * std::sin(2.0 * 3.141592653589793 * 1350.0 * t / 16000.0) +
            1600.0 * std::sin(2.0 * 3.141592653589793 * 2400.0 * t / 16000.0));
        mr[i * 2 + 1] = static_cast<int16_t>(ref);
        if (i < 16) continue;
        const int echo1 = static_cast<int>(0.85 * mr[(i - 8) * 2 + 1]);
        const int echo2 = static_cast<int>(-0.75 * mr[(i - 14) * 2 + 1]);
        int aspirate = 0;
        if (i >= 18000 && i < 22000) {
            aspirate = static_cast<int>(
                2400.0 * std::sin(2.0 * 3.141592653589793 * 3800.0 * t / 16000.0) +
                2800.0 * std::sin(2.0 * 3.141592653589793 * 5900.0 * t / 16000.0));
        }
        mr[i * 2] = static_cast<int16_t>(echo1 + aspirate);
        other[i * 4] = static_cast<int16_t>(echo2 + aspirate);
    }

    rodakos::WakeEchoFilter filter;
    RODAK_CHECK(filter.Init());

    rodakos_test::timer_read_step_us = 5;
    filter.SetMode(rodakos::WakeEchoFilter::Mode::kDualBandComplementary);
    constexpr size_t kBurstCheck = 21120;  // Multiple of 128 inside [18000 + 525, 22000 + 525).
    constexpr size_t kTailStart = 28160;   // Multiple of 128 well after burst + 525-sample delay.
    RODAK_CHECK(filter.Process(mr.data(), other.data(), 4, kBurstCheck, 1.f, out_dual.data()));
    const float burst_hb_gain = filter.last_hb_gain();
    RODAK_CHECK(filter.Process(mr.data() + 2 * kBurstCheck, other.data() + 4 * kBurstCheck, 4,
                               kTailStart - kBurstCheck, 1.f, out_dual.data() + kBurstCheck));
    RODAK_CHECK(filter.Process(mr.data() + 2 * kTailStart, other.data() + 4 * kTailStart, 4,
                               kCount - kTailStart, 1.f, out_dual.data() + kTailStart));
    const float tail_echo_hb_gain = filter.last_hb_gain();
    const auto prof = filter.profile_stats();
    rodakos_test::timer_read_step_us = 0;
    RODAK_CHECK_EQ(prof.hops, static_cast<uint32_t>(kCount / rodakos::WakeEchoFilter::kHop));
    RODAK_CHECK(prof.nlms_us > 0 && prof.fft_us > 0 && prof.mask_us > 0 && prof.hb_us > 0);
    RODAK_CHECK(burst_hb_gain > 0.35f);
    RODAK_CHECK(tail_echo_hb_gain < 0.15f);

    filter.Reset();
    filter.SetMode(rodakos::WakeEchoFilter::Mode::kLowBandMaskOnly);
    RODAK_CHECK(filter.Process(mr.data(), other.data(), 4, kCount, 1.f, out_low_only.data()));

    auto high_freq_power = [](const std::vector<int16_t>& pcm, size_t begin, size_t end) {
        double sum = 0.0;
        for (size_t i = begin + 1; i < end; ++i) {
            const double diff = static_cast<double>(pcm[i]) - static_cast<double>(pcm[i - 1]);
            sum += 0.25 * diff * diff;
        }
        return sum / static_cast<double>(end - begin - 1);
    };

    const double echo_only_dual = high_freq_power(out_dual, 10000 + kTotalDelay, 16000 + kTotalDelay);
    const double aspirate_dual = high_freq_power(out_dual, 18500 + kTotalDelay, 21500 + kTotalDelay);
    const double aspirate_low_only = high_freq_power(out_low_only, 18500 + kTotalDelay, 21500 + kTotalDelay);

    RODAK_CHECK(echo_only_dual < 150.0 * 150.0);
    RODAK_CHECK(aspirate_dual > 8.0 * aspirate_low_only);
    RODAK_CHECK(aspirate_dual > 1200.0 * 1200.0);

    // Speaker-side stronger secondary mic (other ~1.5x amplitude / 2.25x power) with bass + 5.6 kHz
    // loudspeaker treble echo must NOT trigger false asym_boost on x_hb, whereas near-end off-axis
    // high-band speech louder on the selected mic opens hb_gain cleanly.
    filter.Reset();
    std::vector<int16_t> asym_mr(2 * kCount, 0), asym_other(4 * kCount, 0), asym_out(kCount, 0);
    for (size_t i = 0; i < kCount; ++i) {
        const double t = static_cast<double>(i);
        const int ref = static_cast<int>(
            3600.0 * std::sin(2.0 * 3.141592653589793 * 700.0 * t / 16000.0) +
            1500.0 * std::sin(2.0 * 3.141592653589793 * 5600.0 * t / 16000.0));
        asym_mr[i * 2 + 1] = static_cast<int16_t>(ref);
        if (i < 16) continue;
        asym_mr[i * 2] = static_cast<int16_t>(0.75 * asym_mr[(i - 8) * 2 + 1]);
        asym_other[i * 4] = static_cast<int16_t>(-1.15 * asym_mr[(i - 12) * 2 + 1]);
    }
    RODAK_CHECK(filter.Process(asym_mr.data(), asym_other.data(), 4, 16384, 1.f, asym_out.data()));
    RODAK_CHECK(filter.last_hb_gain() < 0.20f);
    const double treble_echo_residual =
        high_freq_power(asym_out, 8192 + kTotalDelay, 15000 + kTotalDelay);
    RODAK_CHECK(treble_echo_residual < 350.0 * 350.0);
}

RODAK_TEST("46 s continuous echo with 14 repeated aspirated wake bursts avoids floor ratcheting") {
    constexpr size_t kFrame = 512;
    constexpr size_t kTotalFrames = 1440;  // 46.08 s at 32 ms/frame
    rodakos::WakeEchoFilter filter;
    RODAK_CHECK(filter.Init());
    filter.SetMode(rodakos::WakeEchoFilter::Mode::kDualBandComplementary);

    double repeat_hf_energy[14] = {};
    size_t repeat_hf_samples[14] = {};
    size_t pure_echo_qualified = 0;

    for (size_t f = 0; f < kTotalFrames; ++f) {
        const size_t base_sample = f * kFrame;
        int16_t mr[2 * kFrame] = {};
        int16_t other[4 * kFrame] = {};
        int16_t out[kFrame] = {};
        int active_repeat = -1;

        for (size_t i = 0; i < kFrame; ++i) {
            const size_t s = base_sample + i;
            const double t = static_cast<double>(s);
            const double env = 0.65 + 0.35 * std::sin(2.0 * 3.141592653589793 * 2.3 * t / 16000.0);
            const int ref = static_cast<int>(env * (
                3400.0 * std::sin(2.0 * 3.141592653589793 * 480.0 * t / 16000.0) +
                4200.0 * std::sin(2.0 * 3.141592653589793 * 1650.0 * t / 16000.0) +
                1400.0 * std::sin(2.0 * 3.141592653589793 * 4600.0 * t / 16000.0)));
            mr[2 * i + 1] = static_cast<int16_t>(ref);
            const int echo1 = static_cast<int>(0.80 * ref);
            const int echo2 = static_cast<int>(-0.75 * ref);

            int voice = 0;
            if (s >= 16000) {
                const size_t rel = (s - 16000) % 52000;  // 3.25 s stride
                const size_t rep = (s - 16000) / 52000;
                if (rep < 14 && rel < 12800) {  // 800 ms utterance
                    active_repeat = static_cast<int>(rep);
                    voice = static_cast<int>(
                        2200.0 * std::sin(2.0 * 3.141592653589793 * 920.0 * t / 16000.0) +
                        2100.0 * std::sin(2.0 * 3.141592653589793 * 2650.0 * t / 16000.0) +
                        2400.0 * std::sin(2.0 * 3.141592653589793 * 5400.0 * t / 16000.0));
                }
            }
            mr[2 * i] = static_cast<int16_t>(std::clamp(echo1 + voice, -32000, 32000));
            other[4 * i] = static_cast<int16_t>(std::clamp(echo2 + voice, -32000, 32000));
        }

        RODAK_CHECK(filter.Process(mr, other, 4, kFrame, 1.f, out));
        if (active_repeat >= 0) {
            for (size_t i = 1; i < kFrame; ++i) {
                const double diff = static_cast<double>(out[i]) - static_cast<double>(out[i - 1]);
                repeat_hf_energy[active_repeat] += 0.25 * diff * diff;
                ++repeat_hf_samples[active_repeat];
            }
        } else if (f > 20 &&
                   filter.last_mean_mask() < .16f &&
                   filter.last_peak_mask() < .42f &&
                   filter.last_hb_gain() < .30f) {
            ++pure_echo_qualified;
        }
    }

    RODAK_CHECK(repeat_hf_samples[1] > 8000U && repeat_hf_samples[13] > 8000U);
    const double early_hf = repeat_hf_energy[1] / static_cast<double>(repeat_hf_samples[1]);
    const double late_hf = repeat_hf_energy[13] / static_cast<double>(repeat_hf_samples[13]);
    RODAK_CHECK(early_hf > 800.0 * 800.0);
    // Late repeats (42+ s) must retain >= 80% of early high-frequency [k^h] speech power.
    RODAK_CHECK(late_hf >= 0.80 * early_hf);
    RODAK_CHECK(pure_echo_qualified > 600U);
}

RODAK_TEST("Wake processing keeps the original AEC when a paired mic or matching block is unavailable") {
    runtime::Reset();
    runtime::SetAecFrame(512);
    VoiceWakeFrontend frontend;
    frontend.SetDualMicPolicy(VoiceWakeFrontend::DualMicPolicy::kAlwaysOnHeadroom);
    RODAK_CHECK(frontend.Start(true, false));
    auto tdm = Tdm(512, 1000, 300);
    std::vector<int16_t> output;
    auto feed = [&](size_t count, const int16_t* other, int reduction) {
        frontend.Process(tdm.data() + 2, 4, tdm.data() + 1, 4, count, output, other, reduction);
    };
    feed(512, nullptr, 6);
    RODAK_CHECK_EQ(output.front(), 700);
    feed(512, tdm.data(), 0);
    RODAK_CHECK_EQ(output.front(), 700);
    feed(256, tdm.data(), 6);
    RODAK_CHECK(output.empty());
    feed(256, tdm.data(), 6);
    RODAK_CHECK_EQ(output.front(), 700);
    RODAK_CHECK_EQ(runtime::AecFrames(), 3U);
    feed(512, tdm.data(), 6);
    RODAK_CHECK_EQ(output.size(), 512U);
    RODAK_CHECK_EQ(runtime::AecFrames(), 3U);
    for (int i = 0; i < 12; ++i) {
        tdm = Tdm(512, INT16_MIN, i % 2 ? INT16_MAX : INT16_MIN);
        feed(512, tdm.data(), 12);
        for (const auto sample : output) RODAK_CHECK(std::abs(static_cast<int>(sample)) <= 22000);
    }
    RODAK_CHECK_EQ(frontend.stats().failures, 0U);
    frontend.Stop();
    runtime::Reset();
}

RODAK_TEST("DualMicPolicy keeps quiet 24 dB tails on ESP-SR while engaging dual-mic at Vol 60 and Vol 80") {
    runtime::Reset();
    runtime::SetAecFrame(512);
    VoiceWakeFrontend frontend;
    RODAK_CHECK(frontend.Start(true, false));
    RODAK_CHECK(frontend.dual_mic_policy() == VoiceWakeFrontend::DualMicPolicy::kAdaptiveStrongEcho);

    std::vector<int16_t> output;
    std::vector<VoiceWakeFrontend::SpeechBand> bands;

    // Quiet <1,580 RMS 24 dB reference tail (1,200 RMS -> 1.44e6 < 2.50e6) stays on full-band ESP-SR AEC.
    auto quiet_tail = Tdm(512, 900, 1200);
    frontend.Process(quiet_tail.data() + 2, 4, quiet_tail.data() + 1, 4, 512, output,
                     quiet_tail.data(), 6, nullptr, &bands);
    RODAK_CHECK_EQ(runtime::AecFrames(), 1U);
    RODAK_CHECK_EQ(frontend.stats().dual_frames, 0U);
    RODAK_CHECK_EQ(bands.size(), 512U);
    RODAK_CHECK(bands.front() == VoiceWakeFrontend::SpeechBand::kNormal);

    // Vol 60 24 dB headroom (BigSmart 0 dB MIC3 measures ~2,450 RMS -> 6.00e6 >= 2.50e6) engages WakeEchoFilter.
    auto vol60 = Tdm(512, 2000, 2450);
    frontend.Process(vol60.data() + 2, 4, vol60.data() + 1, 4, 512, output,
                     vol60.data(), 6, nullptr, &bands);
    RODAK_CHECK_EQ(runtime::AecFrames(), 1U);
    RODAK_CHECK_EQ(frontend.stats().dual_frames, 1U);
    RODAK_CHECK(bands.front() == VoiceWakeFrontend::SpeechBand::kMasked);

    // Hangover holds dual-mic suppression across brief quiet dips and Vol 80+ playback (~4,200 RMS).
    frontend.Process(quiet_tail.data() + 2, 4, quiet_tail.data() + 1, 4, 512, output,
                     quiet_tail.data(), 6, nullptr, &bands);
    RODAK_CHECK_EQ(frontend.stats().dual_frames, 2U);
    RODAK_CHECK(bands.front() == VoiceWakeFrontend::SpeechBand::kMasked);

    auto vol80 = Tdm(512, 4000, 4200);
    frontend.Process(vol80.data() + 2, 4, vol80.data() + 1, 4, 512, output,
                     vol80.data(), 6, nullptr, &bands);
    RODAK_CHECK_EQ(frontend.stats().dual_frames, 3U);
    RODAK_CHECK(bands.front() == VoiceWakeFrontend::SpeechBand::kMasked);

    // Ablation policy kEspSrOnly forces full-band ESP-SR even at 12 dB backoff.
    frontend.SetDualMicPolicy(VoiceWakeFrontend::DualMicPolicy::kEspSrOnly);
    frontend.Process(vol80.data() + 2, 4, vol80.data() + 1, 4, 512, output,
                     vol80.data(), 12, nullptr, &bands);
    RODAK_CHECK_EQ(runtime::AecFrames(), 2U);
    RODAK_CHECK_EQ(frontend.stats().dual_frames, 3U);
    RODAK_CHECK(bands.front() == VoiceWakeFrontend::SpeechBand::kNormal);

    frontend.Stop();
    runtime::Reset();
}

RODAK_TEST("Dual-band filter suppresses moderate nonlinear speaker THD bursts on weak far-field speech") {
    constexpr size_t kCount = 16000;
    std::vector<int16_t> mr(2 * kCount, 0), other(4 * kCount, 0);
    std::vector<int16_t> out_dual(kCount, 0), out_low(kCount, 0);

    for (size_t i = 0; i < kCount; ++i) {
        const double t = static_cast<double>(i);
        const double fund = std::sin(2.0 * 3.141592653589793 * 1550.0 * t / 16000.0);
        const double treble_ref = std::sin(2.0 * 3.141592653589793 * 4650.0 * t / 16000.0);
        const int ref = static_cast<int>(3200.0 * fund + 1100.0 * treble_ref);
        mr[i * 2 + 1] = static_cast<int16_t>(ref);
        if (i < 16) continue;
        // Uncorrelated 3rd-harmonic speaker THD (~18% burst envelope) + weak far-field speech;
        // a 40 ms [k^h]-like high-band burst (post_snr ~ 2.0) stays at hb_gain == 0 under
        // 24 dB moderate headroom (scale=1.0) while opening under 18 dB heavy backoff (scale=2.0).
        const double thd_env = (i >= 9600 && i < 13600) ? 1.30 : 1.0;
        const int thd = static_cast<int>(thd_env * 280.0 * std::sin(2.0 * 3.141592653589793 * 4650.0 * t / 16000.0 + 1.1));
        const int weak_far_speech = (i >= 9600 && i < 13600)
            ? static_cast<int>(160.0 * std::sin(2.0 * 3.141592653589793 * 1100.0 * t / 16000.0))
            : 0;
        const int kh_plosive = (i >= 10000 && i < 10640)
            ? static_cast<int>(140.0 * std::sin(2.0 * 3.141592653589793 * 5100.0 * t / 16000.0))
            : 0;
        mr[i * 2] = static_cast<int16_t>(0.78 * mr[(i - 8) * 2 + 1] + thd + weak_far_speech + kh_plosive);
        other[i * 4] = static_cast<int16_t>(-0.72 * mr[(i - 12) * 2 + 1] + thd + weak_far_speech + kh_plosive);
    }

    rodakos::WakeEchoFilter filter;
    RODAK_CHECK(filter.Init());
    filter.SetMode(rodakos::WakeEchoFilter::Mode::kDualBandComplementary);
    RODAK_CHECK(filter.Process(mr.data(), other.data(), 4, 13440, 1.f, out_dual.data()));
    RODAK_CHECK_EQ(filter.last_hb_gain(), 0.f);
    RODAK_CHECK(filter.Process(mr.data() + 2 * 13440, other.data() + 4 * 13440, 4,
                               kCount - 13440, 1.f, out_dual.data() + 13440));

    filter.Reset();
    filter.SetMode(rodakos::WakeEchoFilter::Mode::kLowBandMaskOnly);
    RODAK_CHECK(filter.Process(mr.data(), other.data(), 4, kCount, 1.f, out_low.data()));
    for (size_t i = 9600; i < 13440; ++i) {
        RODAK_CHECK_EQ(out_dual[i], out_low[i]);
    }

    // Under 18 dB heavy backoff (input_scale = 2.0f), attenuated aspirates still open hb_gain.
    filter.Reset();
    filter.SetMode(rodakos::WakeEchoFilter::Mode::kDualBandComplementary);
    RODAK_CHECK(filter.Process(mr.data(), other.data(), 4, 13440, 2.f, out_dual.data()));
    RODAK_CHECK(filter.last_hb_gain() > 0.10f);
}

RODAK_TEST("Sample-synced SpeechBand tags track AGC buffering, slow fallback, and bypass with zero sample gaps") {
    runtime::Reset();
    runtime::SetAecFrame(512);
    VoiceWakeFrontend frontend;
    RODAK_CHECK(frontend.Start(true, true));

    auto loud = Tdm(512, 3000, 4000);
    auto quiet = Tdm(512, 1000, 0);
    std::vector<int16_t> out;
    std::vector<VoiceWakeFrontend::SpeechBand> bands;
    std::vector<VoiceWakeFrontend::SpeechBand> stream_bands;
    size_t stream_samples = 0;

    // Frame 1 (512 samples, 12 dB dual-mic): AGC emits 3 * 160 = 480 kMasked samples; 32 remain in agc_pending_.
    frontend.Process(loud.data() + 2, 4, loud.data() + 1, 4, 512, out,
                     loud.data(), 12, nullptr, &bands);
    RODAK_CHECK_EQ(out.size(), 480U);
    RODAK_CHECK_EQ(bands.size(), out.size());
    RODAK_CHECK(std::all_of(bands.begin(), bands.end(), [](auto b) {
        return b == VoiceWakeFrontend::SpeechBand::kMasked;
    }));
    stream_samples += out.size();
    stream_bands.insert(stream_bands.end(), bands.begin(), bands.end());

    // Frame 2 switches back to 0 dB normal ESP-SR AEC: first 32 emitted samples MUST still carry
    // Frame 1's kMasked tag from agc_pending_, followed by 448 kNormal samples!
    frontend.Process(loud.data() + 2, 4, loud.data() + 1, 4, 512, out,
                     loud.data(), 0, nullptr, &bands);
    RODAK_CHECK_EQ(out.size(), 480U);
    RODAK_CHECK_EQ(bands.size(), out.size());
    for (size_t i = 0; i < 32; ++i) {
        RODAK_CHECK(bands[i] == VoiceWakeFrontend::SpeechBand::kMasked);
    }
    for (size_t i = 32; i < bands.size(); ++i) {
        RODAK_CHECK(bands[i] == VoiceWakeFrontend::SpeechBand::kNormal);
    }
    stream_samples += out.size();
    stream_bands.insert(stream_bands.end(), bands.begin(), bands.end());

    // Drain hangover into bypass and confirm zero sample/tag count mismatch throughout.
    for (int i = 0; i < 36; ++i) {
        frontend.Process(quiet.data() + 2, 4, quiet.data() + 1, 4, 512, out,
                         quiet.data(), 0, nullptr, &bands);
        RODAK_CHECK_EQ(bands.size(), out.size());
        stream_samples += out.size();
        stream_bands.insert(stream_bands.end(), bands.begin(), bands.end());
    }
    RODAK_CHECK_EQ(stream_bands.size(), stream_samples);
    RODAK_CHECK(frontend.stats().bypassed_frames > 0U);
    frontend.Stop();
    runtime::Reset();
}

RODAK_TEST("Sustained slow dual-mic frames fall back until the next playback burst") {
    runtime::Reset();
    runtime::SetAecFrame(512);
    VoiceWakeFrontend frontend;
    RODAK_CHECK(frontend.Start(true, false));
    auto tdm = Tdm(512, 1000, 4200);
    std::vector<int16_t> output;
    auto feed = [&](int backoff, int64_t step) {
        rodakos_test::timer_read_step_us = step;
        frontend.Process(tdm.data() + 2, 4, tdm.data() + 1, 4, 512, output, tdm.data(), backoff);
        rodakos_test::timer_read_step_us = 0;
        RODAK_CHECK_EQ(output.size(), 512U);
    };
    feed(6, 22000);
    feed(6, 0);
    for (int i = 0; i < 4; ++i) feed(6, 22000);
    RODAK_CHECK_EQ(frontend.stats().dual_frames, 6U);
    RODAK_CHECK_EQ(frontend.stats().dual_fallbacks, 1U);
    RODAK_CHECK_EQ(runtime::AecFrames(), 0U);
    feed(12, 0);
    RODAK_CHECK_EQ(runtime::AecFrames(), 1U);
    RODAK_CHECK_EQ(output.front(), -3200);
    feed(0, 0);
    feed(6, 0);
    RODAK_CHECK_EQ(frontend.stats().dual_frames, 7U);
    RODAK_CHECK_EQ(runtime::AecFrames(), 2U);
    frontend.Stop();
    runtime::Reset();
}

RODAK_TEST("Missing dual-mic scratch space preserves the ESP-SR wake path") {
    runtime::Reset();
    runtime::SetAecFrame(512);
    VoiceWakeFrontend frontend;
    rodakos_test::fail_large_aligned_allocation = true;
    const bool started = frontend.Start(true, false);
    rodakos_test::fail_large_aligned_allocation = false;
    RODAK_CHECK(started);
    auto tdm = Tdm(512, 1000, 300);
    std::vector<int16_t> output;
    frontend.Process(tdm.data() + 2, 4, tdm.data() + 1, 4, 512, output, tdm.data(), 12);
    RODAK_CHECK_EQ(runtime::AecFrames(), 1U);
    RODAK_CHECK_EQ(output.front(), 700);
    frontend.Stop();
    runtime::Reset();
}

RODAK_TEST("The playback trial needs sustained reference and two voiced bands") {
    rodakos::WakeEchoOnset gate;
    auto block = Tdm(11264, 0, 8000);
    for (size_t i = 0; i < 11264; ++i) {
        block[4 * i] = static_cast<int16_t>(700 * std::sin(i * 6.28318530718 / 64));
    }
    RODAK_CHECK_FALSE(gate.Observe(block.data(), 11264, 12));
    gate.Reset();
    for (size_t i = 0; i < 11264; ++i) {
        block[4 * i] += static_cast<int16_t>(750 * std::sin(i * 6.28318530718 / 32));
    }
    RODAK_CHECK_FALSE(gate.Observe(block.data(), 11264, 6));
    RODAK_CHECK_FALSE(gate.Observe(block.data(), 10112, 12));
    RODAK_CHECK(gate.Observe(block.data() + 10112 * 4, 1152, 12));
    RODAK_CHECK_FALSE(gate.Observe(nullptr, 1024, 12));
    RODAK_CHECK_FALSE(gate.Observe(block.data(), 2000, 12));
    RODAK_CHECK_FALSE(gate.Observe(block.data(), 11264, 0));
    for (size_t i = 0; i < 11264; ++i) block[4 * i + 1] = 300;
    RODAK_CHECK_FALSE(gate.Observe(block.data(), 11264, 12));
}

RODAK_TEST("A broadband transient after the settling time does not lower playback") {
    rodakos::WakeEchoOnset gate;
    auto block = Tdm(16000, 0, 8000);
    block[4 * 11343] = 30000;
    RODAK_CHECK_FALSE(gate.Observe(block.data(), 16000, 12));
    gate.Reset();
    block[4 * 11343] = INT16_MIN;
    RODAK_CHECK_FALSE(gate.Observe(block.data(), 16000, 12));
}

RODAK_TEST("A recovered phrase waits for quiet MIC3 and the full filter delay") {
    rodakos::WakeEchoOnset gate;
    auto tdm = Tdm(12800, 0, 8000);
    for (size_t i = 0; i < 12800; ++i) {
        tdm[4 * i] = static_cast<int16_t>(700 * std::sin(i * 6.28318530718 / 64) +
                                          750 * std::sin(i * 6.28318530718 / 32));
    }
    std::vector<int16_t> mr(1024, 5000), filtered(512, 24);
    constexpr uint64_t loud = 8000ULL * 8000 * 512;
    RODAK_CHECK_FALSE(gate.RecoverSpeech(mr.data(), 0, 512, filtered.data()));
    RODAK_CHECK_FALSE(gate.RecoverSpeech(mr.data(), 0, 512, filtered.data()));
    RODAK_CHECK(gate.Observe(tdm.data(), 12800, 12));
    RODAK_CHECK_FALSE(gate.RecoverSpeech(mr.data(), loud, 512, filtered.data()));
    std::fill(mr.begin(), mr.end(), 200);
    RODAK_CHECK_FALSE(gate.RecoverSpeech(mr.data(), 0, 512, filtered.data()));
    RODAK_CHECK(gate.RecoverSpeech(mr.data(), 0, 512, filtered.data()));
    for (size_t i = 0; i < 13; ++i) RODAK_CHECK_EQ(filtered[i], 24);
    RODAK_CHECK_EQ(filtered[13], 42);
    RODAK_CHECK_EQ(filtered.back(), 600);
    std::fill(filtered.begin(), filtered.end(), 24);
    RODAK_CHECK_FALSE(gate.RecoverSpeech(mr.data(), loud, 512, filtered.data()));
    RODAK_CHECK_EQ(filtered.back(), 24);
    gate.Reset();
    RODAK_CHECK_FALSE(gate.RecoverSpeech(mr.data(), 0, 512, filtered.data()));
    RODAK_CHECK_FALSE(gate.RecoverSpeech(mr.data(), 0, 512, filtered.data()));
}

RODAK_TEST("The diagnostic output ceiling recovers fully and ignores retriggers") {
    rodakos::WakeEchoEnvelope envelope;
    RODAK_CHECK_EQ(envelope.NextCeiling(), 100);
    RODAK_CHECK(envelope.Trigger());
    for (int i = 0; i < 69; ++i) RODAK_CHECK_EQ(envelope.NextCeiling(), 1);
    RODAK_CHECK_FALSE(envelope.Trigger());
    int previous = 1;
    for (int i = 0; i < 8; ++i) {
        const int value = envelope.NextCeiling();
        RODAK_CHECK(value > previous && value <= 100);
        previous = value;
    }
    RODAK_CHECK_EQ(previous, 100);
    RODAK_CHECK_FALSE(envelope.Trigger());
    for (int i = 77; i < 110; ++i) RODAK_CHECK_EQ(envelope.NextCeiling(), 100);
    RODAK_CHECK(envelope.Trigger());
}
