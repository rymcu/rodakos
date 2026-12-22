#include "test_framework.h"
#include "host_runtime.h"
#include "wake_frontend_runtime.h"

#define private public
#include "phone_os/voice_audio_frontend.h"
#undef private

#include <esp_timer.h>

#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace {
using rodakos::AudioCodecInput;
using rodakos::VoiceAudioFrontend;
using namespace rodakos_test::voice_frontend;

constexpr int kChunk = 320;

struct Fixture {
    AudioCodecInput input;
    VoiceAudioFrontend frontend{input};
    bool woke = false;
    Fixture() {
        Reset();
        SetModelChunkSamples(kChunk);
    }
    bool Listen() {
        return frontend.StartListening([this](const std::string&) { woke = true; });
    }
    bool Load(size_t samples, int16_t value) {
        if (!frontend.LoadDiagnosticAudio("audio_begin " + std::to_string(samples))) return false;
        const uint16_t raw = static_cast<uint16_t>(value);
        char word[5];
        std::snprintf(word, sizeof(word), "%02x%02x", raw & 0xff, raw >> 8);
        for (size_t offset = 0; offset < samples; offset += 64) {
            const size_t count = std::min<size_t>(64, samples - offset);
            std::string hex;
            for (size_t i = 0; i < count; ++i) hex += word;
            if (!frontend.LoadDiagnosticAudio("audio_chunk " + std::to_string(offset) + " " + hex)) {
                return false;
            }
        }
        return true;
    }
    void Feed(size_t chunks, int16_t value = 1000) {
        for (size_t i = 0; i < chunks; ++i) {
            std::vector<int16_t> samples(kChunk, value);
            frontend.ProcessWakeSamples(samples, frontend.wake_generation_);
        }
    }
};

// kChunk samples at 16 kHz.
constexpr size_t kChunkMs = kChunk / 16;
}  // namespace

RODAK_TEST("Wake window restarts during silence so a phrase never straddles the timeout") {
    Fixture fixture;
    RODAK_CHECK(fixture.Listen());
    const size_t armed = CleanCount();
    fixture.Feed(1000 / kChunkMs - 1, 0);
    RODAK_CHECK_EQ(CleanCount(), armed);
    fixture.Feed(1, 0);
    RODAK_CHECK_EQ(CleanCount(), armed + 1);
    RODAK_CHECK_EQ(fixture.frontend.wake_realignments_, 1U);
}

RODAK_TEST("Wake window is not restarted inside a phrase or its short pauses") {
    Fixture fixture;
    RODAK_CHECK(fixture.Listen());
    fixture.Feed(200 / kChunkMs, 0);
    const size_t before = CleanCount();
    // 1.2 s of speech with a 200 ms pause in the middle, as between 你好 and 达克.
    fixture.Feed(600 / kChunkMs, 3000);
    fixture.Feed(200 / kChunkMs, 0);
    fixture.Feed(600 / kChunkMs, 3000);
    RODAK_CHECK_EQ(CleanCount(), before);
    fixture.Feed(400 / kChunkMs - 1, 0);
    RODAK_CHECK_EQ(CleanCount(), before);
    fixture.Feed(1, 0);
    RODAK_CHECK_EQ(CleanCount(), before + 1);
}

RODAK_TEST("Wake noise floor rises to quiet steady noise and keeps realigning") {
    Fixture fixture;
    RODAK_CHECK(fixture.Listen());
    // A near-silent start pins the floor at its minimum.
    fixture.Feed(2, 0);
    // About -62 dBFS of steady noise: below the integer step that used to truncate to zero.
    fixture.Feed(12000 / kChunkMs, 25);
    const uint32_t before = fixture.frontend.wake_realignments_;
    fixture.Feed(3000 / kChunkMs, 25);
    RODAK_CHECK(fixture.frontend.wake_realignments_ > before);
}

RODAK_TEST("Wake window timeout still restarts the recognizer") {
    Fixture fixture;
    RODAK_CHECK(fixture.Listen());
    const size_t before = CleanCount();
    SetDetectionState(ESP_MN_STATE_TIMEOUT);
    fixture.Feed(1, 3000);
    RODAK_CHECK_EQ(CleanCount(), before + 1);
    RODAK_CHECK_EQ(fixture.frontend.wake_window_samples_, 0U);
}

