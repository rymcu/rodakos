#include "test_framework.h"

#include "phone_os/audio_output_service.h"
#include "phone_os/audio_service.h"
#include "phone_os/wake_echo_onset.h"
#include "rodakos_adapters/audio_codec_output.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <thread>
#include <vector>

#include <esp_codec_dev.h>
#include <esp_heap_caps.h>

namespace {
using fake_codec::fail_volume_write;
using fake_codec::volume_writes;
int& codec_volume = fake_codec::volume;
int Codec(int volume) { return rodakos::AudioCodecVolumeForUserVolume(volume); }

void ResetCodec() {
    fake_codec::Reset();
}
}  // namespace

RODAK_TEST("Audio output keeps the last accepted volume when the codec rejects a write") {
    ResetCodec();
    rodakos::AudioOutputService output;
    RODAK_CHECK(output.OpenForOwner("test", 16000, 1, 16));
    RODAK_CHECK_EQ(output.volume(), 60);
    fail_volume_write = true;
    RODAK_CHECK_FALSE(output.SetVolume(35));
    RODAK_CHECK_EQ(output.volume(), 60);
    RODAK_CHECK_EQ(codec_volume, Codec(60));
    RODAK_CHECK(output.IsOpenForOwner("test"));
}

RODAK_TEST("Audio output can retry after a rejected volume without losing its owner") {
    ResetCodec();
    rodakos::AudioOutputService output;
    RODAK_CHECK(output.OpenForOwner("test", 16000, 1, 16));
    RODAK_CHECK(output.SetVolume(20));
    fail_volume_write = true;
    RODAK_CHECK_FALSE(output.SetVolume(90));
    RODAK_CHECK_EQ(output.volume(), 20);
    fail_volume_write = false;
    RODAK_CHECK(output.SetVolume(90));
    RODAK_CHECK_EQ(output.volume(), 90);
    RODAK_CHECK_EQ(codec_volume, Codec(90));
}

RODAK_TEST("Audio output retains closed-codec volume as a setting for the next open") {
    ResetCodec();
    rodakos::AudioOutputService output;
    RODAK_CHECK(output.SetVolume(27));
    RODAK_CHECK_EQ(output.volume(), 27);
    RODAK_CHECK_EQ(volume_writes, 0);
    RODAK_CHECK_EQ(fake_codec::initializations, 0);
    RODAK_CHECK_EQ(fake_codec::opens, 0);
    RODAK_CHECK(output.OpenForOwner("test", 16000, 1, 16));
    RODAK_CHECK_EQ(codec_volume, Codec(27));
}

RODAK_TEST("Exclusive focus rejects other opens without warming a temporary DAC reservation") {
    ResetCodec();
    rodakos::AudioOutputService output;
    RODAK_CHECK(output.ReserveOwner("assistant"));
    RODAK_CHECK_FALSE(output.OpenForOwner("tone", 16000, 1, 16));
    RODAK_CHECK_EQ(fake_codec::initializations, 0);
    RODAK_CHECK(output.ReserveOwner("assistant", true));
    RODAK_CHECK(output.OpenForOwner("assistant", 16000, 1, 16));
    RODAK_CHECK(output.ReserveOwner("assistant", true));
    RODAK_CHECK_FALSE(output.ReserveOwner("music"));
    output.CloseForOwner("tone");
    RODAK_CHECK(output.IsOpenForOwner("assistant"));
    output.CloseForOwner("assistant");
    output.CloseForOwner("assistant");
    RODAK_CHECK_FALSE(output.IsReady());
    RODAK_CHECK_EQ(fake_codec::deinitializations, 1);
    RODAK_CHECK(output.OpenForOwner("music", 16000, 1, 16));
    output.CloseForOwner("music");
    RODAK_CHECK(output.IsReady());
}

RODAK_TEST("A temporary open failure restores the DAC and keeps retries under exclusive focus") {
    ResetCodec();
    rodakos::AudioOutputService output;
    RODAK_CHECK(output.ReserveOwner("assistant", true));
    fail_volume_write = true;
    RODAK_CHECK_FALSE(output.OpenForOwner("assistant", 16000, 1, 16));
    RODAK_CHECK_FALSE(output.IsReady());
    RODAK_CHECK_FALSE(output.OpenForOwner("other", 16000, 1, 16));
    RODAK_CHECK_EQ(fake_codec::initializations, 1);
    fail_volume_write = false;
    RODAK_CHECK(output.OpenForOwner("assistant", 16000, 1, 16));
    output.CloseForOwner("assistant");
    RODAK_CHECK_FALSE(output.IsReady());
    RODAK_CHECK_EQ(fake_codec::deinitializations, 2);
    RODAK_CHECK(output.ReserveOwner("other"));
}

RODAK_TEST("Playback cannot cache the DAC initialized by a temporary cold reservation") {
    ResetCodec();
    rodakos::AudioOutputService output;
    rodakos::AudioService audio(output);
    RODAK_CHECK(output.ReserveOwner("assistant", true));
    RODAK_CHECK_FALSE(audio.Init());
    RODAK_CHECK_EQ(fake_codec::initializations, 0);
    RODAK_CHECK(output.OpenForOwner("assistant", 16000, 1, 16));
    RODAK_CHECK_FALSE(audio.Init());
    output.CloseForOwner("assistant");
    RODAK_CHECK_FALSE(output.IsReady());
    RODAK_CHECK(audio.Init());
    RODAK_CHECK(output.IsReady());
}

RODAK_TEST("Temporary playback on a ready DAC releases only its own frame buffer") {
    ResetCodec();
    rodakos::AudioOutputService output;
    RODAK_CHECK(output.Init());
    RODAK_CHECK(output.ReserveOwner("assistant", true));
    RODAK_CHECK(output.OpenForOwner("assistant", 16000, 1, 16));
    RODAK_CHECK(output.ReserveOwner("assistant", true));
    output.CloseForOwner("assistant");
    RODAK_CHECK(output.IsReady());
    RODAK_CHECK_EQ(fake_codec::deinitializations, 0);
    fake_heap_allocations_until_failure = 0;
    const bool reused_buffer = output.OpenForOwner("music", 16000, 1, 16);
    fake_heap_allocations_until_failure = -1;
    RODAK_CHECK_FALSE(reused_buffer);
}

RODAK_TEST("A regular reservation supersedes temporary cleanup and leaves the buffer reusable") {
    ResetCodec();
    rodakos::AudioOutputService output;
    RODAK_CHECK(output.ReserveOwner("assistant", true));
    RODAK_CHECK(output.OpenForOwner("assistant", 16000, 1, 16));
    RODAK_CHECK(output.ReserveOwner("assistant"));
    output.CloseForOwner("assistant");
    RODAK_CHECK(output.IsReady());
    RODAK_CHECK(output.ReserveOwner("diag", true));
    RODAK_CHECK(output.OpenForOwner("diag", 16000, 1, 16));
    output.CloseForOwner("diag");
    fake_heap_allocations_until_failure = 0;
    const bool reused_buffer = output.OpenForOwner("music", 16000, 1, 16);
    fake_heap_allocations_until_failure = -1;
    RODAK_CHECK(reused_buffer);
    RODAK_CHECK_EQ(fake_codec::initializations, 1);
}

