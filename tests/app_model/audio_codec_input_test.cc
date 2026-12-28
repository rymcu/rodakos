#include "test_framework.h"

#include "rodakos_adapters/audio_codec_input.h"

#include <cmath>
#include <cstdint>

#include <esp_codec_dev.h>

RODAK_TEST("AudioCodecInput transfers matching format ownership without closing ES7210 or rewriting matching gain") {
    fake_codec::Reset();
    rodakos::AudioCodecInput input;
    RODAK_CHECK(input.OpenForOwner("voice-wake-frontend", 10, 16000, 4, 16, 30, 0,
                                   rodakos::AudioCodecInput::InputGainProfile::kAecReference10Db));
    RODAK_CHECK_EQ(fake_codec::opens, 1);
    RODAK_CHECK_EQ(fake_codec::closes, 0);
    // MIC3 (ADC channel 2) must never transient through global 30 dB gain.
    RODAK_CHECK_EQ(fake_codec::in_gain_writes, 0);
    RODAK_CHECK_EQ(fake_codec::in_channel_gain_writes.size(), size_t{2});
    RODAK_CHECK_EQ(fake_codec::in_channel_gain_writes[0].first, uint16_t{0xB});
    RODAK_CHECK(std::fabs(fake_codec::in_channel_gain_writes[0].second - 30.0f) < 0.001f);
    RODAK_CHECK_EQ(fake_codec::in_channel_gain_writes[1].first, uint16_t{0x4});
    RODAK_CHECK(std::fabs(fake_codec::in_channel_gain_writes[1].second - 10.0f) < 0.001f);

    // Conversation handoff with same format and profile adopts stream without CloseLocked() or I2C gain writes.
    RODAK_CHECK(input.OpenForOwner("voice-conversation-frontend", 30, 16000, 4, 16, 30, 0,
                                   rodakos::AudioCodecInput::InputGainProfile::kAecReference10Db));
    RODAK_CHECK_EQ(fake_codec::opens, 1);
    RODAK_CHECK_EQ(fake_codec::closes, 0);
    RODAK_CHECK_EQ(fake_codec::in_channel_gain_writes.size(), size_t{2});

    int16_t buf[16]{};
    RODAK_CHECK_FALSE(input.ReadForOwner("voice-wake-frontend", buf, sizeof(buf)));
    RODAK_CHECK(input.ReadForOwner("voice-conversation-frontend", buf, sizeof(buf)));

    // Different channel_mask (e.g. RecorderApp slot 2) closes and reopens cleanly.
    RODAK_CHECK(input.OpenForOwner("recorder", 40, 16000, 4, 16, 30, 1U << 2,
                                   rodakos::AudioCodecInput::InputGainProfile::kUniform));
    RODAK_CHECK_EQ(fake_codec::closes, 1);
    RODAK_CHECK_EQ(fake_codec::opens, 2);
    RODAK_CHECK_FALSE(input.IsFourSlotTdm());
    RODAK_CHECK_EQ(fake_codec::in_gain_writes, 1);
    input.CloseForOwner("recorder");
    // Closing uniform gain resets cached mic_gain to 0 dB so a later reopen does not replay 30 dB onto MIC3.
    RODAK_CHECK(std::fabs(fake_codec::last_in_gain_db) < 0.001f);
}

RODAK_TEST("AudioCodecInput closes and rejects owner when MIC3 reference channel gain write fails") {
    fake_codec::Reset();
    fake_codec::fail_in_channel_gain_mask = 0x4;
    rodakos::AudioCodecInput input;
    RODAK_CHECK_FALSE(input.OpenForOwner("voice-conversation-frontend", 30, 16000, 4, 16, 30, 0,
                                         rodakos::AudioCodecInput::InputGainProfile::kAecReference10Db));
    RODAK_CHECK_EQ(fake_codec::in_channel_gain_writes.size(), size_t{2});
    RODAK_CHECK_FALSE(input.IsOpen());
    RODAK_CHECK_EQ(fake_codec::closes, 1);
}