RODAK_TEST("Wake evaluation replaces microphone input after the lead and never opens a session") {
    Fixture fixture;
    RODAK_CHECK(fixture.Listen());
    RODAK_CHECK(fixture.Load(kChunk, 1234));
    RODAK_CHECK(fixture.frontend.StartWakeEvaluation("250 20"));
    RODAK_CHECK(fixture.frontend.wake_evaluator_.active());
    RODAK_CHECK(DetectionThreshold() > 0.249F && DetectionThreshold() < 0.251F);

    fixture.Feed(1);
    auto fed = LastDetectSamples();
    RODAK_CHECK_EQ(fed.size(), static_cast<size_t>(kChunk));
    for (const auto sample : fed) RODAK_CHECK(sample >= -8 && sample <= 7);

    fixture.Feed(1);
    fed = LastDetectSamples();
    RODAK_CHECK_EQ(fed.front(), 1234);
    RODAK_CHECK_EQ(fed.back(), 1234);

    SetDetection(true);
    SetDetectionProbability(0.42F);
    fixture.Feed(1);
    RODAK_CHECK_EQ(fixture.frontend.wake_evaluator_.detections(), 1U);
    RODAK_CHECK_FALSE(fixture.woke);
    RODAK_CHECK_EQ(fixture.frontend.mode_, VoiceAudioFrontend::Mode::kWakeOnly);
    RODAK_CHECK_FALSE(fixture.frontend.wake_notification_pending_);
    RODAK_CHECK(static_cast<bool>(fixture.frontend.on_wake_word_));
}

RODAK_TEST("Wake evaluation restores threshold and stops after the tail") {
    Fixture fixture;
    RODAK_CHECK(fixture.Listen());
    RODAK_CHECK(fixture.Load(kChunk, 500));
    RODAK_CHECK(fixture.frontend.StartWakeEvaluation("300 0"));
    SetDetectionState(ESP_MN_STATE_TIMEOUT);
    const size_t cleans = CleanCount();
    // One chunk of audio, then 1500 ms of tail at 16 kHz.
    fixture.Feed(1 + (1500 * 16 + kChunk - 1) / kChunk);
    RODAK_CHECK_FALSE(fixture.frontend.wake_evaluator_.active());
    RODAK_CHECK_FALSE(fixture.frontend.diagnostic_audio_.active());
    RODAK_CHECK(fixture.frontend.wake_evaluator_.timeouts() > 0U);
    RODAK_CHECK(CleanCount() > cleans);
    RODAK_CHECK(DetectionThreshold() > 0.139F && DetectionThreshold() < 0.141F);
    RODAK_CHECK_FALSE(fixture.woke);

    // Normal detection resumes: the wake leaves listening mode and is queued for dispatch.
    SetDetectionState(ESP_MN_STATE_DETECTING);
    SetDetection(true);
    fixture.Feed(1);
    RODAK_CHECK_EQ(fixture.frontend.mode_, VoiceAudioFrontend::Mode::kIdle);
}

RODAK_TEST("Wake evaluation command override is restored when listening stops") {
    Fixture fixture;
    RODAK_CHECK(fixture.Listen());
    RODAK_CHECK_EQ(RegisteredCommand(), "ni hao da ke");
    RODAK_CHECK(fixture.Load(kChunk, 1));
    RODAK_CHECK(fixture.frontend.StartWakeEvaluation("140 0 hai da ke"));
    RODAK_CHECK_EQ(RegisteredCommand(), "hai da ke");
    fixture.frontend.StopListening();
    RODAK_CHECK_FALSE(fixture.frontend.wake_evaluator_.active());
    RODAK_CHECK_EQ(RegisteredCommand(), "ni hao da ke");
    RODAK_CHECK(fixture.frontend.wake_model_ready_);
}