RODAK_TEST("Audio output only commits a clamped volume after the open codec accepts it") {
    ResetCodec();
    rodakos::AudioOutputService output;
    RODAK_CHECK(output.OpenForOwner("test", 16000, 1, 16));
    RODAK_CHECK(output.SetVolume(150));
    RODAK_CHECK_EQ(output.volume(), 100);
    fail_volume_write = true;
    RODAK_CHECK_FALSE(output.SetVolume(-10));
    RODAK_CHECK_EQ(output.volume(), 100);
    fail_volume_write = false;
    RODAK_CHECK(output.SetVolume(-10));
    RODAK_CHECK_EQ(output.volume(), 0);
    RODAK_CHECK_EQ(codec_volume, Codec(0));
}

RODAK_TEST("Initial codec volume failure closes the codec and releases the output owner") {
    ResetCodec();
    rodakos::AudioOutputService output;
    RODAK_CHECK(output.SetVolume(27));
    RODAK_CHECK(output.ReserveOwner("first"));
    fail_volume_write = true;
    RODAK_CHECK_FALSE(output.OpenForOwner("first", 16000, 1, 16));
    RODAK_CHECK_FALSE(output.IsOpen());
    RODAK_CHECK_FALSE(fake_codec::open);
    RODAK_CHECK_EQ(fake_codec::closes, 1);
    RODAK_CHECK_EQ(fake_codec::deinitializations, 0);
    RODAK_CHECK_EQ(output.volume(), 27);
    fail_volume_write = false;
    RODAK_CHECK(output.OpenForOwner("retry", 16000, 1, 16));
    RODAK_CHECK(output.IsOpenForOwner("retry"));
    RODAK_CHECK_EQ(fake_codec::opens, 2);
    RODAK_CHECK_EQ(fake_codec::initializations, 1);
    RODAK_CHECK_EQ(codec_volume, Codec(27));
}

RODAK_TEST("A same-format volume failure preserves the existing open codec and owner") {
    ResetCodec();
    rodakos::AudioOutputService output;
    RODAK_CHECK(output.OpenForOwner("first", 16000, 1, 16));
    fail_volume_write = true;
    RODAK_CHECK_FALSE(output.OpenForOwner("first", 16000, 1, 16));
    RODAK_CHECK(output.IsOpenForOwner("first"));
    RODAK_CHECK_FALSE(output.ReserveOwner("other"));
    RODAK_CHECK_EQ(fake_codec::opens, 1);
    RODAK_CHECK_EQ(fake_codec::closes, 0);
    RODAK_CHECK_EQ(output.volume(), 60);
    fail_volume_write = false;
    RODAK_CHECK(output.OpenForOwner("first", 16000, 1, 16));
    RODAK_CHECK_EQ(fake_codec::opens, 1);
}

RODAK_TEST("A format-change volume failure closes the newly opened codec and permits retry") {
    ResetCodec();
    rodakos::AudioOutputService output;
    RODAK_CHECK(output.OpenForOwner("first", 16000, 1, 16));
    fail_volume_write = true;
    RODAK_CHECK_FALSE(output.OpenForOwner("first", 48000, 2, 16));
    RODAK_CHECK_FALSE(output.IsOpen());
    RODAK_CHECK_EQ(fake_codec::closes, 2);
    fail_volume_write = false;
    RODAK_CHECK(output.OpenForOwner("retry", 48000, 2, 16));
    RODAK_CHECK_EQ(fake_codec::opens, 3);
}

RODAK_TEST("Audio service keeps playback and UI volumes when the codec rejects a write") {
    ResetCodec();
    rodakos::AudioOutputService output;
    rodakos::AudioService audio(output);
    RODAK_CHECK(output.OpenForOwner("audio-playback", 16000, 1, 16));
    RODAK_CHECK(audio.SetVolume(20));
    fail_volume_write = true;
    RODAK_CHECK_FALSE(audio.SetVolume(90));
    RODAK_CHECK_EQ(audio.volume(), 20);
    RODAK_CHECK_EQ(audio.GetState().volume, 20);
    RODAK_CHECK_EQ(output.volume(), 20);
    RODAK_CHECK_EQ(codec_volume, Codec(20));
    fail_volume_write = false;
    RODAK_CHECK(audio.SetVolume(90));
    RODAK_CHECK_EQ(audio.volume(), 90);
    RODAK_CHECK_EQ(audio.GetState().volume, 90);
    RODAK_CHECK_EQ(output.volume(), 90);
    RODAK_CHECK_EQ(codec_volume, Codec(90));
}

RODAK_TEST("Audio service accepts clamped configuration without opening the codec") {
    ResetCodec();
    rodakos::AudioOutputService output;
    rodakos::AudioService audio(output);
    RODAK_CHECK(audio.SetVolume(150));
    RODAK_CHECK_EQ(audio.volume(), 100);
    RODAK_CHECK_EQ(audio.GetState().volume, 100);
    RODAK_CHECK_EQ(output.volume(), 100);
    RODAK_CHECK_EQ(fake_codec::initializations, 0);
    RODAK_CHECK_EQ(fake_codec::opens, 0);
    RODAK_CHECK_EQ(volume_writes, 0);
    RODAK_CHECK(output.OpenForOwner("audio-playback", 16000, 1, 16));
    RODAK_CHECK_EQ(codec_volume, Codec(100));
    fail_volume_write = true;
    RODAK_CHECK_FALSE(audio.SetVolume(-10));
    RODAK_CHECK_EQ(audio.GetState().volume, 100);
    fail_volume_write = false;
    RODAK_CHECK(audio.SetVolume(-10));
    RODAK_CHECK_EQ(audio.volume(), 0);
    RODAK_CHECK_EQ(audio.GetState().volume, 0);
    RODAK_CHECK_EQ(output.volume(), 0);
    RODAK_CHECK_EQ(codec_volume, Codec(0));
}