RODAK_TEST("duplex headroom changes ES7210 gains in place and restores normal capture gain") {
    using Profile = rodakos::AudioCodecInput::InputGainProfile;
    fake_codec::Reset();
    rodakos::AudioCodecInput input;
    auto open = [&](int gain, Profile profile) {
        return input.OpenForOwner("voice-conversation-frontend", 30, 16000, 4, 16, gain, 0, profile);
    };
    RODAK_CHECK(open(30, Profile::kAecReference10Db));
    RODAK_CHECK(open(24, Profile::kAecReference0Db));
    RODAK_CHECK(open(24, Profile::kAecReference0Db));
    RODAK_CHECK(open(30, Profile::kAecReference10Db));
    RODAK_CHECK_EQ(fake_codec::in_channel_gain_writes.size(), size_t{6});
    RODAK_CHECK_EQ(fake_codec::in_channel_gain_writes[2].first, uint16_t{0xB});
    RODAK_CHECK_EQ(fake_codec::in_channel_gain_writes[2].second, 24.0f);
    RODAK_CHECK_EQ(fake_codec::in_channel_gain_writes[3].first, uint16_t{0x4});
    RODAK_CHECK_EQ(fake_codec::in_channel_gain_writes[3].second, 0.0f);
    RODAK_CHECK_EQ(fake_codec::in_channel_gain_writes[4].second, 30.0f);
    RODAK_CHECK_EQ(fake_codec::in_channel_gain_writes[5].second, 10.0f);
    RODAK_CHECK_EQ(fake_codec::opens, 1);
    RODAK_CHECK_EQ(fake_codec::closes, 0);
}

RODAK_TEST("AudioCodecInput programs 9/6/3/0 dB MIC3 steps on 4-slot TDM and falls back to uniform gain on 2-slot ADC") {
    using Profile = rodakos::AudioCodecInput::InputGainProfile;
    fake_codec::Reset();
    fake_codec::adc_max_channel = 4;
    rodakos::AudioCodecInput tdm_input;
    const struct {
        Profile profile;
        float expected_db;
    } kSteps[] = {
        {Profile::kAecReference9Db, 9.0f},
        {Profile::kAecReference6Db, 6.0f},
        {Profile::kAecReference3Db, 3.0f},
        {Profile::kAecReference0Db, 0.0f},
    };
    for (const auto& step : kSteps) {
        fake_codec::in_channel_gain_writes.clear();
        RODAK_CHECK(tdm_input.OpenForOwner("voice-wake-frontend", 10, 16000, 4, 16, 30, 0,
                                           step.profile));
        RODAK_CHECK_EQ(fake_codec::in_gain_writes, 0);
        RODAK_CHECK(!fake_codec::in_channel_gain_writes.empty());
        const auto& last_write = fake_codec::in_channel_gain_writes.back();
        RODAK_CHECK_EQ(last_write.first, uint16_t{0x4});
        RODAK_CHECK(std::fabs(last_write.second - step.expected_db) < 0.001f);
    }

    fake_codec::Reset();
    fake_codec::adc_max_channel = 2;
    rodakos::AudioCodecInput std_input;
    RODAK_CHECK(std_input.OpenForOwner("recorder", 20, 16000, 1, 16, 24, 1U << 0,
                                       Profile::kAecReference6Db));
    RODAK_CHECK_EQ(fake_codec::in_channel_gain_writes.size(), size_t{0});
    RODAK_CHECK_EQ(fake_codec::in_gain_writes, 1);
    RODAK_CHECK(std::fabs(fake_codec::last_in_gain_db - 24.0f) < 0.001f);
}