RODAK_TEST("A chunk built before an evaluation started is not fed to its window") {
    Fixture fixture;
    RODAK_CHECK(fixture.Listen());
    RODAK_CHECK(fixture.Load(kChunk, 1234));
    const uint32_t stale_epoch = fixture.frontend.wake_evaluator_.epoch();
    RODAK_CHECK(fixture.frontend.StartWakeEvaluation("140 0"));
    std::vector<int16_t> stale(kChunk, 999);
    fixture.frontend.ProcessWakeSamples(stale, fixture.frontend.wake_generation_, stale_epoch, false);
    RODAK_CHECK_EQ(fixture.frontend.wake_evaluator_.fed_samples(), 0U);
    fixture.Feed(1);
    RODAK_CHECK_EQ(LastDetectSamples().front(), 1234);
}

RODAK_TEST("Wake evaluation rejects bad arguments and incomplete or busy state") {
    Fixture fixture;
    RODAK_CHECK(fixture.Listen());
    RODAK_CHECK_FALSE(fixture.frontend.StartWakeEvaluation("140 0"));
    RODAK_CHECK(fixture.frontend.LoadDiagnosticAudio("audio_begin 10"));
    RODAK_CHECK_FALSE(fixture.frontend.StartWakeEvaluation("140 0"));
    RODAK_CHECK(fixture.Load(kChunk, 1));
    for (const char* bad : {"", "140", "0 0", "1000 0", "140 3001", "x 0", "140 -1",
                            "~25~140 0", "~31~140 0", "~-31~140 0", "~6140 0", "+140 0"}) {
        RODAK_CHECK_FALSE(fixture.frontend.StartWakeEvaluation(bad));
    }
    RODAK_CHECK_FALSE(fixture.frontend.StartWakeEvaluation("140 0 " + std::string(129, 'a')));
    RODAK_CHECK(fixture.frontend.StartWakeEvaluation("140 0"));
    RODAK_CHECK_FALSE(fixture.frontend.StartWakeEvaluation("140 0"));
    RODAK_CHECK_FALSE(fixture.frontend.ArmDiagnosticAudio());
    RODAK_CHECK_FALSE(fixture.frontend.LoadDiagnosticAudio("audio_clear"));
}

RODAK_TEST("Failed command restore fences the model until the next listen rebuilds it") {
    Fixture fixture;
    RODAK_CHECK(fixture.Listen());
    RODAK_CHECK(fixture.Load(kChunk, 1));
    RODAK_CHECK(fixture.frontend.StartWakeEvaluation("140 0 hai da ke"));
    SetCommandUpdateResult(false);
    fixture.frontend.ClearDiagnosticAudio();
    RODAK_CHECK_FALSE(fixture.frontend.wake_evaluator_.active());
    RODAK_CHECK_FALSE(fixture.frontend.wake_model_ready_);
    RODAK_CHECK_EQ(fixture.frontend.multinet_data_, nullptr);
    RODAK_CHECK_EQ(fixture.frontend.mode_, VoiceAudioFrontend::Mode::kIdle);
    SetCommandUpdateResult(true);
    RODAK_CHECK(fixture.Listen());
    RODAK_CHECK_EQ(RegisteredCommand(), "ni hao da ke");
}

RODAK_TEST("Re-arming during an evaluation whose restore fails rebuilds the model first") {
    Fixture fixture;
    RODAK_CHECK(fixture.Listen());
    RODAK_CHECK(fixture.Load(kChunk, 1));
    RODAK_CHECK(fixture.frontend.StartWakeEvaluation("140 0 hai da ke"));
    SetCommandUpdateResult(false);
    // StartListening finishes the evaluation; the failed restore releases the model.
    const bool listening = fixture.Listen();
    SetCommandUpdateResult(true);
    if (listening) {
        RODAK_CHECK(fixture.frontend.wake_model_ready_);
        RODAK_CHECK_NE(fixture.frontend.multinet_data_, nullptr);
        RODAK_CHECK(fixture.frontend.wake_chunk_samples_ > 0U);
    } else {
        RODAK_CHECK_FALSE(fixture.frontend.IsListening());
    }
    RODAK_CHECK(fixture.Listen());
    RODAK_CHECK(fixture.frontend.wake_model_ready_);
    RODAK_CHECK_EQ(RegisteredCommand(), "ni hao da ke");
}