RODAK_TEST("Volume receipts distinguish deferred configuration from a codec API application") {
    ResetCodec();
    rodakos::AudioOutputService output;
    const auto configured = output.ApplyVolume(rodakos::AudioVolumeOperation::kSet, 27);
    RODAK_CHECK(configured.accepted);
    RODAK_CHECK_EQ(configured.previous_volume, 60);
    RODAK_CHECK_EQ(configured.volume, 27);
    RODAK_CHECK_EQ(configured.configuration_revision, 1U);
    RODAK_CHECK(configured.application == rodakos::AudioVolumeApplication::kDeferred);
    RODAK_CHECK_EQ(fake_codec::initializations, 0);
    RODAK_CHECK_EQ(fake_codec::opens, 0);
    RODAK_CHECK_EQ(volume_writes, 0);

    RODAK_CHECK(output.OpenForOwner("test", 16000, 1, 16));
    RODAK_CHECK_EQ(codec_volume, Codec(27));
    const auto applied = output.ApplyVolume(rodakos::AudioVolumeOperation::kUp, 3);
    RODAK_CHECK(applied.accepted);
    RODAK_CHECK_EQ(applied.previous_volume, 27);
    RODAK_CHECK_EQ(applied.volume, 30);
    RODAK_CHECK_EQ(applied.configuration_revision, 2U);
    RODAK_CHECK(applied.application == rodakos::AudioVolumeApplication::kCodecApplied);
    RODAK_CHECK_EQ(codec_volume, Codec(30));

    output.CloseForOwner("test");
    const auto deferred = output.ApplyVolume(rodakos::AudioVolumeOperation::kDown, 10);
    RODAK_CHECK(deferred.accepted);
    RODAK_CHECK_EQ(deferred.volume, 20);
    RODAK_CHECK_EQ(deferred.configuration_revision, 3U);
    RODAK_CHECK(deferred.application == rodakos::AudioVolumeApplication::kDeferred);
    RODAK_CHECK_EQ(volume_writes, 2);
}

RODAK_TEST("Rejected volume writes retain their configuration revision and permit a new attempt") {
    ResetCodec();
    rodakos::AudioOutputService output;
    RODAK_CHECK(output.SetVolume(31));
    RODAK_CHECK(output.OpenForOwner("test", 16000, 1, 16));
    fail_volume_write = true;
    const auto failed = output.ApplyVolume(rodakos::AudioVolumeOperation::kUp, 10);
    RODAK_CHECK_FALSE(failed.accepted);
    RODAK_CHECK_EQ(failed.previous_volume, 31);
    RODAK_CHECK_EQ(failed.volume, 31);
    RODAK_CHECK_EQ(failed.configuration_revision, 1U);
    RODAK_CHECK(failed.application == rodakos::AudioVolumeApplication::kUnverified);
    RODAK_CHECK_EQ(output.volume(), 31);
    fail_volume_write = false;
    const auto retry = output.ApplyVolume(rodakos::AudioVolumeOperation::kUp, 10);
    RODAK_CHECK(retry.accepted);
    RODAK_CHECK_EQ(retry.previous_volume, 31);
    RODAK_CHECK_EQ(retry.volume, 41);
    RODAK_CHECK_EQ(retry.configuration_revision, 2U);
}

RODAK_TEST("Strict volume application rejects invalid values without touching the codec") {
    ResetCodec();
    rodakos::AudioOutputService output;
    RODAK_CHECK(output.SetVolume(25));
    RODAK_CHECK(output.OpenForOwner("test", 16000, 1, 16));
    const int writes_before = volume_writes;
    for (const auto operation : {rodakos::AudioVolumeOperation::kSet,
                                 rodakos::AudioVolumeOperation::kUp,
                                 rodakos::AudioVolumeOperation::kDown}) {
        for (const int invalid : {-1, 101, std::numeric_limits<int>::min(),
                                  std::numeric_limits<int>::max()}) {
            const auto result = output.ApplyVolume(operation, invalid);
            RODAK_CHECK_FALSE(result.accepted);
            RODAK_CHECK_EQ(result.volume, 25);
            RODAK_CHECK_EQ(result.configuration_revision, 1U);
            RODAK_CHECK(result.application == rodakos::AudioVolumeApplication::kUnverified);
        }
    }
    RODAK_CHECK_FALSE(output.ApplyVolume(rodakos::AudioVolumeOperation::kUp, 0).accepted);
    RODAK_CHECK_FALSE(output.ApplyVolume(rodakos::AudioVolumeOperation::kDown, 0).accepted);
    RODAK_CHECK_EQ(volume_writes, writes_before);
    RODAK_CHECK_EQ(output.volume(), 25);
}

RODAK_TEST("Relative volume saturates at each boundary and records every accepted request") {
    ResetCodec();
    rodakos::AudioOutputService output;
    const auto maximum = output.ApplyVolume(rodakos::AudioVolumeOperation::kUp, 100);
    RODAK_CHECK(maximum.accepted);
    RODAK_CHECK_EQ(maximum.previous_volume, 60);
    RODAK_CHECK_EQ(maximum.volume, 100);
    const auto same_maximum = output.ApplyVolume(rodakos::AudioVolumeOperation::kUp, 1);
    RODAK_CHECK_EQ(same_maximum.previous_volume, 100);
    RODAK_CHECK_EQ(same_maximum.volume, 100);
    RODAK_CHECK_EQ(same_maximum.configuration_revision, 2U);
    const auto minimum = output.ApplyVolume(rodakos::AudioVolumeOperation::kDown, 100);
    RODAK_CHECK_EQ(minimum.volume, 0);
    const auto same_minimum = output.ApplyVolume(rodakos::AudioVolumeOperation::kDown, 1);
    RODAK_CHECK_EQ(same_minimum.previous_volume, 0);
    RODAK_CHECK_EQ(same_minimum.volume, 0);
    RODAK_CHECK_EQ(same_minimum.configuration_revision, 4U);
}

RODAK_TEST("Concurrent relative volume requests have one ordered configuration history") {
    ResetCodec();
    rodakos::AudioOutputService output;
    RODAK_CHECK(output.SetVolume(0));
    constexpr size_t count = 32;
    std::vector<rodakos::AudioVolumeResult> results(count);
    std::vector<std::thread> workers;
    std::atomic<size_t> ready{0};
    std::atomic<bool> start{false};
    for (size_t index = 0; index < count; ++index) {
        workers.emplace_back([&, index]() {
            ++ready;
            while (!start.load()) std::this_thread::yield();
            results[index] = output.ApplyVolume(rodakos::AudioVolumeOperation::kUp, 1);
        });
    }
    while (ready.load() != count) std::this_thread::yield();
    start.store(true);
    for (auto& worker : workers) worker.join();
    std::sort(results.begin(), results.end(), [](const auto& first, const auto& second) {
        return first.configuration_revision < second.configuration_revision;
    });
    for (size_t index = 0; index < count; ++index) {
        RODAK_CHECK(results[index].accepted);
        RODAK_CHECK_EQ(results[index].previous_volume, static_cast<int>(index));
        RODAK_CHECK_EQ(results[index].volume, static_cast<int>(index + 1));
        RODAK_CHECK_EQ(results[index].configuration_revision, static_cast<uint32_t>(index + 2));
        RODAK_CHECK(results[index].application == rodakos::AudioVolumeApplication::kDeferred);
    }
    RODAK_CHECK_EQ(output.volume(), static_cast<int>(count));
    RODAK_CHECK_EQ(volume_writes, 0);
}

