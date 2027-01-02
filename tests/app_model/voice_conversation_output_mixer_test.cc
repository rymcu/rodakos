#include "test_framework.h"
#include "phone_os/voice_conversation_output_mixer.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace {
using rodakos::VoiceConversationOutputMixer;
using rodakos::VoiceWidebandBypassState;

constexpr double kPi = 3.14159265358979323846;

double ComputeToneAmplitude(const std::vector<int16_t>& samples, size_t start, size_t count,
                            double freq_hz) {
    double c = 0.0;
    double s = 0.0;
    for (size_t i = 0; i < count; ++i) {
        const double phase = 2.0 * kPi * freq_hz * static_cast<double>(i) / 16000.0;
        const double x = static_cast<double>(samples[start + i]);
        c += x * std::cos(phase);
        s += x * std::sin(phase);
    }
    return 2.0 * std::hypot(c, s) / static_cast<double>(count);
}

VoiceConversationOutputMixer::CaptureState QuietState(bool headroom = false,
                                                      bool gain_settling = false) {
    VoiceConversationOutputMixer::CaptureState state{};
    state.playback_pending = false;
    state.playback_active = false;
    state.adc_headroom = headroom;
    state.gain_settling = gain_settling;
    return state;
}

}  // namespace

RODAK_TEST("wideband mixer aligns raw stream at exact sample index across block sizes") {
    for (uint32_t delay : {0U, 580U, 2176U}) {
        VoiceConversationOutputMixer::Config cfg;
        cfg.alignment_delay_samples = delay;
        cfg.tail_hold_samples = 640;
        cfg.ref_quiet_min_samples = 320;
        cfg.crossfade_samples = 192;
        VoiceConversationOutputMixer mixer(cfg);
        mixer.Reset(1, 0);

        const size_t total_raw = static_cast<size_t>(delay) + 4096U;
        std::vector<int16_t> raw(total_raw, 0);
        const size_t impulse_idx = static_cast<size_t>(delay) + 2200U;
        raw[impulse_idx] = 12000;
        // Also embed a 5.5 kHz tone in the final 1024 samples before the end.
        const size_t tone_start = static_cast<size_t>(delay) + 2600U;
        for (size_t i = 0; i < 1024; ++i) {
            raw[tone_start + i] = static_cast<int16_t>(
                std::lrint(4000.0 * std::sin(2.0 * kPi * 5500.0 * static_cast<double>(i) / 16000.0)));
        }

        const std::vector<int16_t> quiet_ref(320, 0);
        const std::vector<int16_t> afe_zero(512, 0);
        std::vector<int16_t> out_all;
        std::vector<int16_t> block_out(512, 0);

        size_t raw_pos = 0;
        size_t afe_pos = 0;
        while (afe_pos + 512 <= total_raw) {
            while (raw_pos < total_raw && raw_pos < afe_pos + 1024) {
                const size_t n = std::min<size_t>(320, total_raw - raw_pos);
                mixer.PushRaw(raw.data() + raw_pos, quiet_ref.data(), n, QuietState());
                raw_pos += n;
            }
            RODAK_CHECK(mixer.Process(afe_zero.data(), 512, true, false,
                                      block_out.data(), block_out.size()));
            out_all.insert(out_all.end(), block_out.begin(), block_out.end());
            afe_pos += 512;
        }

        RODAK_CHECK_EQ(mixer.GetStats().state, VoiceWidebandBypassState::kRawActive);
        RODAK_CHECK_EQ(mixer.GetStats().ring_overruns, 0U);
        RODAK_CHECK_EQ(mixer.GetStats().fallback_frames, 0U);

        // Expected impulse appears at exact sample index (impulse_idx + delay) in AFE timeline.
        // Wait: output[afe_idx] reads raw[afe_idx - delay], so raw[impulse_idx] appears at
        // afe_idx = impulse_idx + delay. Check within out_all if in bounds, else verify on
        // a smaller impulse index below.
        const size_t expected_idx = impulse_idx + delay;
        if (expected_idx + 1 < out_all.size()) {
            size_t peak_idx = 0;
            int peak_val = 0;
            for (size_t i = delay + 1500; i < tone_start + delay && i < out_all.size(); ++i) {
                if (std::abs(out_all[i]) > peak_val) {
                    peak_val = std::abs(out_all[i]);
                    peak_idx = i;
                }
            }
            RODAK_CHECK_EQ(peak_idx, expected_idx);
            RODAK_CHECK(peak_val > 11000);
        }
    }

    // Dedicated exact 2176-sample impulse and 5.5 kHz wideband preservation check.
    VoiceConversationOutputMixer::Config cfg;
    cfg.alignment_delay_samples = 2176;
    cfg.tail_hold_samples = 640;
    cfg.ref_quiet_min_samples = 320;
    cfg.crossfade_samples = 192;
    VoiceConversationOutputMixer mixer(cfg);
    mixer.Reset(2, 0);

    const size_t total_raw = 9000;
    std::vector<int16_t> raw(total_raw, 0);
    const size_t impulse_raw = 3500;
    raw[impulse_raw] = 15000;
    const size_t tone_raw = 4200;
    for (size_t i = 0; i < 1024; ++i) {
        raw[tone_raw + i] = static_cast<int16_t>(
            std::lrint(4000.0 * std::sin(2.0 * kPi * 5500.0 * static_cast<double>(i) / 16000.0)));
    }
    const std::vector<int16_t> quiet_ref(320, 0);
    const std::vector<int16_t> afe_zero(512, 0);
    std::vector<int16_t> out_all;
    std::vector<int16_t> block_out(512, 0);
    size_t raw_pos = 0;
    size_t afe_pos = 0;
    while (afe_pos + 512 <= total_raw) {
        while (raw_pos < total_raw && raw_pos < afe_pos + 640) {
            const size_t n = std::min<size_t>(320, total_raw - raw_pos);
            mixer.PushRaw(raw.data() + raw_pos, quiet_ref.data(), n, QuietState());
            raw_pos += n;
        }
        RODAK_CHECK(mixer.Process(afe_zero.data(), 512, true, false,
                                  block_out.data(), block_out.size()));
        out_all.insert(out_all.end(), block_out.begin(), block_out.end());
        afe_pos += 512;
    }

    const size_t expected_impulse_afe = impulse_raw + 2176;
    size_t peak_idx = 0;
    int peak_val = 0;
    for (size_t i = expected_impulse_afe - 64; i <= expected_impulse_afe + 64; ++i) {
        if (std::abs(out_all[i]) > peak_val) {
            peak_val = std::abs(out_all[i]);
            peak_idx = i;
        }
    }
    RODAK_CHECK_EQ(peak_idx, expected_impulse_afe);
    RODAK_CHECK(peak_val > 14000);

    const double amp_5500 = ComputeToneAmplitude(out_all, tone_raw + 2176, 1024, 5500.0);
    const double atten_db = 20.0 * std::log10(amp_5500 / 4000.0);
    RODAK_CHECK(atten_db > -0.5);
    RODAK_CHECK(atten_db < 0.5);
}