RODAK_TEST("Wake evaluation counts physical clips by TDM slot and clears them for the next trial") {
    rodakos::VoiceWakeEvaluator evaluator;
    evaluator.Begin({}, false, 16000);
    evaluator.ObserveTdm({32759, -32760, INT16_MIN, INT16_MAX, 32760, 32760, -32759, INT16_MIN});
    const auto first = evaluator.End();
    RODAK_CHECK_EQ(first.input_samples, 2U);
    RODAK_CHECK_EQ(first.mic1_clips, 1U);
    RODAK_CHECK_EQ(first.mic2_clips, 1U);
    RODAK_CHECK_EQ(first.reference_clips, 2U);
    evaluator.Begin({}, false, 16000);
    const auto next = evaluator.End();
    RODAK_CHECK_EQ(next.input_samples + next.mic1_clips + next.mic2_clips + next.reference_clips, 0U);
}

RODAK_TEST("A stronger competing pronunciation keeps the listener armed and logs split candidates") {
    Fixture fixture;
    RODAK_CHECK(fixture.Listen());
    // Only equal-length 4-syllable leaf commands are registered so mn5q8_cn keeps
    // "ni hao da ke" on its 8-blank child_num==0 leaf decoding path.
    RODAK_CHECK_EQ(RegisteredCommandCount(), 4);
    SetWakeCompetition(.72F, .80F, 2);
    fixture.Feed(1);
    SetWakeCompetition(.43F, .43F, 3);
    fixture.Feed(1);
    RODAK_CHECK_EQ(fixture.frontend.mode_, VoiceAudioFrontend::Mode::kWakeOnly);
    RODAK_CHECK_FALSE(fixture.frontend.wake_notification_pending_);
    RODAK_CHECK_FALSE(fixture.woke);
    SetWakeCompetition(.26F, .17F, 2);
    fixture.Feed(1);
    RODAK_CHECK_EQ(fixture.frontend.mode_, VoiceAudioFrontend::Mode::kIdle);
}

RODAK_TEST("Calibrated SpeechBand margins reject high-confidence brother near-miss while keeping all positive hits") {
    Fixture fixture;
    RODAK_CHECK(fixture.Listen());
    using Band = rodakos::VoiceWakeFrontend::SpeechBand;

    auto eval_under_band = [&](Band band, float target, float rival, int rival_id) {
        if (fixture.frontend.mode_ != VoiceAudioFrontend::Mode::kWakeOnly) {
            RODAK_CHECK(fixture.Listen());
        }
        SetDetection(false);
        for (int i = 0; i < 16; ++i) {
            std::vector<int16_t> chunk(kChunk, 400);
            fixture.frontend.ProcessWakeSamples(
                chunk, fixture.frontend.wake_generation_, fixture.frontend.wake_evaluator_.epoch(),
                false, static_cast<uint8_t>(band));
        }
        SetWakeCompetition(target, rival, rival_id);
        std::vector<int16_t> chunk(kChunk, 400);
        fixture.frontend.ProcessWakeSamples(
            chunk, fixture.frontend.wake_generation_, fixture.frontend.wake_evaluator_.epoch(),
            false, static_cast<uint8_t>(band));
        return fixture.frontend.mode_ == VoiceAudioFrontend::Mode::kIdle;
    };

    // Measured "ni hao da ge" near-duck pair (0.702 vs 0.613) is rejected in kNormal & kRestored,
    // and strong-echo "ni hao da ge" foils (0.776 vs 0.951, 0.564 vs 0.738) are rejected across all bands.
    RODAK_CHECK_FALSE(eval_under_band(Band::kNormal, .702F, .613F, 2));
    RODAK_CHECK_FALSE(eval_under_band(Band::kRestored, .702F, .613F, 2));
    RODAK_CHECK_FALSE(eval_under_band(Band::kMasked, .776F, .951F, 2));
    RODAK_CHECK_FALSE(eval_under_band(Band::kMasked, .564F, .738F, 2));

    // Measured positive hits including continuous-echo-v80 co-activated detections pass smoothly.
    RODAK_CHECK(eval_under_band(Band::kNormal, .194F, .153F, 2));
    RODAK_CHECK(eval_under_band(Band::kRestored, .830F, .664F, 2));
    RODAK_CHECK(eval_under_band(Band::kRestored, .328F, .353F, 2));
    RODAK_CHECK(eval_under_band(Band::kMasked, .328F, .353F, 2));
    RODAK_CHECK(eval_under_band(Band::kMasked, .698F, .727F, 2));
    RODAK_CHECK(eval_under_band(Band::kMasked, .636F, .745F, 2));
    RODAK_CHECK(eval_under_band(Band::kNormal, .144F, .0F, 2));
}