RODAK_TEST("Playback and UI read externally changed volume across initialization and reopen") {
    ResetCodec();
    rodakos::AudioOutputService output;
    rodakos::AudioService audio(output);
    RODAK_CHECK(audio.SetVolume(12));
    RODAK_CHECK(output.ApplyVolume(rodakos::AudioVolumeOperation::kSet, 47).accepted);
    RODAK_CHECK_EQ(audio.volume(), 47);
    RODAK_CHECK_EQ(audio.GetState().volume, 47);
    RODAK_CHECK(audio.Init());
    RODAK_CHECK_EQ(audio.GetState().volume, 47);
    RODAK_CHECK(output.OpenForOwner("audio-playback", 16000, 1, 16));
    RODAK_CHECK_EQ(codec_volume, Codec(47));
    RODAK_CHECK(output.ApplyVolume(rodakos::AudioVolumeOperation::kDown, 7).accepted);
    RODAK_CHECK_EQ(audio.volume(), 40);
    RODAK_CHECK_EQ(audio.GetState().volume, 40);
    fail_volume_write = true;
    RODAK_CHECK_FALSE(output.ApplyVolume(rodakos::AudioVolumeOperation::kSet, 80).accepted);
    RODAK_CHECK_EQ(audio.GetState().volume, 40);
    fail_volume_write = false;
    RODAK_CHECK(audio.ReleasePlaybackHardware());
    RODAK_CHECK(output.OpenForOwner("audio-playback", 16000, 1, 16));
    RODAK_CHECK_EQ(codec_volume, Codec(40));
    RODAK_CHECK_EQ(audio.GetState().volume, 40);
}

RODAK_TEST("Legacy clamped setters share the same revision stream as strict operations") {
    ResetCodec();
    rodakos::AudioOutputService output;
    rodakos::AudioService audio(output);
    RODAK_CHECK(audio.SetVolume(150));
    const auto decreased = output.ApplyVolume(rodakos::AudioVolumeOperation::kDown, 10);
    RODAK_CHECK_EQ(decreased.previous_volume, 100);
    RODAK_CHECK_EQ(decreased.volume, 90);
    RODAK_CHECK_EQ(decreased.configuration_revision, 2U);
    RODAK_CHECK_EQ(audio.GetState().volume, 90);
    RODAK_CHECK(audio.SetVolume(-10));
    const auto increased = output.ApplyVolume(rodakos::AudioVolumeOperation::kUp, 10);
    RODAK_CHECK_EQ(increased.previous_volume, 0);
    RODAK_CHECK_EQ(increased.volume, 10);
    RODAK_CHECK_EQ(increased.configuration_revision, 4U);
}

RODAK_TEST("Volume mapping lifts mid-range output but keeps 0 muted and 100 at full scale") {
    // esp_codec_dev's default curve is linear -50..0 dB over 1..100, so codec volume v is
    // -50 + v / 2 dB. The project curve is 1 -> -40 dB, 50 -> -12 dB, 100 -> 0 dB.
    RODAK_CHECK_EQ(Codec(0), 0);
    RODAK_CHECK_EQ(Codec(-5), 0);
    RODAK_CHECK_EQ(Codec(1), 20);
    RODAK_CHECK_EQ(Codec(50), 76);
    RODAK_CHECK_EQ(Codec(60), 81);
    RODAK_CHECK_EQ(Codec(100), 100);
    RODAK_CHECK_EQ(Codec(150), 100);
    // The old linear mapping wrote the user volume unchanged; 60 meant -20 dB.
    RODAK_CHECK(-50.0f + Codec(60) / 2.0f > -20.0f);
    for (int volume = 2; volume <= 100; ++volume) {
        RODAK_CHECK(Codec(volume) >= Codec(volume - 1));
        RODAK_CHECK(Codec(volume) >= 1);
    }
}

RODAK_TEST("Audio output writes the mapped codec volume on open and on change") {
    ResetCodec();
    rodakos::AudioOutputService output;
    RODAK_CHECK(output.OpenForOwner("test", 16000, 1, 16));
    RODAK_CHECK_EQ(output.volume(), 60);
    RODAK_CHECK_EQ(codec_volume, 81);
    RODAK_CHECK(output.SetVolume(0));
    RODAK_CHECK_EQ(output.volume(), 0);
    RODAK_CHECK_EQ(codec_volume, 0);
    RODAK_CHECK(output.SetVolume(100));
    RODAK_CHECK_EQ(codec_volume, 100);
}

RODAK_TEST("Playback opens the capture-shaped I2S frame for every source format") {
    // Capture's 4x16-bit frame sizes the shared I2S0 TX DMA ring. Any other playback frame makes
    // IDF free and regrow that ring in internal RAM on the next capture open.
    const struct {
        uint32_t sample_rate;
        uint16_t channels;
    } formats[] = {{16000, 1}, {24000, 1}, {44100, 2}, {48000, 2}};
    for (const auto& format : formats) {
        ResetCodec();
        rodakos::AudioOutputService output;
        RODAK_CHECK(output.OpenForOwner("test", format.sample_rate, format.channels, 16));
        RODAK_CHECK_EQ(static_cast<int>(fake_codec::format.channel), 4);
        RODAK_CHECK_EQ(static_cast<int>(fake_codec::format.bits_per_sample), 16);
        RODAK_CHECK_EQ(static_cast<int>(fake_codec::format.channel_mask), 0x3);
        RODAK_CHECK_EQ(fake_codec::format.sample_rate, format.sample_rate);
    }
}

RODAK_TEST("Playback expands each source frame into both halves of the two 32-bit slots") {
    ResetCodec();
    rodakos::AudioOutputService output;
    RODAK_CHECK(output.OpenForOwner("mono", 16000, 1, 16));
    const int16_t mono[] = {100, -200, 32767};
    RODAK_CHECK(output.WriteForOwner("mono", mono, sizeof(mono)));
    const std::vector<int16_t> mono_frames = {
        100, 100, 100, 100, -200, -200, -200, -200, 32767, 32767, 32767, 32767};
    RODAK_CHECK(fake_codec::written == mono_frames);
    output.CloseForOwner("mono");

    fake_codec::written.clear();
    RODAK_CHECK(output.OpenForOwner("stereo", 48000, 2, 16));
    // A trailing half frame is dropped instead of shifting later channels.
    const int16_t stereo[] = {1, 2, -3, 4, 5};
    RODAK_CHECK(output.WriteForOwner("stereo", stereo, sizeof(stereo)));
    const std::vector<int16_t> stereo_frames = {1, 1, 2, 2, -3, -3, 4, 4};
    RODAK_CHECK(fake_codec::written == stereo_frames);
}