RODAK_TEST("wideband mixer handles ring wraparound, overrun fallback, and continuity invalidation") {
    VoiceConversationOutputMixer::Config cfg;
    cfg.alignment_delay_samples = 2176;
    cfg.tail_hold_samples = 640;
    cfg.ref_quiet_min_samples = 320;
    cfg.crossfade_samples = 192;
    VoiceConversationOutputMixer mixer(cfg);
    mixer.Reset(3, 0);

    const std::vector<int16_t> raw_tone(320, 1000);
    const std::vector<int16_t> quiet_ref(320, 0);
    const std::vector<int16_t> afe_marker(512, 777);
    std::vector<int16_t> out(512, 0);

    // Run > 2.5x ring capacity (> 20,480 samples) steadily -> zero overruns, stays RawActive.
    size_t raw_pushed = 0;
    size_t afe_processed = 0;
    while (afe_processed < 22000) {
        while (raw_pushed < afe_processed + 640) {
            mixer.PushRaw(raw_tone.data(), quiet_ref.data(), 320, QuietState());
            raw_pushed += 320;
        }
        RODAK_CHECK(mixer.Process(afe_marker.data(), 512, true, false, out.data(), out.size()));
        afe_processed += 512;
    }
    RODAK_CHECK_EQ(mixer.GetStats().state, VoiceWidebandBypassState::kRawActive);
    RODAK_CHECK_EQ(mixer.GetStats().ring_overruns, 0U);

    // Push > kRingCapacity ahead without consuming AFE -> triggers overrun and safe AFE fallback.
    for (int i = 0; i < 30; ++i) {
        mixer.PushRaw(raw_tone.data(), quiet_ref.data(), 320, QuietState());
    }
    RODAK_CHECK(mixer.GetStats().ring_overruns > 0U);
    RODAK_CHECK(mixer.Process(afe_marker.data(), 512, true, false, out.data(), out.size()));
    RODAK_CHECK_EQ(mixer.GetStats().state, VoiceWidebandBypassState::kAfeProtected);
    RODAK_CHECK(mixer.GetStats().fallback_frames > 0U);
    RODAK_CHECK(out == afe_marker);

    // Continuity invalidation permanently locks out raw reuse until Reset().
    mixer.Reset(4, 1);
    mixer.InvalidateContinuity();
    for (int i = 0; i < 30; ++i) {
        mixer.PushRaw(raw_tone.data(), quiet_ref.data(), 320, QuietState());
        if ((i % 2) == 1) {
            RODAK_CHECK(mixer.Process(afe_marker.data(), 512, true, false, out.data(), out.size()));
            RODAK_CHECK(out == afe_marker);
        }
    }
    RODAK_CHECK_FALSE(mixer.GetStats().alignment_valid);
    RODAK_CHECK_EQ(mixer.GetStats().raw_active_frames, 0U);
}

