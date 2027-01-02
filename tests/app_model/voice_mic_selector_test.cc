#include "test_framework.h"
#include "phone_os/voice_mic_selector.h"

#include <cmath>
#include <vector>

namespace {
using rodakos::VoiceMicSelector;

// One 20 ms read of four-slot TDM with constant-magnitude square waves per slot.
std::vector<int16_t> Read(int16_t mic1, int16_t reference, int16_t mic2, int16_t dc = 0) {
    std::vector<int16_t> tdm(320 * VoiceMicSelector::kChannels);
    for (size_t i = 0; i < 320; ++i) {
        const int sign = i % 2 ? 1 : -1;
        tdm[i * 4] = static_cast<int16_t>(dc + sign * mic1);
        tdm[i * 4 + 1] = static_cast<int16_t>(dc + sign * reference);
        tdm[i * 4 + 2] = static_cast<int16_t>(dc + sign * mic2);
    }
    return tdm;
}

void Feed(VoiceMicSelector& selector, const std::vector<int16_t>& tdm, int reads) {
    for (int i = 0; i < reads; ++i) selector.Update(tdm.data(), tdm.size() / 4);
}
}

RODAK_TEST("Low-frequency drift in one slot cannot steal selection or lock out speech") {
    VoiceMicSelector selector;
    for (int frame = 0; frame < 40; ++frame) {
        auto tdm = Read(16, 0, 20);
        for (size_t i = 0; i < 320; ++i) {
            const double phase = (frame * 320 + i) * 6.283185307179586 / 16000;
            tdm[i * 4] += static_cast<int16_t>(3200 * std::sin(9 * phase));
            if (frame >= 20) tdm[i * 4] += static_cast<int16_t>(700 * std::sin(375 * phase));
        }
        const auto original = tdm;
        Feed(selector, tdm, 1);
        RODAK_CHECK(original == tdm);
        if (frame < 20) RODAK_CHECK_EQ(selector.selected_slot(), size_t{2});
    }
    RODAK_CHECK_EQ(selector.selected_slot(), size_t{0});
    selector.ResetSession();
    for (int frame = 0; frame < 20; ++frame) {
        auto tdm = Read(10, 0, 10);
        for (size_t i = 0; i < 320; ++i) {
            const double phase = (frame * 320 + i) * 6.283185307179586 / 16000;
            tdm[i * 4 + 2] += static_cast<int16_t>(1800 * std::sin(20 * phase));
        }
        Feed(selector, tdm, 1);
        RODAK_CHECK_EQ(selector.selected_slot(), size_t{0});
    }
}

RODAK_TEST("Slow bias and a quarter-rate interferer together cannot select a microphone") {
    VoiceMicSelector selector;
    for (int frame = 0; frame < 35; ++frame) {
        auto tdm = Read(18, 0, 21);
        for (size_t i = 0; i < 320; ++i) {
            const double phase = (frame * 320 + i) * 6.283185307179586 / 16000;
            tdm[4 * i] += static_cast<int16_t>(480 * std::sin(13 * phase) +
                                                130 * std::sin(4100 * phase));
        }
        Feed(selector, tdm, 1);
        RODAK_CHECK_EQ(selector.selected_slot(), size_t{2});
    }
    for (int frame = 0; frame < 10; ++frame) {
        auto tdm = Read(18, 0, 21);
        for (size_t i = 0; i < 320; ++i) {
            const double phase = (frame * 320 + i) * 6.283185307179586 / 16000;
            tdm[4 * i] += static_cast<int16_t>(320 * std::sin(500 * phase) +
                                                130 * std::sin(4100 * phase));
        }
        Feed(selector, tdm, 1);
    }
    RODAK_CHECK_EQ(selector.selected_slot(), size_t{0});
}

RODAK_TEST("A startup pulse cannot keep the selection power high through four rejected reads") {
    VoiceMicSelector selector;
    Feed(selector, Read(248, 0, 35), 1);
    auto drift = Read(10, 0, 35);
    for (size_t i = 0; i < 320; ++i) {
        drift[4 * i] = static_cast<int16_t>(2400 * std::sin(i * 6.283185307179586 / 320));
    }
    Feed(selector, drift, 4);
    RODAK_CHECK_EQ(selector.selected_slot(), size_t{2});
    Feed(selector, Read(240, 0, 35), 5);
    RODAK_CHECK_EQ(selector.selected_slot(), size_t{0});
}