RODAK_TEST("AudioCodecInput skips unchanged channel register writes and recovers fully after partial failure") {
    using Profile = rodakos::AudioCodecInput::InputGainProfile;
    fake_codec::Reset();
    rodakos::AudioCodecInput input;
    RODAK_CHECK(input.OpenForOwner("voice-wake-frontend", 10, 16000, 4, 16, 30, 0,
                                   Profile::kAecReference9Db));
    RODAK_CHECK_EQ(fake_codec::in_channel_gain_writes.size(), size_t{2});

    // Changing only MIC3 profile (9 dB -> 0 dB) writes only mask 0x4.
    fake_codec::in_channel_gain_writes.clear();
    RODAK_CHECK(input.OpenForOwner("voice-wake-frontend", 10, 16000, 4, 16, 30, 0,
                                   Profile::kAecReference0Db));
    RODAK_CHECK_EQ(fake_codec::in_channel_gain_writes.size(), size_t{1});
    RODAK_CHECK_EQ(fake_codec::in_channel_gain_writes[0].first, uint16_t{0x4});
    RODAK_CHECK_EQ(fake_codec::in_channel_gain_writes[0].second, 0.0f);

    // Changing only microphone gain (30 dB -> 24 dB) at 0 dB MIC3 writes only mask 0xB.
    fake_codec::in_channel_gain_writes.clear();
    RODAK_CHECK(input.OpenForOwner("voice-wake-frontend", 10, 16000, 4, 16, 24, 0,
                                   Profile::kAecReference0Db));
    RODAK_CHECK_EQ(fake_codec::in_channel_gain_writes.size(), size_t{1});
    RODAK_CHECK_EQ(fake_codec::in_channel_gain_writes[0].first, uint16_t{0xB});
    RODAK_CHECK_EQ(fake_codec::in_channel_gain_writes[0].second, 24.0f);

    // Failed SetGain leaves gain_configured_ cleared so restoring 24 dB rewrites both masks.
    fake_codec::in_channel_gain_writes.clear();
    fake_codec::fail_in_channel_gain_mask = 0xB;
    RODAK_CHECK_FALSE(input.SetGain(18));
    fake_codec::fail_in_channel_gain_mask = 0;
    fake_codec::in_channel_gain_writes.clear();
    RODAK_CHECK(input.SetGain(24));
    RODAK_CHECK_EQ(fake_codec::in_channel_gain_writes.size(), size_t{2});
    RODAK_CHECK_EQ(fake_codec::in_channel_gain_writes[0].first, uint16_t{0xB});
    RODAK_CHECK_EQ(fake_codec::in_channel_gain_writes[1].first, uint16_t{0x4});
}

RODAK_TEST("AudioCodecInput preserves open stream on transient same-owner gain failure and closes on failed owner handoff") {
    using Profile = rodakos::AudioCodecInput::InputGainProfile;
    fake_codec::Reset();
    rodakos::AudioCodecInput input;
    RODAK_CHECK(input.OpenForOwner("voice-conversation-frontend", 30, 16000, 4, 16, 30, 0,
                                   Profile::kAecReference9Db));
    RODAK_CHECK_EQ(fake_codec::opens, 1);
    RODAK_CHECK_EQ(fake_codec::closes, 0);

    // Transient ES7210 I2C failure during an in-place same-owner 30 -> 24 dB step must NOT tear
    // down the open I2S0 RX DMA stream or drop ownership, and must rewrite both masks on retry.
    fake_codec::fail_in_channel_gain_mask = 0x4;
    RODAK_CHECK_FALSE(input.OpenForOwner("voice-conversation-frontend", 30, 16000, 4, 16, 24, 0,
                                         Profile::kAecReference0Db));
    RODAK_CHECK(input.IsOpen());
    RODAK_CHECK_EQ(fake_codec::closes, 0);
    int16_t samples[16]{};
    RODAK_CHECK(input.ReadForOwner("voice-conversation-frontend", samples, sizeof(samples)));

    fake_codec::fail_in_channel_gain_mask = 0;
    fake_codec::in_channel_gain_writes.clear();
    RODAK_CHECK(input.OpenForOwner("voice-conversation-frontend", 30, 16000, 4, 16, 24, 0,
                                   Profile::kAecReference0Db));
    RODAK_CHECK_EQ(fake_codec::opens, 1);
    RODAK_CHECK_EQ(fake_codec::closes, 0);
    RODAK_CHECK_EQ(fake_codec::in_channel_gain_writes.size(), size_t{2});

    // A cross-owner handoff whose gain write fails still closes and rejects cleanly.
    fake_codec::fail_in_channel_gain_mask = 0xB;
    RODAK_CHECK_FALSE(input.OpenForOwner("higher-owner", 40, 16000, 4, 16, 30, 0,
                                         Profile::kAecReference9Db));
    RODAK_CHECK_FALSE(input.IsOpen());
    RODAK_CHECK_EQ(fake_codec::closes, 1);
}

RODAK_TEST("Only an open four-slot ADC exposes the two microphones and reference") {
    using Profile = rodakos::AudioCodecInput::InputGainProfile;
    for (const int channels : {2, 4}) {
        fake_codec::Reset();
        fake_codec::adc_max_channel = channels;
        rodakos::AudioCodecInput input;
        RODAK_CHECK_FALSE(input.IsFourSlotTdm());
        // Both boards receive the same requested frame format.
        RODAK_CHECK(input.OpenForOwner("voice", 30, 16000, 4, 16, 24, 0,
                                       Profile::kAecReference0Db));
        RODAK_CHECK_EQ(input.IsFourSlotTdm(), channels == 4);
        input.CloseForOwner("voice");
        RODAK_CHECK_FALSE(input.IsFourSlotTdm());
    }
}