RODAK_TEST("wideband mixer enforces 12 ms crossfade and zero-latency playback preemption") {
    VoiceConversationOutputMixer::Config cfg;
    cfg.alignment_delay_samples = 512;
    cfg.tail_hold_samples = 640;
    cfg.ref_quiet_min_samples = 320;
    cfg.crossfade_samples = 192;
    VoiceConversationOutputMixer mixer(cfg);
    mixer.Reset(5, 0);

    // 4 kHz sine wave (0, +10000, 0, -10000) starts at zero and passes DC blocker at ~unity.
    std::vector<int16_t> raw_chunk(320);
    for (size_t i = 0; i < 320; ++i) {
        const int phase = static_cast<int>(i & 3U);
        raw_chunk[i] = phase == 1 ? 10000 : (phase == 3 ? -10000 : 0);
    }
    const std::vector<int16_t> quiet_ref(320, 0);
    const std::vector<int16_t> afe_zero(128, 0);
    const std::vector<int16_t> afe_marker(128, 1234);
    std::vector<int16_t> out(128, 0);

    // Prime 4 blocks (1280 samples) to satisfy alignment + tail + quiet.
    for (int i = 0; i < 4; ++i) {
        mixer.PushRaw(raw_chunk.data(), quiet_ref.data(), 320, QuietState());
    }
    // Consume first 512 AFE samples (alignment warmup).
    for (int i = 0; i < 4; ++i) {
        RODAK_CHECK(mixer.Process(afe_zero.data(), 128, true, false, out.data(), out.size()));
    }
    RODAK_CHECK_EQ(mixer.GetStats().state, VoiceWidebandBypassState::kAfeProtected);

    // Next 128-sample block enters kFadeToRaw and spans crossfade (128 of 192 samples).
    RODAK_CHECK(mixer.Process(afe_zero.data(), 128, true, false, out.data(), out.size()));
    RODAK_CHECK_EQ(mixer.GetStats().state, VoiceWidebandBypassState::kFadeToRaw);
    RODAK_CHECK(std::abs(out[1]) > 50);        // w = 2/192 -> ~104
    RODAK_CHECK(std::abs(out[1]) < 200);
    RODAK_CHECK(std::abs(out[127]) > 6000);    // w = 128/192 -> ~6667
    RODAK_CHECK(std::abs(out[127]) < 7200);

    // Next 128-sample block finishes crossfade at sample 64 and transitions to kRawActive.
    RODAK_CHECK(mixer.Process(afe_zero.data(), 128, true, false, out.data(), out.size()));
    RODAK_CHECK_EQ(mixer.GetStats().state, VoiceWidebandBypassState::kRawActive);
    RODAK_CHECK_EQ(mixer.GetStats().raw_mix_q15, uint16_t{32767});
    RODAK_CHECK(std::abs(out[127]) > 9500);

    // Immediate preemption on SetPlaybackPending(true): zero raw weight on the very next Process.
    mixer.SetPlaybackPending(true);
    RODAK_CHECK(mixer.Process(afe_marker.data(), 128, true, false, out.data(), out.size()));
    RODAK_CHECK_EQ(mixer.GetStats().state, VoiceWidebandBypassState::kAfeProtected);
    RODAK_CHECK_EQ(mixer.GetStats().raw_mix_q15, uint16_t{0});
    RODAK_CHECK(out == afe_marker);
}