RODAK_TEST("Selection rejects slow bias without hiding ADC overload or changing playback hold") {
    VoiceMicSelector selector;
    auto tdm = Read(10, 2200, 10);
    for (size_t i = 0; i < 320; ++i) {
        tdm[i * 4] = static_cast<int16_t>(14000 * std::sin(i * 6.283185307179586 / 320));
    }
    Feed(selector, tdm, 1);
    RODAK_CHECK(selector.needs_adc_headroom());
    RODAK_CHECK(selector.playback_hold());
    RODAK_CHECK_EQ(selector.selected_slot(), size_t{2});
}

RODAK_TEST("mic selector switches to the louder microphone without playback") {
    VoiceMicSelector selector;
    RODAK_CHECK_EQ(selector.selected_mic(), 2);
    RODAK_CHECK_EQ(selector.selected_slot(), size_t{2});
    Feed(selector, Read(1000, 0, 50), 10);
    RODAK_CHECK_EQ(selector.selected_mic(), 1);
    RODAK_CHECK_EQ(selector.selected_slot(), size_t{0});
}

RODAK_TEST("loud loopback requests ADC headroom until a full second without playback") {
    VoiceMicSelector selector;
    auto tdm = Read(30000, 100, 30000);
    for (size_t i = 0; i < 3; ++i) tdm[4 * i + 1] = -32768;
    Feed(selector, tdm, 1);
    RODAK_CHECK_FALSE(selector.needs_adc_headroom());
    tdm[13] = 24576;
    Feed(selector, tdm, 1);
    RODAK_CHECK(selector.needs_adc_headroom());
    Feed(selector, Read(100, 2000, 100), 60);
    RODAK_CHECK(selector.needs_adc_headroom());
    Feed(selector, Read(100, 0, 100), 49);
    RODAK_CHECK(selector.needs_adc_headroom());
    Feed(selector, Read(100, 0, 100), 1);
    RODAK_CHECK_FALSE(selector.needs_adc_headroom());
    Feed(selector, tdm, 1);
    selector.ResetSession();
    RODAK_CHECK_FALSE(selector.needs_adc_headroom());
}

RODAK_TEST("mic selector keeps the microphone while the speaker reference is active") {
    VoiceMicSelector selector;
    // Speaker echo reaches MIC1 louder than MIC2; switching would reset the AEC echo path.
    Feed(selector, Read(1000, 2000, 50), 20);
    RODAK_CHECK(selector.playback_hold());
    RODAK_CHECK_EQ(selector.selected_mic(), 2);
}

RODAK_TEST("mic selector holds through the echo tail then may switch again") {
    VoiceMicSelector selector;
    Feed(selector, Read(1000, 2000, 50), 5);
    // 1 s of hold after the reference goes quiet: 49 more reads still hold.
    Feed(selector, Read(1000, 0, 50), 49);
    RODAK_CHECK(selector.playback_hold());
    RODAK_CHECK_EQ(selector.selected_mic(), 2);
    Feed(selector, Read(1000, 0, 50), 1);
    RODAK_CHECK_FALSE(selector.playback_hold());
    Feed(selector, Read(1000, 0, 50), 10);
    RODAK_CHECK_EQ(selector.selected_mic(), 1);
}

RODAK_TEST("mic selector treats a reference below -60 dBFS as no playback") {
    VoiceMicSelector selector;
    Feed(selector, Read(1000, 31, 50), 10);
    RODAK_CHECK_FALSE(selector.playback_hold());
    RODAK_CHECK_EQ(selector.selected_mic(), 1);
}

RODAK_TEST("mic selector does not lock onto quieter mic during speech ramp-up") {
    VoiceMicSelector selector;
    // First block crosses kSpeechLockPower (27,000 > 25,000) on MIC1 while MIC2 is silent,
    // and even when MIC2 has slight voice below 2x MIC1 during onset, MIC2 must not lock.
    Feed(selector, Read(300, 0, 0), 1);
    Feed(selector, Read(900, 0, 100), 4);
    RODAK_CHECK_EQ(selector.selected_mic(), 1);

    selector.Reset();
    Feed(selector, Read(240, 0, 180), 1);
    Feed(selector, Read(900, 0, 180), 5);
    RODAK_CHECK_EQ(selector.selected_mic(), 1);
}