RODAK_TEST("Playback splits long writes into whole frames without losing samples") {
    ResetCodec();
    rodakos::AudioOutputService output;
    RODAK_CHECK(output.OpenForOwner("test", 16000, 1, 16));
    std::vector<int16_t> pcm(2049);
    for (size_t i = 0; i < pcm.size(); ++i) {
        pcm[i] = static_cast<int16_t>(i);
    }
    RODAK_CHECK(output.WriteForOwner("test", pcm.data(), static_cast<int>(pcm.size() * sizeof(int16_t))));
    RODAK_CHECK_EQ(fake_codec::written.size(), pcm.size() * 4);
    for (size_t i = 0; i < pcm.size(); ++i) {
        RODAK_CHECK_EQ(fake_codec::written[i * 4], pcm[i]);
        RODAK_CHECK_EQ(fake_codec::written[i * 4 + 3], pcm[i]);
    }
}

RODAK_TEST("Playback rejects formats the fixed codec frame cannot carry") {
    ResetCodec();
    rodakos::AudioOutputService output;
    RODAK_CHECK_FALSE(output.OpenForOwner("test", 16000, 1, 24));
    RODAK_CHECK_FALSE(output.OpenForOwner("test", 16000, 4, 16));
    RODAK_CHECK_FALSE(output.IsOpen());
    RODAK_CHECK_EQ(fake_codec::opens, 0);
    RODAK_CHECK(output.OpenForOwner("test", 16000, 1, 16));
    RODAK_CHECK(output.IsOpen());
    output.CloseForOwner("test");
    RODAK_CHECK_FALSE(output.IsOpen());
}

RODAK_TEST("Owner volume ceiling skips redundant I2C writes, defers higher user volume, and resets on handoff") {
    ResetCodec();
    rodakos::AudioOutputService output;
    RODAK_CHECK_FALSE(output.LimitVolumeForOwner("diag", 12));
    RODAK_CHECK(output.SetVolume(60));
    RODAK_CHECK(output.OpenForOwner("diag", 16000, 1, 16));
    RODAK_CHECK_FALSE(output.LimitVolumeForOwner(nullptr, 12));
    RODAK_CHECK_FALSE(output.LimitVolumeForOwner("other", 12));
    RODAK_CHECK_FALSE(output.LimitVolumeForOwner("diag", -1));
    RODAK_CHECK_FALSE(output.LimitVolumeForOwner("diag", 101));
    RODAK_CHECK_EQ(codec_volume, Codec(60));

    // Ceilings >= user volume (60) do not change effective hardware volume -> 0 I2C writes.
    const int writes_after_open = volume_writes;
    RODAK_CHECK(output.LimitVolumeForOwner("diag", 88));
    RODAK_CHECK(output.LimitVolumeForOwner("diag", 63));
    RODAK_CHECK_EQ(volume_writes, writes_after_open);

    // Ducking to 12 writes once without changing user volume or revision.
    RODAK_CHECK(output.LimitVolumeForOwner("diag", 12));
    RODAK_CHECK_EQ(volume_writes, writes_after_open + 1);
    RODAK_CHECK_EQ(codec_volume, Codec(12));
    RODAK_CHECK_EQ(output.volume(), 60);

    // Concurrent user volume increase above active ceiling (60 -> 85) is accepted as deferred
    // without touching I2C, keeping speaker ducked at 12 until release.
    const auto deferred_up = output.ApplyVolume(rodakos::AudioVolumeOperation::kSet, 85);
    RODAK_CHECK(deferred_up.accepted);
    RODAK_CHECK_EQ(deferred_up.volume, 85);
    RODAK_CHECK(deferred_up.application == rodakos::AudioVolumeApplication::kDeferred);
    RODAK_CHECK_EQ(volume_writes, writes_after_open + 1);
    RODAK_CHECK_EQ(codec_volume, Codec(12));

    // Lowering user volume below active ceiling (85 -> 8) applies to codec immediately.
    const auto applied_down = output.ApplyVolume(rodakos::AudioVolumeOperation::kSet, 8);
    RODAK_CHECK(applied_down.accepted);
    RODAK_CHECK_EQ(applied_down.volume, 8);
    RODAK_CHECK(applied_down.application == rodakos::AudioVolumeApplication::kCodecApplied);
    RODAK_CHECK_EQ(codec_volume, Codec(8));

    // Releasing ceiling to 100 while user volume is 8 needs 0 I2C writes.
    const int writes_at_8 = volume_writes;
    RODAK_CHECK(output.LimitVolumeForOwner("diag", 100));
    RODAK_CHECK_EQ(volume_writes, writes_at_8);

    // Re-ducking to 2 while user volume is raised to 70, then closing WITHOUT restoring 100,
    // must atomically clear the ceiling so the next owner opens at 70 and old owner is fenced.
    RODAK_CHECK(output.LimitVolumeForOwner("diag", 2));
    RODAK_CHECK_EQ(codec_volume, Codec(2));
    RODAK_CHECK(output.ApplyVolume(rodakos::AudioVolumeOperation::kSet, 70).accepted);
    RODAK_CHECK_EQ(codec_volume, Codec(2));
    output.CloseForOwner("diag");
    RODAK_CHECK(output.OpenForOwner("assistant", 16000, 1, 16));
    RODAK_CHECK_EQ(codec_volume, Codec(70));
    RODAK_CHECK_FALSE(output.LimitVolumeForOwner("diag", 1));
    RODAK_CHECK_EQ(codec_volume, Codec(70));
}