RODAK_TEST("Continuous 39 s periodic stream sweeps 12 utterances without manual per-trial clean") {
    Fixture fixture;
    RODAK_CHECK(fixture.Listen());
    RODAK_CHECK(fixture.Load(kChunk, 2400));
    RODAK_CHECK_FALSE(fixture.frontend.StartWakeEvaluation("140 0x20@3400"));
    RODAK_CHECK(fixture.frontend.StartWakeEvaluation("140 0x12@3250"));
    size_t clip_hits = 0;
    while (fixture.frontend.wake_evaluator_.active()) {
        fixture.Feed(1);
        const auto fed = LastDetectSamples();
        if (!fed.empty() && fed.front() == 2400) {
            ++clip_hits;
        }
    }
    RODAK_CHECK_EQ(clip_hits, 12U);
    RODAK_CHECK_FALSE(fixture.woke);
    RODAK_CHECK_EQ(fixture.frontend.mode_, VoiceAudioFrontend::Mode::kWakeOnly);
}

RODAK_TEST("Continuous 40 s modulated-echo phase sweep realigns before 3 s boundary with zero mid-utterance cleans") {
    Fixture fixture;
    SetModelChunkSamples(256);
    RODAK_CHECK(fixture.Listen());
    RODAK_CHECK(fixture.frontend.wake_frontend_.Start(true, false));

    // 40.5 s = 2,531 frames of 256 samples (16 ms/frame): modulated playback alternates
    // between 350 and 2800 LSB on MIC3 every 240 ms so quiet-room silence realignment is
    // locked out, while 12 two-part wake utterances (300 ms + 200 ms pause + 300 ms = 800 ms)
    // arrive every 3,250 ms to sweep all phases across the 3 s MultiNet window.
    constexpr size_t kFrame = 256;
    constexpr size_t kTotalFrames = 2532;
    size_t mid_utterance_cleans = 0;
    size_t utterance_onsets = 0;
    size_t max_onset_window_ms = 0;

    for (size_t f = 0; f < kTotalFrames; ++f) {
        const size_t at_ms = f * 16;
        bool in_utterance = false;
        bool voiced_syllable = false;
        bool is_onset = false;
        if (at_ms >= 1500) {
            const size_t rel_ms = (at_ms - 1500) % 3250;
            const size_t idx = (at_ms - 1500) / 3250;
            if (idx < 12 && rel_ms < 800) {
                in_utterance = true;
                is_onset = rel_ms < 16;
                // 200 ms inter-syllable gap [304..496 ms) inside "ni hao ... da ke".
                voiced_syllable = rel_ms < 304 || rel_ms >= 496;
            }
        }

        const int16_t ref_amp = ((f / 15) % 2 == 0) ? 400 : 2600;
        const int16_t residual_echo = static_cast<int16_t>(ref_amp / 16);
        const int16_t near_speech = voiced_syllable ? 1800 : 0;

        std::vector<int16_t> tdm(kFrame * 4, 0);
        std::vector<int16_t> selected;
        for (size_t i = 0; i < kFrame; ++i) {
            const int16_t r = (i % 2 == 0) ? ref_amp : static_cast<int16_t>(-ref_amp);
            const int16_t s = (i % 4 < 2) ? near_speech : static_cast<int16_t>(-near_speech);
            tdm[i * 4 + 1] = r;
            tdm[i * 4 + 2] = static_cast<int16_t>(r + residual_echo + s);
            tdm[i * 4] = static_cast<int16_t>(r + residual_echo + s);
        }

        if (is_onset) {
            ++utterance_onsets;
            const size_t onset_window_ms = fixture.frontend.wake_window_samples_ / 16;
            max_onset_window_ms = std::max(max_onset_window_ms, onset_window_ms);
        }

        const size_t cleans_before = CleanCount();
        fixture.frontend.FeedWakeSamples(tdm, selected, fixture.frontend.wake_generation_);
        const size_t cleans_after = CleanCount();
        if (in_utterance) {
            mid_utterance_cleans += (cleans_after - cleans_before);
        }
    }

    RODAK_CHECK_EQ(utterance_onsets, 12U);
    RODAK_CHECK_EQ(mid_utterance_cleans, 0U);
    // Every utterance began with > 1.3 s of remaining 3 s MultiNet window budget.
    RODAK_CHECK(max_onset_window_ms < 1650U);
    RODAK_CHECK(fixture.frontend.wake_realignments_ >= 12U);
}