RODAK_TEST("mic selector switches on softer far-field speech but ignores ambient noise") {
    VoiceMicSelector selector;
    Feed(selector, Read(40, 0, 10), 10);
    RODAK_CHECK_EQ(selector.selected_mic(), 2);

    Feed(selector, Read(200, 0, 50), 6);
    RODAK_CHECK_EQ(selector.selected_mic(), 1);
}

RODAK_TEST("mic selector removes DC offset from reference hold and speech power") {
    VoiceMicSelector selector;
    Feed(selector, Read(0, 0, 0, 600), 10);
    RODAK_CHECK_FALSE(selector.playback_hold());
    RODAK_CHECK_EQ(selector.selected_mic(), 2);

    Feed(selector, Read(400, 0, 50, 600), 6);
    RODAK_CHECK_EQ(selector.selected_mic(), 1);
}

RODAK_TEST("mic selector ResetSession clears hold and lock while keeping chosen mic") {
    VoiceMicSelector selector;
    Feed(selector, Read(600, 0, 50), 6);
    RODAK_CHECK_EQ(selector.selected_mic(), 1);
    Feed(selector, Read(100, 2000, 600), 3);
    RODAK_CHECK(selector.playback_hold());

    selector.ResetSession();
    RODAK_CHECK_FALSE(selector.playback_hold());
    RODAK_CHECK_EQ(selector.selected_mic(), 1);
    Feed(selector, Read(50, 0, 600), 5);
    RODAK_CHECK_EQ(selector.selected_mic(), 2);
}

RODAK_TEST("mic selector shares main-mic overload headroom with conversation but ignores shouting during quiet reference") {
    VoiceMicSelector selector;
    // Loud human speech (±30,500) during quiet playback (reference = ±500, below 1024 RMS)
    // holds microphone selection during playback but must NOT enter ADC headroom.
    Feed(selector, Read(30500, 500, 200), 4);
    RODAK_CHECK(selector.playback_hold());
    RODAK_CHECK_FALSE(selector.needs_adc_headroom());
    RODAK_CHECK_EQ(selector.wake_gain_reduction_db(), 0);

    // Sustained strong playback (reference = ±2500, still below 0 dB MIC3 threshold 8720)
    // where MIC1 saturates (±30,500) enters 30 -> 24 dB headroom for both conversation & wake.
    auto overload = Read(1000, 2500, 1000);
    overload[0] = 30500;
    overload[4] = -30500;
    selector.Update(overload.data(), overload.size() / 4, 8720);
    RODAK_CHECK(selector.needs_adc_headroom());
    RODAK_CHECK_EQ(selector.wake_gain_reduction_db(), 6);

    // During the 1,024-sample (64 ms) RX DMA settling window, old-gain peaks do not step to 12 dB.
    for (int i = 0; i < 4; ++i) {
        selector.Update(overload.data(), overload.size() / 4, 8720);
    }
    RODAK_CHECK_EQ(selector.wake_gain_reduction_db(), 6);
    selector.Update(overload.data(), overload.size() / 4, 8720);
    RODAK_CHECK_EQ(selector.wake_gain_reduction_db(), 12);

    // Echo tail (reference = 0) with loud human speech never steps down further, and 1 s clears all.
    selector.ResetSession();
    Feed(selector, Read(500, 2500, 500), 1);
    Feed(selector, Read(31000, 0, 31000), 5);
    RODAK_CHECK(selector.playback_hold());
    RODAK_CHECK_FALSE(selector.needs_adc_headroom());
    RODAK_CHECK_EQ(selector.wake_gain_reduction_db(), 0);

    // Sustained loud main-mic RMS (>=24e6, e.g. 5,200 square-wave = 2.7e7) under strong reference
    // enters 24 dB headroom even before individual peaks cross 30,000, without stepping to 18 dB.
    selector.ResetSession();
    Feed(selector, Read(5200, 2500, 5200), 6);
    RODAK_CHECK(selector.needs_adc_headroom());
    RODAK_CHECK_EQ(selector.wake_gain_reduction_db(), 6);
}