RODAK_TEST("WakeEchoDuckController decouples attack, mid-release, and final-release I2C failures from PCM") {
    ResetCodec();
    rodakos::AudioOutputService output;
    RODAK_CHECK(output.SetVolume(100));
    RODAK_CHECK(output.OpenForOwner("wake-echo-diagnostic", 16000, 1, 16));
    rodakos::WakeEchoDuckController controller;
    const int16_t pcm_block[320] = {1234, -1234};
    size_t blocks_written = 0;

    auto run_block = [&](bool onset) {
        const auto step = controller.Step(onset, [&](int ceiling) {
            return output.LimitVolumeForOwner("wake-echo-diagnostic", ceiling);
        });
        RODAK_CHECK(output.WriteForOwner("wake-echo-diagnostic", pcm_block, sizeof(pcm_block)));
        ++blocks_written;
        return step;
    };

    // 1. Attack failure on onset block 0 marks attack_unapplied without dropping PCM, then
    //    succeeds on block 1 retry.
    fail_volume_write = true;
    const auto attack0 = run_block(true);
    RODAK_CHECK(attack0.triggered);
    RODAK_CHECK(attack0.control_failed);
    RODAK_CHECK(attack0.attack_unapplied);
    RODAK_CHECK_EQ(controller.unapplied_attack_windows(), 1U);
    RODAK_CHECK_EQ(codec_volume, Codec(100));

    fail_volume_write = false;
    const auto attack1 = run_block(false);
    RODAK_CHECK(attack1.ceiling_applied);
    RODAK_CHECK_EQ(attack1.applied_ceiling, 1);
    RODAK_CHECK_EQ(codec_volume, Codec(1));

    // Advance remaining 67 hold blocks (total 69 hold blocks).
    for (int i = 0; i < 67; ++i) {
        const auto hold = run_block(false);
        RODAK_CHECK_EQ(hold.target_ceiling, 1);
        RODAK_CHECK_FALSE(hold.control_failed);
    }

    // 2. Release ramp (8 blocks: 13, 25, 38, 50, 62, 75, 87, 100). Inject failure on step 6 (75):
    //    PCM continues and block 7 merges straight to 87 without retrying 75.
    for (int r = 1; r <= 5; ++r) {
        const auto rel = run_block(false);
        RODAK_CHECK(rel.ceiling_applied);
    }
    fail_volume_write = true;
    const auto rel_75 = run_block(false);
    RODAK_CHECK_EQ(rel_75.target_ceiling, 75);
    RODAK_CHECK(rel_75.control_failed);
    RODAK_CHECK_EQ(codec_volume, Codec(62));

    fail_volume_write = false;
    const auto rel_87 = run_block(false);
    RODAK_CHECK_EQ(rel_87.target_ceiling, 87);
    RODAK_CHECK(rel_87.ceiling_applied);
    RODAK_CHECK_EQ(codec_volume, Codec(87));

    // 3. Final release step (100) fails persistently: bounded to kMaxControlAttempts (4),
    //    increments restore_failures once, never drops PCM, and CloseForOwner clears ceiling.
    fail_volume_write = true;
    int attempts_before = volume_writes;
    bool saw_exhausted = false;
    for (int extra = 0; extra < 10; ++extra) {
        const auto rel_100 = run_block(false);
        RODAK_CHECK_EQ(rel_100.target_ceiling, 100);
        if (rel_100.restore_exhausted) {
            RODAK_CHECK_FALSE(saw_exhausted);
            saw_exhausted = true;
        }
    }
    RODAK_CHECK(saw_exhausted);
    RODAK_CHECK_EQ(volume_writes - attempts_before,
                   rodakos::WakeEchoDuckController::kMaxControlAttempts);
    RODAK_CHECK_EQ(controller.restore_failures(), 1U);
    RODAK_CHECK_EQ(fake_codec::written.size(), blocks_written * 320 * 4);

    output.CloseForOwner("wake-echo-diagnostic");
    fail_volume_write = false;
    RODAK_CHECK(output.OpenForOwner("next-owner", 16000, 1, 16));
    RODAK_CHECK_EQ(codec_volume, Codec(100));
}

RODAK_TEST("High-volume playback damps speaker resonance bands and soft-limits crest peaks while preserving <= 85 identity") {
    constexpr uint32_t kRate = 24000;
    constexpr size_t kFrames = 2400;
    constexpr double kTwoPi = 6.28318530717958647692;

    auto make_sine = [&](double freq_hz, double amplitude) {
        std::vector<int16_t> pcm(kFrames);
        for (size_t i = 0; i < kFrames; ++i) {
            const double v = amplitude * std::sin(kTwoPi * freq_hz * static_cast<double>(i) /
                                                  static_cast<double>(kRate));
            pcm[i] = static_cast<int16_t>(std::lround(v));
        }
        return pcm;
    };

    auto tail_rms = [](const std::vector<int16_t>& written_slots, size_t start_frame) {
        double sum_sq = 0.0;
        const size_t total_frames = written_slots.size() / 4;
        for (size_t i = start_frame; i < total_frames; ++i) {
            const double s = static_cast<double>(written_slots[i * 4]);
            sum_sq += s * s;
        }
        return std::sqrt(sum_sq / static_cast<double>(total_frames - start_frame));
    };

    // 1. Volume <= 85 is bit-exact identity passthrough.
    ResetCodec();
    rodakos::AudioOutputService output;
    RODAK_CHECK(output.SetVolume(85));
    RODAK_CHECK(output.OpenForOwner("tts", kRate, 1, 16));
    const int16_t raw_probe[] = {100, -200, 18000, -24000, 32767};
    RODAK_CHECK(output.WriteForOwner("tts", raw_probe, sizeof(raw_probe)));
    for (size_t i = 0; i < 5; ++i) {
        for (size_t slot = 0; slot < 4; ++slot) {
            RODAK_CHECK_EQ(fake_codec::written[i * 4 + slot], raw_probe[i]);
        }
    }

    // 2. Measure frequency-selective resonance damping below the limiter threshold (amp = 4000).
    auto measure_gain = [&](int volume, double freq_hz) {
        const auto tone = make_sine(freq_hz, 4000.0);
        double in_sq = 0.0;
        for (size_t i = kFrames / 2; i < kFrames; ++i) {
            const double s = static_cast<double>(tone[i]);
            in_sq += s * s;
        }
        const double in_rms = std::sqrt(in_sq / static_cast<double>(kFrames - kFrames / 2));

        fake_codec::written.clear();
        output.CloseForOwner("tts");
        RODAK_CHECK(output.SetVolume(volume));
        RODAK_CHECK(output.OpenForOwner("tts", kRate, 1, 16));
        RODAK_CHECK(output.WriteForOwner(
            "tts", tone.data(), static_cast<int>(tone.size() * sizeof(int16_t))));
        RODAK_CHECK_EQ(fake_codec::written.size(), tone.size() * 4);
        for (size_t i = 0; i < tone.size(); ++i) {
            RODAK_CHECK_EQ(fake_codec::written[i * 4], fake_codec::written[i * 4 + 1]);
            RODAK_CHECK_EQ(fake_codec::written[i * 4 + 2], fake_codec::written[i * 4 + 3]);
            RODAK_CHECK_EQ(fake_codec::written[i * 4], fake_codec::written[i * 4 + 2]);
        }
        return tail_rms(fake_codec::written, kFrames / 2) / in_rms;
    };

    const double g400_v100 = measure_gain(100, 400.0);
    const double g880_v100 = measure_gain(100, 880.0);
    const double g1650_v90 = measure_gain(90, 1650.0);
    const double g1650_v100 = measure_gain(100, 1650.0);

    // Speech low-frequency body (400 Hz -> ~0.92x at Vol 100) stays near unity, while the
    // cascaded 880 Hz (~0.42x at Vol 100) and 1650 Hz (~0.25x at Vol 100, ~0.56x at Vol 90)
    // resonance + high-shelf stages selectively damp the enclosure cavity peak.
    RODAK_CHECK(g400_v100 > 0.89 && g400_v100 <= 1.01);
    RODAK_CHECK(g880_v100 > 0.37 && g880_v100 < 0.49);
    RODAK_CHECK(g1650_v90 > 0.50 && g1650_v90 < 0.63);
    RODAK_CHECK(g1650_v100 > 0.20 && g1650_v100 < 0.31);
    RODAK_CHECK(g1650_v100 < g1650_v90);

    // 3. Smooth peak limiter compresses high-crest peaks at Vol 100 without clipping or frame loss.
    const auto crest = make_sine(400.0, 24000.0);
    fake_codec::written.clear();
    output.CloseForOwner("tts");
    RODAK_CHECK(output.SetVolume(100));
    RODAK_CHECK(output.OpenForOwner("tts", kRate, 1, 16));
    RODAK_CHECK(output.WriteForOwner(
        "tts", crest.data(), static_cast<int>(crest.size() * sizeof(int16_t))));
    int max_tail_abs = 0;
    for (size_t i = kFrames / 4; i < kFrames; ++i) {
        max_tail_abs = std::max(max_tail_abs, std::abs(static_cast<int>(fake_codec::written[i * 4])));
    }
    RODAK_CHECK(max_tail_abs > 6200 && max_tail_abs <= 12500);

    // 4. Lowering volume back to <= 85 mid-stream immediately restores bit-exact passthrough.
    fake_codec::written.clear();
    RODAK_CHECK(output.SetVolume(80));
    RODAK_CHECK(output.WriteForOwner("tts", raw_probe, sizeof(raw_probe)));
    for (size_t i = 0; i < 5; ++i) {
        RODAK_CHECK_EQ(fake_codec::written[i * 4], raw_probe[i]);
    }
}