RODAK_TEST("Continuous external room music without MIC3 reference realigns before 3 s boundary with zero mid-utterance cleans") {
    Fixture fixture;
    RODAK_CHECK(fixture.Listen());

    // 45 s = 2,250 chunks of 20 ms: external ambient music alternates between 20 and 600 LSB
    // (locking out quiet_realign because wake_noise_energy_q8_ drops to 20^2=400 while chords hit
    // 600^2=360,000), with silent MIC3 (pure_echo_chunk=false) and 13 two-part wake utterances
    // (300 ms + 220 ms pause + 320 ms = 840 ms at 2,400 LSB) arriving every 3,250 ms.
    size_t mid_utterance_cleans = 0;
    size_t utterance_onsets = 0;
    size_t max_onset_window_ms = 0;
    for (size_t c = 0; c < 2250; ++c) {
        const size_t at_ms = c * kChunkMs;
        bool in_utterance = false;
        bool voiced = false;
        bool is_onset = false;
        if (at_ms >= 1600) {
            const size_t rel_ms = (at_ms - 1600) % 3250;
            const size_t idx = (at_ms - 1600) / 3250;
            if (idx < 13 && rel_ms < 840) {
                in_utterance = true;
                is_onset = rel_ms < kChunkMs;
                voiced = rel_ms < 300 || rel_ms >= 520;
            }
        }
        const int16_t music_amp = (c % 6 == 0) ? 20 : 520;
        const int16_t amp = voiced ? 2400 : music_amp;
        std::vector<int16_t> chunk(kChunk, amp);
        if (is_onset) {
            ++utterance_onsets;
            max_onset_window_ms = std::max(
                max_onset_window_ms, fixture.frontend.wake_window_samples_ / 16);
        }
        const size_t before = CleanCount();
        fixture.frontend.ProcessWakeSamples(chunk, fixture.frontend.wake_generation_);
        const size_t after = CleanCount();
        if (in_utterance) mid_utterance_cleans += (after - before);
    }
    RODAK_CHECK_EQ(utterance_onsets, 13U);
    RODAK_CHECK_EQ(mid_utterance_cleans, 0U);
    RODAK_CHECK(max_onset_window_ms < 1900U);
    RODAK_CHECK(fixture.frontend.wake_realignments_ >= 13U);
}