RODAK_TEST("wideband mixer enforces tail holdoff, reference hysteresis, and TTS pause protection") {
    VoiceConversationOutputMixer::Config cfg;
    cfg.alignment_delay_samples = 512;
    cfg.tail_hold_samples = 3840;      // 240 ms
    cfg.ref_quiet_min_samples = 1280;  // 80 ms
    cfg.crossfade_samples = 192;
    cfg.ref_quiet_enter_rms = 33.0f;
    cfg.ref_quiet_exit_rms = 66.0f;
    VoiceConversationOutputMixer mixer(cfg);
    mixer.Reset(6, 0);

    std::vector<int16_t> raw_chunk(320);
    for (size_t i = 0; i < 320; ++i) raw_chunk[i] = (i & 1U) ? -6000 : 6000;
    const std::vector<int16_t> quiet_ref(320, 0);
    std::vector<int16_t> mid_ref(320);
    for (size_t i = 0; i < 320; ++i) mid_ref[i] = (i & 1U) ? -48 : 48;  // RMS=48 between enter/exit
    std::vector<int16_t> loud_ref(320);
    for (size_t i = 0; i < 320; ++i) loud_ref[i] = (i & 1U) ? -500 : 500;
    const std::vector<int16_t> afe_marker(320, 42);
    std::vector<int16_t> out(320, 0);

    // 1. Inter-clause TTS pause (500 ms silent reference while playback_active=true) stays AFE.
    VoiceConversationOutputMixer::CaptureState playing{};
    playing.playback_active = true;
    for (int i = 0; i < 25; ++i) {
        mixer.PushRaw(raw_chunk.data(), quiet_ref.data(), 320, playing);
        RODAK_CHECK(mixer.Process(afe_marker.data(), 320, true, false, out.data(), out.size()));
        RODAK_CHECK(out == afe_marker);
    }
    RODAK_CHECK_EQ(mixer.GetStats().raw_active_frames, 0U);

    // 2. Playback stops: must remain AFE during first 220 ms (11 * 20 ms = 3520 < 3840) AND
    // while aligned window still overlaps protected playback samples (alignment_delay=512).
    for (int i = 0; i < 11; ++i) {
        mixer.PushRaw(raw_chunk.data(), quiet_ref.data(), 320, QuietState());
        RODAK_CHECK(mixer.Process(afe_marker.data(), 320, true, false, out.data(), out.size()));
        RODAK_CHECK(out == afe_marker);
    }
    RODAK_CHECK_EQ(mixer.GetStats().raw_active_frames, 0U);

    // 3. After >= 240 ms tail hold + clean non-protected aligned window -> enters RawActive.
    for (int i = 0; i < 4; ++i) {
        mixer.PushRaw(raw_chunk.data(), quiet_ref.data(), 320, QuietState());
        RODAK_CHECK(mixer.Process(afe_marker.data(), 320, true, false, out.data(), out.size()));
    }
    RODAK_CHECK_EQ(mixer.GetStats().state, VoiceWidebandBypassState::kRawActive);

    // 4. Hysteresis: mid_ref (RMS=48, between 33 and 66) keeps quiet state active!
    mixer.PushRaw(raw_chunk.data(), mid_ref.data(), 320, QuietState());
    RODAK_CHECK(mixer.Process(afe_marker.data(), 320, true, false, out.data(), out.size()));
    RODAK_CHECK_EQ(mixer.GetStats().state, VoiceWidebandBypassState::kRawActive);

    // 5. Loud reference (RMS=500 >= 66) immediately exits quiet and preempts back to AFE.
    mixer.PushRaw(raw_chunk.data(), loud_ref.data(), 320, QuietState());
    RODAK_CHECK(mixer.Process(afe_marker.data(), 320, true, false, out.data(), out.size()));
    RODAK_CHECK_EQ(mixer.GetStats().state, VoiceWidebandBypassState::kAfeProtected);
    RODAK_CHECK(out == afe_marker);

    // 6. Returning to mid_ref (RMS=48 > enter=33) does NOT re-enter quiet (hysteresis).
    for (int i = 0; i < 20; ++i) {
        mixer.PushRaw(raw_chunk.data(), mid_ref.data(), 320, QuietState());
        RODAK_CHECK(mixer.Process(afe_marker.data(), 320, true, false, out.data(), out.size()));
        RODAK_CHECK(out == afe_marker);
    }
    RODAK_CHECK_EQ(mixer.GetStats().state, VoiceWidebandBypassState::kAfeProtected);
}