RODAK_TEST("Limiter participation follows smoothstep above 85 and is unchanged at 90 and above") {
    for (int volume : {85, 86, 87, 88, 89, 90, 95, 100}) {
        ResetCodec();
        rodakos::AudioOutputService output;
        RODAK_CHECK(output.SetVolume(volume));
        RODAK_CHECK(output.OpenForOwner("music", 16000, 1, 16));
        // At DC all three EQ stages have unity gain. Only the limiter affects the plateau.
        constexpr double level = 24000;
        const std::vector<int16_t> pcm(1600, static_cast<int16_t>(level));
        RODAK_CHECK(output.WriteForOwner("music", pcm.data(),
                                         static_cast<int>(pcm.size() * sizeof(int16_t))));
        const double t = std::clamp((volume - 85) / 5.0, 0.0, 1.0);
        const double mix = t * t * (3.0 - 2.0 * t);
        const double threshold = 11200.0 - 5000.0 * (volume - 85) / 15.0;
        const double expected = level - mix * .80 * (level - threshold);
        RODAK_CHECK(std::abs(fake_codec::written.back() - expected) < 4);
    }
}

RODAK_TEST("Voice duck follows the limiter with one envelope per stereo frame and no volume writes") {
    using Duck = rodakos::PlaybackDuck;
    for (const int rate : {16000, 24000, 48000}) {
        constexpr const char* owner = "voice-assistant";
        const int attack = 15 * rate / 1000;
        const int release = 160 * rate / 1000;
        std::vector<int16_t> pcm(2 * release);
        for (int i = 0; i < release; ++i) {
            pcm[2 * i] = 26000;
            pcm[2 * i + 1] = -13000;
        }
        const int bytes = static_cast<int>(pcm.size() * sizeof(int16_t));
        for (const auto depth : {Duck::kMinus6Db, Duck::kMinus9Db}) {
            ResetCodec();
            rodakos::AudioOutputService output;
            RODAK_CHECK(output.SetVolume(100));
            RODAK_CHECK(output.OpenForOwner(owner, rate, 2, 16));
            const int writes = volume_writes;
            bool changed = true;
            RODAK_CHECK(output.WriteForOwner(owner, pcm.data(), bytes, Duck::kRelease, &changed));
            RODAK_CHECK_FALSE(changed);
            const double left = fake_codec::written[fake_codec::written.size() - 4];
            const double right = fake_codec::written.back();
            RODAK_CHECK(left < 11000 && left > 9000);
            fake_codec::written.clear();
            RODAK_CHECK(output.WriteForOwner(owner, pcm.data(), bytes, depth, &changed));
            RODAK_CHECK(changed);
            const double target = std::pow(10., (depth == Duck::kMinus6Db ? -6. : -9.) / 20.);
            auto check_gain = [&](int at, double gain) {
                const auto offset = static_cast<size_t>(at - 1) * 4;
                RODAK_CHECK(std::abs(fake_codec::written[offset] / left - gain) < .001);
                RODAK_CHECK(std::abs(fake_codec::written[offset + 3] / right - gain) < .001);
                RODAK_CHECK_EQ(fake_codec::written[offset], fake_codec::written[offset + 1]);
                RODAK_CHECK_EQ(fake_codec::written[offset + 2], fake_codec::written[offset + 3]);
            };
            check_gain(attack, target + (1. - target) * std::exp(-1.));
            check_gain(release, target);
            fake_codec::written.clear();
            RODAK_CHECK(output.WriteForOwner(owner, pcm.data(), bytes, Duck::kRelease, &changed));
            RODAK_CHECK(changed);
            check_gain(release, 1. - (1. - target) * std::exp(-1.));
            fake_codec::written.clear();
            RODAK_CHECK(output.WriteForOwner(owner, pcm.data(), bytes, Duck::kOff, &changed));
            RODAK_CHECK_FALSE(changed);
            check_gain(1, 1.);
            RODAK_CHECK_EQ(volume_writes, writes);
            RODAK_CHECK_EQ(output.volume(), 100);
            RODAK_CHECK_EQ(codec_volume, Codec(100));
        }
    }
}

RODAK_TEST("Voice duck never touches the integer path and resets on close or a low volume") {
    using Duck = rodakos::PlaybackDuck;
    constexpr const char* owner = "voice-assistant";
    ResetCodec();
    rodakos::AudioOutputService output;
    RODAK_CHECK(output.SetVolume(100));
    RODAK_CHECK(output.OpenForOwner(owner, 16000, 1, 16));
    std::vector<int16_t> probe;
    for (int n = -32768; n <= 32767; ++n) probe.push_back(static_cast<int16_t>(n));
    const int bytes = static_cast<int>(probe.size() * sizeof(int16_t));
    const std::vector<int16_t> silence(320);
    bool changed = true;
    RODAK_CHECK(output.WriteForOwner(owner, silence.data(), 640, Duck::kMinus9Db, &changed));
    RODAK_CHECK_FALSE(changed);
    RODAK_CHECK(output.WriteForOwner(owner, probe.data(), 640, Duck::kMinus9Db, &changed));
    RODAK_CHECK(changed);
    for (const int volume : {59, 0, 58}) {
        RODAK_CHECK(output.SetVolume(volume));
        fake_codec::written.clear();
        RODAK_CHECK(output.WriteForOwner(owner, probe.data(), bytes, Duck::kMinus9Db, &changed));
        RODAK_CHECK_FALSE(changed);
        RODAK_CHECK_EQ(fake_codec::written.size(), probe.size() * 4);
        for (size_t i = 0; i < fake_codec::written.size(); ++i)
            RODAK_CHECK_EQ(fake_codec::written[i], probe[i / 4]);
    }
    RODAK_CHECK(output.SetVolume(100));
    RODAK_CHECK(output.WriteForOwner(owner, probe.data(), 640, Duck::kRelease, &changed));
    RODAK_CHECK_FALSE(changed);
    RODAK_CHECK(output.WriteForOwner(owner, probe.data(), 640, Duck::kMinus6Db, &changed));
    RODAK_CHECK(changed);
    output.CloseForOwner(owner);
    RODAK_CHECK(output.OpenForOwner(owner, 16000, 1, 16));
    RODAK_CHECK(output.WriteForOwner(owner, probe.data(), 640, Duck::kRelease, &changed));
    RODAK_CHECK_FALSE(changed);
    output.CloseForOwner(owner);
    RODAK_CHECK(output.OpenForOwner("music", 16000, 1, 16));
    RODAK_CHECK_FALSE(output.WriteForOwner(owner, probe.data(), 640, Duck::kMinus6Db, &changed));
    RODAK_CHECK_FALSE(changed);
    RODAK_CHECK(output.WriteForOwner("music", probe.data(), 640, Duck::kMinus9Db, &changed));
    RODAK_CHECK_FALSE(changed);
}