RODAK_TEST("Pure-echo realignment stays inhibited across gain transitions and slow-frame fallbacks") {
    rodakos_test::wake_frontend::Reset();
    rodakos_test::wake_frontend::SetAecFrame(512);
    rodakos::VoiceWakeFrontend wake;
    RODAK_CHECK(wake.Start(true, false));

    auto make_echo = [](int16_t ref) {
        std::vector<int16_t> tdm(512 * 4, 0);
        for (size_t i = 0; i < 512; ++i) {
            const int16_t r = (i % 2 == 0) ? ref : static_cast<int16_t>(-ref);
            tdm[i * 4 + 1] = r;
            tdm[i * 4 + 2] = static_cast<int16_t>(r + r / 20);
            tdm[i * 4] = static_cast<int16_t>(-r + r / 20);
        }
        return tdm;
    };

    std::vector<int16_t> out;
    std::vector<rodakos::VoiceWakeFrontend::SpeechBand> bands;
    std::vector<uint8_t> pure_echo;

    const auto echo_block = make_echo(1000);
    for (int i = 0; i < 10; ++i) {
        wake.Process(echo_block.data() + 2, 4, echo_block.data() + 1, 4, 512, out,
                     echo_block.data(), 0, nullptr, &bands, &pure_echo);
    }
    RODAK_CHECK_EQ(pure_echo.size(), 512U);
    RODAK_CHECK_EQ(pure_echo.front(), uint8_t{1});

    // Gain step 0 -> 6 dB fences pure-echo tagging during DMA settle + re-warmup.
    wake.Process(echo_block.data() + 2, 4, echo_block.data() + 1, 4, 512, out,
                 echo_block.data(), 6, nullptr, &bands, &pure_echo);
    RODAK_CHECK_EQ(pure_echo.front(), uint8_t{0});

    // Slow-frame fallback under 12 dB dual-mic also inhibits pure-echo tagging.
    const auto loud_block = make_echo(3500);
    for (int i = 0; i < 4; ++i) {
        rodakos_test::timer_read_step_us = 22000;
        wake.Process(loud_block.data() + 2, 4, loud_block.data() + 1, 4, 512, out,
                     loud_block.data(), 12, nullptr, &bands, &pure_echo);
        rodakos_test::timer_read_step_us = 0;
        RODAK_CHECK_EQ(pure_echo.front(), uint8_t{0});
    }
    RODAK_CHECK_EQ(wake.stats().dual_fallbacks, 1U);
    wake.Process(loud_block.data() + 2, 4, loud_block.data() + 1, 4, 512, out,
                 loud_block.data(), 12, nullptr, &bands, &pure_echo);
    RODAK_CHECK_EQ(pure_echo.front(), uint8_t{0});

    // Under 12 dB dual-mic (525-sample = ~1 frame delay), Frame 0 priming zeros must not seed
    // echo_res_ratio_, and near-end aspirated speech from Frame t-1 emerging at Frame t must not
    // be mislabelled pure_echo when a 10x louder loudspeaker transient arrives on Frame t.
    wake.Reset();
    const auto mod_echo = make_echo(1200);
    // Frame 0 primes the 4-hop pipeline with zeros; 8 more settled frames complete warmup,
    // and Frame 9 qualifies as pure_echo.
    wake.Process(mod_echo.data() + 2, 4, mod_echo.data() + 1, 4, 512, out,
                 mod_echo.data(), 12, nullptr, &bands, &pure_echo);
    RODAK_CHECK_EQ(wake.echo_ratio_frames_, 0U);
    RODAK_CHECK_EQ(pure_echo.front(), uint8_t{0});
    for (int i = 0; i < 12; ++i) {
        wake.Process(mod_echo.data() + 2, 4, mod_echo.data() + 1, 4, 512, out,
                     mod_echo.data(), 12, nullptr, &bands, &pure_echo);
    }

    // Frame t-1 carries near-end speech (3.8 + 5.9 kHz + voiced) over moderate reference 1200.
    std::vector<int16_t> speech_tdm = mod_echo;
    for (size_t i = 0; i < 512; ++i) {
        const double t = static_cast<double>(i);
        const int voice = static_cast<int>(
            2600.0 * std::sin(2.0 * 3.141592653589793 * 950.0 * t / 16000.0) +
            2800.0 * std::sin(2.0 * 3.141592653589793 * 5200.0 * t / 16000.0));
        speech_tdm[i * 4 + 2] = static_cast<int16_t>(speech_tdm[i * 4 + 2] + voice);
        speech_tdm[i * 4] = static_cast<int16_t>(speech_tdm[i * 4] + voice);
    }
    wake.Process(speech_tdm.data() + 2, 4, speech_tdm.data() + 1, 4, 512, out,
                 speech_tdm.data(), 12, nullptr, &bands, &pure_echo);

    // Frame t has a sudden loud loudspeaker hit (ref = 6500) while Frame t-1's speech emerges in out.
    const auto drum_hit = make_echo(6500);
    wake.Process(drum_hit.data() + 2, 4, drum_hit.data() + 1, 4, 512, out,
                 drum_hit.data(), 12, nullptr, &bands, &pure_echo);
    RODAK_CHECK_EQ(pure_echo.front(), uint8_t{0});

    wake.Stop();
    rodakos_test::wake_frontend::Reset();
}

