#include "test_framework.h"
#include "host_runtime.h"
#include "stdio_faults.h"
#include "phone_os/audio_output_service.h"
#include "phone_os/audio_service.h"
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <thread>
#include <vector>
#include <unistd.h>

namespace {
using namespace rodakos;
using Bytes = std::vector<uint8_t>;
void Le16(Bytes& bytes, size_t at, uint16_t value) { bytes[at] = value; bytes[at + 1] = value >> 8; }
void Le32(Bytes& bytes, size_t at, uint32_t value) { for (unsigned i = 0; i < 4; ++i) bytes[at + i] = value >> (i * 8); }
void Text(Bytes& bytes, size_t at, const char* text, size_t count) { std::copy(text, text + count, bytes.begin() + at); }
Bytes Wav(size_t samples = 4096, uint16_t channels = 1) {
    Bytes bytes(44 + samples * 2, 0);
    Text(bytes, 0, "RIFF", 4); Le32(bytes, 4, bytes.size() - 8); Text(bytes, 8, "WAVEfmt ", 8);
    Le32(bytes, 16, 16); Le16(bytes, 20, 1); Le16(bytes, 22, channels); Le32(bytes, 24, 16000);
    Le32(bytes, 28, 16000 * channels * 2); Le16(bytes, 32, channels * 2); Le16(bytes, 34, 16);
    Text(bytes, 36, "data", 4); Le32(bytes, 40, samples * 2); return bytes;
}
Bytes Mp3(unsigned frames = 8) {
    // Valid MPEG-1 Layer III mono silence, 128 kbps / 44.1 kHz. Zero side-info
    // describes empty spectral data and uses no reservoir; each frame is 417 bytes.
    Bytes bytes(frames * 417, 0);
    for (unsigned frame = 0; frame < frames; ++frame) {
        const size_t at = frame * 417;
        bytes[at] = 0xff; bytes[at + 1] = 0xfb; bytes[at + 2] = 0x90; bytes[at + 3] = 0xc0;
    }
    return bytes;
}
Bytes Id3(bool footer = false) {
    Bytes tag(10 + 64 + (footer ? 10 : 0), 0xff);
    Text(tag, 0, "ID3", 3); tag[3] = 4; tag[4] = 0; tag[5] = footer ? 0x10 : 0;
    tag[6] = tag[7] = tag[8] = 0; tag[9] = 64;
    if (footer) {
        std::copy(tag.begin(), tag.begin() + 10, tag.end() - 10);
        Text(tag, tag.size() - 10, "3DI", 3);
    }
    return tag;
}
struct File {
    std::filesystem::path path;
    File(const Bytes& bytes, const char* extension) {
        static std::atomic<unsigned> serial{0};
        path = std::filesystem::temp_directory_path() /
            ("rodakos-audio-test-" + std::to_string(getpid()) + "-" + std::to_string(++serial) + extension);
        std::ofstream stream(path, std::ios::binary);
        stream.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    }
    ~File() { std::filesystem::remove(path); }
};
struct Fixture {
    AudioOutputService output;
    AudioService audio{output};
    Fixture() { audio_host::ResetReadFault(); audio_host::fail_task_creation = false; audio_host::task_start_hook = {}; }
    ~Fixture() { audio.Deinit(); audio_host::JoinTasks(); audio_host::ResetReadFault(); audio_host::task_start_hook = {}; }
    AudioPlaybackState Wait() {
        for (unsigned i = 0; i < 2000; ++i) {
            const auto state = audio.GetState();
            if (state.status == AudioPlaybackStatus::kCompleted || state.status == AudioPlaybackStatus::kError ||
                state.status == AudioPlaybackStatus::kStopped) {
                audio_host::JoinTasks(); return audio.GetState();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        throw std::runtime_error("playback did not terminate");
    }
    AudioPlaybackState Play(const File& file) {
        RODAK_CHECK(audio.PlayFile(file.path.string())); return Wait();
    }
};
void CheckError(const AudioPlaybackState& state) { RODAK_CHECK_EQ(state.status, AudioPlaybackStatus::kError); }
}

RODAK_TEST("WAV completion requires all aligned declared audio bytes") {
    Fixture f; File valid(Wav(), ".wav");
    const auto state = f.Play(valid);
    RODAK_CHECK_EQ(state.status, AudioPlaybackStatus::kCompleted);
    RODAK_CHECK_EQ(state.bytes_played, 8192u);
    RODAK_CHECK_EQ(f.output.written.size(), 8192u);
}

RODAK_TEST("WAV rejects truncated RIFF invalid rates and partial stereo frames before output") {
    for (unsigned change = 0; change < 6; ++change) {
        auto bytes = Wav(4, 2);
        if (change == 0) bytes.pop_back();
        if (change == 1) Le32(bytes, 40, 0xffffffffU);
        if (change == 2) { bytes.resize(50); Le32(bytes, 4, 42); Le32(bytes, 40, 6); }
        if (change == 3) { bytes.resize(44); Le32(bytes, 4, 36); Le32(bytes, 40, 0); }
        if (change == 4) { Le32(bytes, 24, 0x80000000U); Le32(bytes, 28, 0); }
        if (change == 5) Le16(bytes, 32, 2);
        Fixture f; File file(bytes, ".wav"); CheckError(f.Play(file));
        RODAK_CHECK_EQ(f.output.write_calls.load(), 0u);
    }
}

RODAK_TEST("WAV read faults after progress retain error and retry completes") {
    for (bool io_error : {false, true}) {
        Fixture f; File file(Wav(), ".wav");
        audio_host::FailRead(2, io_error, 3);
        const auto state = f.Play(file); CheckError(state);
        RODAK_CHECK_EQ(state.bytes_played, 4096u);
        RODAK_CHECK(state.progress_percent < 100);
        RODAK_CHECK_FALSE(f.output.IsOpenForOwner("audio-playback"));
        RODAK_CHECK_EQ(f.Play(file).status, AudioPlaybackStatus::kCompleted);
    }
}

struct BitWriter {
    Bytes& out;
    size_t bit_pos = 0;
    void Put(uint32_t value, unsigned bits) {
        for (unsigned i = 0; i < bits; ++i) {
            const uint32_t bit = (value >> (bits - 1 - i)) & 1U;
            if (bit != 0U) {
                out[bit_pos / 8] |= static_cast<uint8_t>(1U << (7U - (bit_pos % 8)));
            }
            ++bit_pos;
        }
    }
};

Bytes Mp3Tone(unsigned frames = 8, bool stereo = false, bool with_xing = false,
              uint32_t xing_frames = 100) {
    Bytes bytes;
    if (with_xing) {
        Bytes xing_frame(417, 0);
        xing_frame[0] = 0xff; xing_frame[1] = 0xfb; xing_frame[2] = 0x90;
        xing_frame[3] = stereo ? 0x00 : 0xc0;
        const size_t xing_at = 4 + (stereo ? 32 : 17);
        Text(xing_frame, xing_at, "Xing", 4);
        xing_frame[xing_at + 7] = 1;  // FRAMES_FLAG
        xing_frame[xing_at + 8] = static_cast<uint8_t>((xing_frames >> 24) & 0xff);
        xing_frame[xing_at + 9] = static_cast<uint8_t>((xing_frames >> 16) & 0xff);
        xing_frame[xing_at + 10] = static_cast<uint8_t>((xing_frames >> 8) & 0xff);
        xing_frame[xing_at + 11] = static_cast<uint8_t>(xing_frames & 0xff);
        bytes.insert(bytes.end(), xing_frame.begin(), xing_frame.end());
    }
    for (unsigned frame = 0; frame < frames; ++frame) {
        Bytes f(417, 0);
        f[0] = 0xff; f[1] = 0xfb; f[2] = 0x90; f[3] = stereo ? 0x00 : 0xc0;
        BitWriter bw{f, 32};
        bw.Put(0, 9);                        // main_data_begin
        bw.Put(0, stereo ? 3 : 5);           // private_bits
        bw.Put(0, stereo ? 8 : 4);           // scfsi
        const unsigned gr_ch = stereo ? 4 : 2;
        for (unsigned g = 0; g < gr_ch; ++g) {
            bw.Put(8, 12);                   // part_23_length: 1 count1 quad + 4 signs
            bw.Put(0, 9);                    // big_values
            bw.Put((stereo && (g & 1U) != 0U) ? 192U : 200U, 8);  // global_gain
            bw.Put(0, 4);                    // scalefac_compress
            bw.Put(0, 1);                    // window_switching_flag
            bw.Put(0, 15);                   // table_select
            bw.Put(0, 4);                    // region0_count
            bw.Put(0, 3);                    // region1_count
            bw.Put(0, 1);                    // preflag
            bw.Put(0, 1);                    // scalefac_scale
            bw.Put(1, 1);                    // count1_table = tab33 (0000 -> +1,+1,+1,+1)
        }
        bytes.insert(bytes.end(), f.begin(), f.end());
    }
    return bytes;
}

Bytes Mp3Mpeg25Mixed8kHz(unsigned frames = 4, bool stereo = false) {
    // MPEG-2.5 Layer III, 8 kHz: mono 8 kbps (72 B/frame) or stereo 24 kbps (216 B/frame),
    // mixed short blocks (window_switching_flag=1, block_type=2, mixed_block_flag=1).
    const size_t frame_bytes = stereo ? 216 : 72;
    const uint8_t br_sr = stereo ? 0x38 : 0x18;
    Bytes bytes;
    for (unsigned frame = 0; frame < frames; ++frame) {
        Bytes f(frame_bytes, 0);
        f[0] = 0xff; f[1] = 0xe3; f[2] = br_sr; f[3] = stereo ? 0x00 : 0xc0;
        BitWriter bw{f, 32};
        bw.Put(0, 8);                        // main_data_begin
        bw.Put(0, stereo ? 2 : 1);           // private_bits
        const unsigned ch_count = stereo ? 2 : 1;
        for (unsigned ch = 0; ch < ch_count; ++ch) {
            bw.Put(8, 12);                   // part_23_length
            bw.Put(0, 9);                    // big_values
            bw.Put(200, 8);                  // global_gain
            bw.Put(0, 9);                    // scalefac_compress
            bw.Put(1, 1);                    // window_switching_flag
            bw.Put(2, 2);                    // block_type = SHORT_BLOCK_TYPE
            bw.Put(1, 1);                    // mixed_block_flag = 1 (exercises g_scf_mixed[1])
            bw.Put(0, 10);                   // table_select
            bw.Put(0, 9);                    // subblock_gain[0..2]
            bw.Put(0, 1);                    // scalefac_scale
            bw.Put(1, 1);                    // count1_table = tab33
        }
        bytes.insert(bytes.end(), f.begin(), f.end());
    }
    return bytes;
}

uint16_t PeakAbs16(const std::vector<uint8_t>& pcm) {
    uint16_t peak = 0;
    for (size_t i = 0; i + 1 < pcm.size(); i += 2) {
        const int16_t sample = static_cast<int16_t>(
            static_cast<uint16_t>(pcm[i]) | (static_cast<uint16_t>(pcm[i + 1]) << 8));
        const int32_t v = sample;
        const uint16_t a = static_cast<uint16_t>(v < 0 ? -v : v);
        if (a > peak) peak = a;
    }
    return peak;
}

RODAK_TEST("real minimp3 decodes generated valid MP3 silence") {
    Fixture f; File file(Mp3(), ".mp3");
    const auto state = f.Play(file);
    RODAK_CHECK_EQ(state.status, AudioPlaybackStatus::kCompleted);
    RODAK_CHECK_EQ(state.sample_rate, 44100u);
    RODAK_CHECK_EQ(f.output.write_calls.load(), 8u);
    RODAK_CHECK_EQ(f.output.written.size(), 8u * 1152u * 2u);
}

RODAK_TEST("MP3 truncated final frame and read error never complete after decoded frames") {
    auto truncated = Mp3(); truncated.resize(truncated.size() - 200);
    Fixture f; File bad(truncated, ".mp3"), valid(Mp3(100), ".mp3");
    CheckError(f.Play(bad));
    RODAK_CHECK(f.output.write_calls.load() > 0u);
    audio_host::FailRead(2, true);
    CheckError(f.Play(valid));
    RODAK_CHECK_FALSE(f.output.IsOpenForOwner("audio-playback"));
    RODAK_CHECK_EQ(f.Play(valid).status, AudioPlaybackStatus::kCompleted);
}

RODAK_TEST("output failure reports asynchronous error then allows WAV and MP3 retry") {
    for (const bool mp3 : {false, true}) {
        Fixture f; File file(mp3 ? Mp3() : Wav(), mp3 ? ".mp3" : ".wav");
        f.output.fail_write = true;
        CheckError(f.Play(file));
        RODAK_CHECK_FALSE(f.output.IsOpenForOwner("audio-playback"));
        f.output.fail_write = false;
        RODAK_CHECK_EQ(f.Play(file).status, AudioPlaybackStatus::kCompleted);
    }
}

RODAK_TEST("Stop admitted during the final output write cannot become Completed") {
    Fixture f; File file(Wav(16), ".wav");
    f.output.write_hook = [&]() { f.audio.Stop(); };
    RODAK_CHECK_EQ(f.Play(file).status, AudioPlaybackStatus::kStopped);
    RODAK_CHECK_FALSE(f.output.IsOpenForOwner("audio-playback"));
}

RODAK_TEST("resume hardware error terminates paused worker and remains retryable") {
    Fixture f; File file(Wav(), ".wav");
    f.output.write_hook = [&]() { f.audio.Pause(); };
    RODAK_CHECK(f.audio.PlayFile(file.path.string()));
    for (unsigned i = 0; i < 1000 && f.audio.GetState().status != AudioPlaybackStatus::kPaused; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    RODAK_CHECK(f.audio.SuspendPlaybackHardware());
    f.output.fail_open = true;
    f.audio.Resume();
    CheckError(f.Wait());
    f.output.fail_open = false; f.output.write_hook = {};
    RODAK_CHECK_EQ(f.Play(file).status, AudioPlaybackStatus::kCompleted);
}

RODAK_TEST("Stop during resume open cannot resurrect a playing state") {
    for (const bool open_fails : {false, true}) {
        Fixture f; File file(Wav(), ".wav");
        f.output.write_hook = [&]() { f.audio.Pause(); };
        RODAK_CHECK(f.audio.PlayFile(file.path.string()));
        for (unsigned i = 0; i < 1000 && f.audio.GetState().status != AudioPlaybackStatus::kPaused; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        RODAK_CHECK(f.audio.SuspendPlaybackHardware());
        f.output.fail_open = open_fails;
        f.output.open_hook = [&]() { f.audio.Stop(); };
        f.audio.Resume();
        RODAK_CHECK_EQ(f.Wait().status, AudioPlaybackStatus::kStopped);
        RODAK_CHECK_FALSE(f.output.IsOpenForOwner("audio-playback"));
    }
}

RODAK_TEST("Deinit retains service and output while a playback write is in flight") {
    Fixture f; File file(Wav(), ".wav");
    std::promise<void> entered, release;
    auto gate = release.get_future().share();
    f.output.write_hook = [&]() { entered.set_value(); gate.wait(); };
    RODAK_CHECK(f.audio.PlayFile(file.path.string()));
    entered.get_future().wait();
    auto deinit = std::async(std::launch::async, [&]() { f.audio.Deinit(); });
    const bool waited = deinit.wait_for(std::chrono::milliseconds(120)) == std::future_status::timeout;
    const auto calls = f.output.deinit_calls.load();
    release.set_value(); deinit.get();
    RODAK_CHECK(waited); RODAK_CHECK_EQ(calls, 0u);
    RODAK_CHECK_FALSE(f.audio.IsReady());
}

RODAK_TEST("valid ID3v1 ID3v2 and APEv2 metadata do not masquerade as corrupt MP3 frames") {
    for (unsigned variant = 0; variant < 6; ++variant) {
        auto bytes = Mp3();
        if (variant <= 2) {
            const auto tag = Id3(variant == 2);
            if (variant == 0) bytes.insert(bytes.begin(), tag.begin(), tag.end());
            else bytes.insert(bytes.end(), tag.begin(), tag.end());
        } else {
            if (variant >= 4) {
                Bytes footer(32, 0);
                Text(footer, 0, "APETAGEX", 8); Le32(footer, 8, 2000); Le32(footer, 12, 32);
                if (variant == 5) {
                    Le32(footer, 20, 0xa0000000U);
                    bytes.insert(bytes.end(), footer.begin(), footer.end());
                    Le32(footer, 20, 0x80000000U);
                }
                bytes.insert(bytes.end(), footer.begin(), footer.end());
            }
            Bytes id3v1(128, 0xff); Text(id3v1, 0, "TAG", 3);
            bytes.insert(bytes.end(), id3v1.begin(), id3v1.end());
        }
        Fixture f; File file(bytes, ".mp3");
        RODAK_CHECK_EQ(f.Play(file).status, AudioPlaybackStatus::kCompleted);
        RODAK_CHECK_EQ(f.output.write_calls.load(), 8u);
    }
}

RODAK_TEST("first MP3 reservoir underflow consumes its frame and permits following audio") {
    auto bytes = Mp3(); bytes[4] = 1;
    Fixture f; File file(bytes, ".mp3");
    RODAK_CHECK_EQ(f.Play(file).status, AudioPlaybackStatus::kCompleted);
    RODAK_CHECK_EQ(f.output.write_calls.load(), 7u);
}

RODAK_TEST("MP3 invalid metadata lengths and final partial headers report errors") {
    for (unsigned variant = 0; variant < 4; ++variant) {
        auto bytes = Mp3();
        if (variant == 0) { auto tag = Id3(); tag[9] = 127; bytes.insert(bytes.end(), tag.begin(), tag.end()); }
        if (variant == 1) { bytes.push_back(0xff); bytes.push_back(0xfb); }
        if (variant == 2) bytes[417 + 2] = 0xf0;
        if (variant == 3) { Bytes tail(32, 0); Text(tail, 0, "APETAGEX", 8); Le32(tail, 8, 2000); Le32(tail, 12, 0xffffffffU); bytes.insert(bytes.end(), tail.begin(), tail.end()); }
        Fixture f; File file(bytes, ".mp3"); CheckError(f.Play(file));
        RODAK_CHECK_FALSE(f.output.IsOpenForOwner("audio-playback"));
    }
}

RODAK_TEST("task acceptance file open and codec open failures remain distinguishable and retryable") {
    Fixture f; File file(Wav(), ".wav");
    audio_host::fail_task_creation = true;
    RODAK_CHECK_FALSE(f.audio.PlayFile(file.path.string()));
    CheckError(f.audio.GetState());
    audio_host::fail_task_creation = false;
    RODAK_CHECK(f.audio.PlayFile(file.path.string() + ".missing.wav"));
    CheckError(f.Wait());
    f.output.fail_open = true; CheckError(f.Play(file));
    f.output.fail_open = false;
    RODAK_CHECK_EQ(f.Play(file).status, AudioPlaybackStatus::kCompleted);
}

RODAK_TEST("Pause before MP3 task starts stays paused after metadata and can resume") {
    Fixture f; const auto bytes = Mp3(); File file(bytes, ".mp3");
    std::promise<void> release;
    auto gate = release.get_future().share();
    audio_host::task_start_hook = [gate]() { gate.wait(); };
    RODAK_CHECK(f.audio.PlayFile(file.path.string()));
    f.audio.Pause(); release.set_value();
    for (unsigned i = 0; i < 1000 && f.audio.GetState().data_bytes != bytes.size(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const auto paused = f.audio.GetState();
    f.audio.Resume();
    RODAK_CHECK_EQ(paused.data_bytes, bytes.size());
    RODAK_CHECK_EQ(paused.status, AudioPlaybackStatus::kPaused);
    RODAK_CHECK_EQ(f.Wait().status, AudioPlaybackStatus::kCompleted);
}

RODAK_TEST("MP3 final incomplete header and side info at the allocation boundary never enter minimp3") {
    for (const uint8_t version : {uint8_t{0xfb}, uint8_t{0xfa}, uint8_t{0xf3}, uint8_t{0xe3}}) {
        for (const uint8_t channels : {uint8_t{0xc0}, uint8_t{0x00}}) {
            const int side_bytes = ((version >> 3) & 3) == 3 ? (channels == 0xc0 ? 17 : 32)
                                                              : (channels == 0xc0 ? 9 : 17);
            const int header_bytes = (version & 1) != 0 ? 4 : 6;
            for (const int tail_bytes : {4, header_bytes + side_bytes - 1}) {
                auto frames = Mp3(39);
                Bytes bytes(16384 - frames.size() - tail_bytes, 0);
                bytes.insert(bytes.end(), frames.begin(), frames.end());
                const size_t tail_at = bytes.size();
                bytes.resize(16384, 0);
                bytes[tail_at] = 0xff; bytes[tail_at + 1] = version;
                bytes[tail_at + 2] = 0x90; bytes[tail_at + 3] = channels;
                Fixture f; File file(bytes, ".mp3");
                CheckError(f.Play(file));
                RODAK_CHECK_EQ(f.output.write_calls.load(), 39u);
                RODAK_CHECK_FALSE(f.output.IsOpenForOwner("audio-playback"));
            }
        }
    }
}

RODAK_TEST("valid MP3 frames crossing the input buffer boundary still complete") {
    for (const unsigned tail_bytes : {1u, 2u, 3u, 4u, 20u, 37u}) {
        auto frames = Mp3(40);
        Bytes bytes(16384 - 39 * 417 - tail_bytes, 0);
        bytes.insert(bytes.end(), frames.begin(), frames.end());
        Fixture f; File file(bytes, ".mp3");
        RODAK_CHECK_EQ(f.Play(file).status, AudioPlaybackStatus::kCompleted);
        RODAK_CHECK_EQ(f.output.write_calls.load(), 40u);
    }
}

namespace {
// Side-info claims 4095 Huffman bits in granule 0 while the frame carries about 3168, so minimp3
// rejects side-info validation for this frame only.
void CorruptMp3Frame(Bytes& bytes, unsigned frame) {
    bytes[frame * 417 + 6] = 0x3f; bytes[frame * 417 + 7] = 0xff;
}
}

RODAK_TEST("an isolated undecodable MP3 frame is skipped and playback completes") {
    auto bytes = Mp3(); CorruptMp3Frame(bytes, 3);
    Fixture f; File file(bytes, ".mp3");
    RODAK_CHECK_EQ(f.Play(file).status, AudioPlaybackStatus::kCompleted);
    RODAK_CHECK_EQ(f.output.write_calls.load(), 7u);
}

RODAK_TEST("a run of undecodable MP3 frames still reports a decode error") {
    auto bytes = Mp3(12);
    for (unsigned frame = 1; frame < 11; ++frame) CorruptMp3Frame(bytes, frame);
    Fixture f; File file(bytes, ".mp3");
    CheckError(f.Play(file));
    RODAK_CHECK_FALSE(f.output.IsOpenForOwner("audio-playback"));
}

RODAK_TEST("pause releases the output and resume reopens it at the paused position") {
    Fixture f; File file(Wav(), ".wav");
    f.output.write_hook = [&]() { f.audio.Pause(); };
    RODAK_CHECK(f.audio.PlayFile(file.path.string()));
    // The worker closes the output at its next pause poll, after Pause() already set kPaused.
    for (unsigned i = 0; i < 1000 && f.output.close_calls.load() == 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    RODAK_CHECK_FALSE(f.output.IsOpenForOwner("audio-playback"));
    const auto paused = f.audio.GetState();
    RODAK_CHECK_EQ(paused.status, AudioPlaybackStatus::kPaused);
    f.output.write_hook = {};
    f.audio.Resume();
    RODAK_CHECK_EQ(f.output.open_calls.load(), 2u);
    const auto done = f.Wait();
    RODAK_CHECK_EQ(done.status, AudioPlaybackStatus::kCompleted);
    RODAK_CHECK_EQ(f.output.written.size(), 8192u);
    RODAK_CHECK_FALSE(f.output.IsOpenForOwner("audio-playback"));
}

RODAK_TEST("every playback output open first runs the capture release hook") {
    Fixture f; File file(Mp3(), ".mp3");
    std::atomic<unsigned> hook_calls{0};
    f.audio.SetBeforeOutputOpen([&]() {
        RODAK_CHECK_FALSE(f.output.IsOpenForOwner("audio-playback"));
        ++hook_calls;
    });
    RODAK_CHECK_EQ(f.Play(file).status, AudioPlaybackStatus::kCompleted);
    RODAK_CHECK_EQ(hook_calls.load(), f.output.open_calls.load());
    RODAK_CHECK(hook_calls.load() >= 1u);
    RODAK_CHECK_FALSE(f.output.IsOpenForOwner("audio-playback"));
}

RODAK_TEST("real minimp3 decodes non-zero mono and stereo MP3 frames with Xing duration") {
    for (const bool stereo : {false, true}) {
        Fixture f;
        File file(Mp3Tone(8, stereo, true, 100), ".mp3");
        const auto state = f.Play(file);
        RODAK_CHECK_EQ(state.status, AudioPlaybackStatus::kCompleted);
        RODAK_CHECK_EQ(state.sample_rate, 44100u);
        RODAK_CHECK_EQ(state.channels, stereo ? 2u : 1u);
        RODAK_CHECK_EQ(state.duration_ms, 2612u);
        RODAK_CHECK_EQ(f.output.write_calls.load(), 9u);
        RODAK_CHECK_EQ(f.output.written.size(), 9u * 1152u * (stereo ? 2u : 1u) * 2u);
        RODAK_CHECK(PeakAbs16(f.output.written) > 100u);
        RODAK_CHECK_FALSE(f.output.IsOpenForOwner("audio-playback"));
    }
}

RODAK_TEST("MPEG-2.5 8 kHz mixed-block mono and stereo frames decode safely") {
    for (const bool stereo : {false, true}) {
        Fixture f;
        File file(Mp3Mpeg25Mixed8kHz(4, stereo), ".mp3");
        const auto state = f.Play(file);
        RODAK_CHECK_EQ(state.status, AudioPlaybackStatus::kCompleted);
        RODAK_CHECK_EQ(state.sample_rate, 8000u);
        RODAK_CHECK_EQ(state.channels, stereo ? 2u : 1u);
        RODAK_CHECK_EQ(f.output.write_calls.load(), 4u);
        RODAK_CHECK_EQ(f.output.written.size(), 4u * 576u * (stereo ? 2u : 1u) * 2u);
        RODAK_CHECK(PeakAbs16(f.output.written) > 0u);
        RODAK_CHECK_FALSE(f.output.IsOpenForOwner("audio-playback"));
    }
}

RODAK_TEST("MP3 garbage stream fails cleanly and mid-stream Stop releases resources") {
    {
        Bytes garbage(1024, 0x5a);
        Fixture f; File file(garbage, ".mp3");
        CheckError(f.Play(file));
        RODAK_CHECK_EQ(f.output.open_calls.load(), 0u);
        RODAK_CHECK_FALSE(f.output.IsOpenForOwner("audio-playback"));
    }
    {
        Fixture f; File file(Mp3Tone(16, true), ".mp3");
        f.output.write_hook = [&]() {
            if (f.output.write_calls.load() == 2u) {
                f.audio.Stop();
            }
        };
        const auto state = f.Play(file);
        RODAK_CHECK_EQ(state.status, AudioPlaybackStatus::kStopped);
        RODAK_CHECK_EQ(f.output.write_calls.load(), 2u);
        RODAK_CHECK_FALSE(f.output.IsOpenForOwner("audio-playback"));
    }
}