RODAK_TEST("A claimed duck cannot cross a temporary volume ceiling before the DAC write") {
    ResetCodec();
    rodakos::AudioOutputService output;
    constexpr auto owner = "voice-assistant";
    RODAK_CHECK(output.SetVolume(100));
    RODAK_CHECK(output.OpenForOwner(owner, 16000, 1, 16));
    const auto claimed = output.duck_ineligible_epoch();
    RODAK_CHECK(output.LimitVolumeForOwner(owner, 85));
    RODAK_CHECK_EQ(output.effective_volume(), 85);
    RODAK_CHECK(output.LimitVolumeForOwner(owner, 100));
    RODAK_CHECK_EQ(output.effective_volume(), 100);
    const std::vector<int16_t> pcm(320, 1000);
    bool changed = true;
    RODAK_CHECK(output.WriteForOwner(owner, pcm.data(), 640, rodakos::PlaybackDuck::kMinus9Db,
                                     &changed, claimed));
    RODAK_CHECK_FALSE(changed);
    RODAK_CHECK(output.WriteForOwner(owner, pcm.data(), 640, rodakos::PlaybackDuck::kMinus9Db,
                                     &changed, output.duck_ineligible_epoch()));
    RODAK_CHECK(changed);
}

RODAK_TEST("Medium-volume voice ducking applies pure envelope attenuation in 60..85 without EQ or limiter") {
    using Duck = rodakos::PlaybackDuck;
    constexpr const char* owner = "voice-assistant";
    constexpr int kRate = 16000;
    const int attack = 15 * kRate / 1000;
    const int release = 160 * kRate / 1000;
    std::vector<int16_t> pcm(2 * release);
    for (int i = 0; i < release; ++i) {
        pcm[2 * i] = 26000;
        pcm[2 * i + 1] = -13000;
    }
    const int bytes = static_cast<int>(pcm.size() * sizeof(int16_t));
    for (const int volume : {60, 80, 85}) {
        ResetCodec();
        rodakos::AudioOutputService output;
        RODAK_CHECK(output.SetVolume(volume));
        RODAK_CHECK(output.OpenForOwner(owner, kRate, 2, 16));
        const int writes = volume_writes;
        bool changed = true;
        // Without an active duck, 60..85 stays bit-exact with zero limiter compression (26000 stays 26000).
        RODAK_CHECK(output.WriteForOwner(owner, pcm.data(), bytes, Duck::kRelease, &changed));
        RODAK_CHECK_FALSE(changed);
        RODAK_CHECK_EQ(fake_codec::written[fake_codec::written.size() - 4], 26000);
        RODAK_CHECK_EQ(fake_codec::written.back(), -13000);

        fake_codec::written.clear();
        RODAK_CHECK(output.WriteForOwner(owner, pcm.data(), bytes, Duck::kMinus9Db, &changed));
        RODAK_CHECK(changed);
        const double target = std::pow(10., -9. / 20.);
        auto check_gain = [&](int at, double gain) {
            const auto offset = static_cast<size_t>(at - 1) * 4;
            RODAK_CHECK(std::abs(fake_codec::written[offset] / 26000. - gain) < .001);
            RODAK_CHECK(std::abs(fake_codec::written[offset + 3] / -13000. - gain) < .001);
            RODAK_CHECK_EQ(fake_codec::written[offset], fake_codec::written[offset + 1]);
            RODAK_CHECK_EQ(fake_codec::written[offset + 2], fake_codec::written[offset + 3]);
        };
        check_gain(attack, target + (1. - target) * std::exp(-1.));
        check_gain(release, target);

        fake_codec::written.clear();
        RODAK_CHECK(output.WriteForOwner(owner, pcm.data(), bytes, Duck::kRelease, &changed));
        RODAK_CHECK(changed);
        check_gain(release, 1. - (1. - target) * std::exp(-1.));

        fake_codec::written.clear();
        RODAK_CHECK(output.WriteForOwner(owner, pcm.data(), bytes, Duck::kOff, &changed));
        RODAK_CHECK_FALSE(changed);
        RODAK_CHECK_EQ(fake_codec::written[0], 26000);
        RODAK_CHECK_EQ(fake_codec::written[3], -13000);
        RODAK_CHECK_EQ(volume_writes, writes);
        RODAK_CHECK_EQ(output.volume(), volume);
        RODAK_CHECK_EQ(codec_volume, Codec(volume));
    }
}

RODAK_TEST("Audio output recovers from a single transient open or open-volume I2C failure") {
    ResetCodec();
    rodakos::AudioOutputService output;
    RODAK_CHECK(output.SetVolume(100));
    fake_codec::fail_open_count = 1;
    RODAK_CHECK(output.OpenForOwner("voice-assistant", 16000, 1, 16));
    RODAK_CHECK_EQ(fake_codec::opens, 2);
    RODAK_CHECK_EQ(fake_codec::closes, 0);
    RODAK_CHECK_EQ(codec_volume, Codec(100));
    output.CloseForOwner("voice-assistant");

    ResetCodec();
    rodakos::AudioOutputService output2;
    RODAK_CHECK(output2.SetVolume(90));
    fake_codec::fail_volume_write_count = 1;
    RODAK_CHECK(output2.OpenForOwner("voice-assistant", 16000, 1, 16));
    RODAK_CHECK_EQ(fake_codec::opens, 1);
    RODAK_CHECK_EQ(fake_codec::closes, 0);
    RODAK_CHECK_EQ(volume_writes, 2);
    RODAK_CHECK_EQ(codec_volume, Codec(90));
    output2.CloseForOwner("voice-assistant");

    ResetCodec();
    rodakos::AudioOutputService output3;
    RODAK_CHECK(output3.SetVolume(90));
    fake_codec::fail_volume_write_count = 2;
    RODAK_CHECK_FALSE(output3.OpenForOwner("voice-assistant", 16000, 1, 16));
    RODAK_CHECK_EQ(fake_codec::opens, 1);
    RODAK_CHECK_EQ(fake_codec::closes, 1);
    RODAK_CHECK_EQ(volume_writes, 2);
}