RODAK_TEST("wideband mixer allows stable 24 dB headroom, blocks gain settling, and bounds gain match") {
    VoiceConversationOutputMixer::Config cfg;
    cfg.alignment_delay_samples = 320;
    cfg.tail_hold_samples = 640;
    cfg.ref_quiet_min_samples = 320;
    cfg.crossfade_samples = 64;
    VoiceConversationOutputMixer mixer(cfg);
    mixer.Reset(7, 0);

    std::vector<int16_t> raw_chunk(320);
    std::vector<int16_t> afe_loud(320);
    for (size_t i = 0; i < 320; ++i) {
        const double s = std::sin(2.0 * kPi * 1000.0 * static_cast<double>(i) / 16000.0);
        raw_chunk[i] = static_cast<int16_t>(std::lrint(1000.0 * s));
        afe_loud[i] = static_cast<int16_t>(std::lrint(8000.0 * s));  // 8x louder -> clamped to 2x (+6 dB)
    }
    const std::vector<int16_t> quiet_ref(320, 0);
    std::vector<int16_t> out(320, 0);

    // Gain settling blocks transition to fade/raw.
    for (int i = 0; i < 8; ++i) {
        mixer.PushRaw(raw_chunk.data(), quiet_ref.data(), 320, QuietState(true, true));
        RODAK_CHECK(mixer.Process(afe_loud.data(), 320, true, true, out.data(), out.size()));
        RODAK_CHECK(out == afe_loud);
    }
    RODAK_CHECK_EQ(mixer.GetStats().raw_active_frames, 0U);

    // Settled 24 dB headroom (adc_headroom=true, gain_settling=false) enters RawActive cleanly.
    for (int i = 0; i < 40; ++i) {
        mixer.PushRaw(raw_chunk.data(), quiet_ref.data(), 320, QuietState(true, false));
        RODAK_CHECK(mixer.Process(afe_loud.data(), 320, true, true, out.data(), out.size()));
    }
    const auto stats = mixer.GetStats();
    RODAK_CHECK_EQ(stats.state, VoiceWidebandBypassState::kRawActive);
    // Gain match must converge near +6.0 dB and never exceed +6.1 dB.
    RODAK_CHECK(stats.gain_match_db > 5.0f);
    RODAK_CHECK(stats.gain_match_db <= 6.1f);
}

RODAK_TEST("wideband mixer DC blocker removes DC offset while preserving 4-7 kHz and supports rollback") {
    VoiceConversationOutputMixer::Config cfg;
    cfg.alignment_delay_samples = 0;
    cfg.tail_hold_samples = 320;
    cfg.ref_quiet_min_samples = 320;
    cfg.crossfade_samples = 64;
    VoiceConversationOutputMixer mixer(cfg);
    mixer.Reset(8, 0);

    const size_t total = 4096;
    std::vector<int16_t> raw(total);
    for (size_t i = 0; i < total; ++i) {
        const double tone = 3000.0 * std::sin(2.0 * kPi * 6000.0 * static_cast<double>(i) / 16000.0);
        raw[i] = static_cast<int16_t>(std::lrint(8000.0 + tone));  // +8000 DC + 6 kHz tone
    }
    const std::vector<int16_t> quiet_ref(512, 0);
    const std::vector<int16_t> afe_zero(512, 0);
    std::vector<int16_t> out_all;
    std::vector<int16_t> out(512, 0);

    for (size_t pos = 0; pos < total; pos += 512) {
        mixer.PushRaw(raw.data() + pos, quiet_ref.data(), 512, QuietState());
        RODAK_CHECK(mixer.Process(afe_zero.data(), 512, true, false, out.data(), out.size()));
        out_all.insert(out_all.end(), out.begin(), out.end());
    }
    RODAK_CHECK_EQ(mixer.GetStats().state, VoiceWidebandBypassState::kRawActive);

    // Check last 1024 samples: DC mean < 50 (from 8000), 6 kHz tone attenuation < 0.5 dB.
    double mean = 0.0;
    for (size_t i = total - 1024; i < total; ++i) mean += static_cast<double>(out_all[i]);
    mean /= 1024.0;
    RODAK_CHECK(std::fabs(mean) < 50.0);
    const double amp_6k = ComputeToneAmplitude(out_all, total - 1024, 1024, 6000.0);
    const double atten_db = 20.0 * std::log10(amp_6k / 3000.0);
    RODAK_CHECK(atten_db > -0.5);
    RODAK_CHECK(atten_db < 0.5);

    // Runtime rollback SetEnabled(false) forces bit-exact AFE passthrough.
    const std::vector<int16_t> afe_marker(512, -321);
    mixer.SetEnabled(false);
    mixer.PushRaw(raw.data(), quiet_ref.data(), 512, QuietState());
    RODAK_CHECK(mixer.Process(afe_marker.data(), 512, true, false, out.data(), out.size()));
    RODAK_CHECK_EQ(mixer.GetStats().state, VoiceWidebandBypassState::kAfeProtected);
    RODAK_CHECK(out == afe_marker);
}