#if RODAKOS_VOICE_HAS_WAKE_AEC && RODAKOS_VOICE_HAS_DIAGNOSTICS
RODAK_TEST("Sample-synced SpeechBand window preserves masked scoring across post-utterance tail and blocks late single-chunk relaxation") {
    Fixture fixture;
    RODAK_CHECK(fixture.Listen());
    using Band = rodakos::VoiceWakeFrontend::SpeechBand;

    // 1. Utterance spoken during 360 ms of kMasked strong playback followed by 120 ms of
    // post-phoneme kNormal tail before MultiNet returns DETECTED: still scored as kMasked.
    for (int i = 0; i < 18; ++i) {
        std::vector<int16_t> samples(kChunk, 600);
        fixture.frontend.ProcessWakeSamples(
            samples, fixture.frontend.wake_generation_, fixture.frontend.wake_evaluator_.epoch(),
            false, static_cast<uint8_t>(Band::kMasked));
    }
    for (int i = 0; i < 5; ++i) {
        std::vector<int16_t> samples(kChunk, 100);
        fixture.frontend.ProcessWakeSamples(
            samples, fixture.frontend.wake_generation_, fixture.frontend.wake_evaluator_.epoch(),
            false, static_cast<uint8_t>(Band::kNormal));
    }
    // target=0.46 vs ge=0.42 fails kNormal (needs > 1.25 * 0.42 = 0.525) but passes kMasked.
    SetWakeCompetition(.46F, .42F, 2);
    {
        std::vector<int16_t> samples(kChunk, 100);
        fixture.frontend.ProcessWakeSamples(
            samples, fixture.frontend.wake_generation_, fixture.frontend.wake_evaluator_.epoch(),
            false, static_cast<uint8_t>(Band::kNormal));
    }
    RODAK_CHECK_EQ(fixture.frontend.mode_, VoiceAudioFrontend::Mode::kIdle);

    // 2. Re-arm in quiet kNormal for 400 ms, then a single trailing kMasked chunk arrives right at
    // DETECTED: window majority remains kNormal so "ni hao da ge" near-miss (0.46 vs 0.42) is rejected.
    RODAK_CHECK(fixture.Listen());
    SetDetection(false);
    for (int i = 0; i < 20; ++i) {
        std::vector<int16_t> samples(kChunk, 600);
        fixture.frontend.ProcessWakeSamples(
            samples, fixture.frontend.wake_generation_, fixture.frontend.wake_evaluator_.epoch(),
            false, static_cast<uint8_t>(Band::kNormal));
    }
    SetWakeCompetition(.46F, .42F, 2);
    {
        std::vector<int16_t> samples(kChunk, 600);
        fixture.frontend.ProcessWakeSamples(
            samples, fixture.frontend.wake_generation_, fixture.frontend.wake_evaluator_.epoch(),
            false, static_cast<uint8_t>(Band::kMasked));
    }
    RODAK_CHECK_EQ(fixture.frontend.mode_, VoiceAudioFrontend::Mode::kWakeOnly);
}

RODAK_TEST("Ducking monitor is opt-in and teardown clears pending events") {
    Fixture fixture;
    auto& input = fixture.frontend;
    RODAK_CHECK_FALSE(input.MonitorWakeEchoOnset(true));
    RODAK_CHECK(fixture.Listen());
    RODAK_CHECK(input.wake_frontend_.Start(true, false));
    RODAK_CHECK(!input.wake_echo_onset_);
    RODAK_CHECK(input.MonitorWakeEchoOnset(true));
    RODAK_CHECK(input.wake_echo_onset_ != nullptr);
    input.wake_echo_onset_pending_.store(true);
    RODAK_CHECK(input.TakeWakeEchoOnset());
    RODAK_CHECK_FALSE(input.TakeWakeEchoOnset());
    input.wake_echo_onset_pending_.store(true);
    RODAK_CHECK(input.MonitorWakeEchoOnset(false));
    RODAK_CHECK(!input.wake_echo_onset_);
    RODAK_CHECK_FALSE(input.TakeWakeEchoOnset());
}
#endif
