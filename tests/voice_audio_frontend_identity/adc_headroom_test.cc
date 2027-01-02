#include "test_framework.h"
#include "host_runtime.h"
#include "afe_fetch_control.h"
#include "observation_control.h"
#include "wake_frontend_runtime.h"
#include "phone_os/voice_audio_frontend.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <esp_heap_caps.h>
#include <thread>
#include <vector>

namespace {
using namespace std::chrono_literals;
namespace control = rodakos_test::afe_fetch;
namespace host = rodakos_test::voice_frontend;
namespace observe = rodakos_test::afe_observation;
using Frontend = rodakos::VoiceAudioFrontend;
using Profile = rodakos::AudioCodecInput::InputGainProfile;
constexpr int16_t kLoudReference = 30000;
constexpr int64_t kMs = 1000;

std::vector<int16_t> Tdm(size_t frames, int16_t reference) {
    std::vector<int16_t> tdm(frames * 4, 100);
    for (size_t frame = 0; frame < frames; ++frame) {
        tdm[frame * 4 + 1] = frame % 2 == 0 ? reference : static_cast<int16_t>(-reference);
    }
    return tdm;
}

// Loud playback reference latches the selector into needs_adc_headroom().
void LoudPlayback(Frontend& frontend) {
    const auto tdm = Tdm(320, kLoudReference);
    frontend.mic_selector_.Update(tdm.data(), 320);
}

// One second of silent reference releases the selector's playback hold.
void PlaybackStopped(Frontend& frontend) {
    const auto tdm = Tdm(16000, 0);
    frontend.mic_selector_.Update(tdm.data(), 16000);
}

host::InputOpenRecord LastConversationOpen() {
    host::InputOpenRecord last;
    for (const auto& open : host::InputOpens())
        if (open.owner == "voice-conversation-frontend") last = open;
    return last;
}

bool OpenedAtHeadroom(Frontend& frontend) {
    if (!frontend.EnsureInputForMode(Frontend::Mode::kConversation)) return false;
    const auto open = LastConversationOpen();
    return open.gain == 24 && open.profile == Profile::kAecReference0Db;
}

bool OpenedAtNormalGain(Frontend& frontend) {
    if (!frontend.EnsureInputForMode(Frontend::Mode::kConversation)) return false;
    const auto open = LastConversationOpen();
    return open.gain == 30 && open.profile == Profile::kAecReference10Db;
}

void Afe(Frontend& frontend, bool speech, int16_t value = 1000) {
    const std::vector<int16_t> samples(320, value);
    frontend.ProcessConversationSamples(samples.data(), samples.size(),
                                        frontend.conversation_generation_, true, speech);
}

struct DirectFixture {
    rodakos::AudioCodecInput input;
    Frontend frontend{input};
    DirectFixture() {
        host::Reset();
        frontend.mode_ = Frontend::Mode::kConversation;
    }
};

void InjectHeadroomState(Frontend& frontend) {
    frontend.adc_headroom_active_ = true;
    frontend.adc_headroom_speech_hold_active_ = true;
    frontend.adc_headroom_speech_hold_until_us_ = observe::NowUs() + 60 * 1000 * kMs;
    frontend.adc_headroom_non_playback_started_ = true;
    frontend.adc_headroom_non_playback_since_us_ = observe::NowUs();
    frontend.adc_headroom_last_read_valid_ = true;
    frontend.adc_headroom_last_read_us_ = observe::NowUs();
}

bool HeadroomStateCleared(const Frontend& frontend) {
    return !frontend.adc_headroom_active_ && !frontend.adc_headroom_speech_hold_active_ &&
           frontend.adc_headroom_speech_hold_until_us_ == 0 &&
           !frontend.adc_headroom_non_playback_started_ &&
           frontend.adc_headroom_non_playback_since_us_ == 0 &&
           !frontend.adc_headroom_last_read_valid_ && frontend.adc_headroom_last_read_us_ == 0;
}

// Injects headroom state once, on the test thread, at the first business-lock acquisition
// that satisfies the predicate. This places state after the internal Stop() of Start/Deinit.
std::atomic<Frontend*> inject_target{nullptr};
std::atomic<bool (*)(const Frontend&)> inject_when{nullptr};
std::thread::id inject_thread;
void InjectHook(void* semaphore, observe::SemaphorePoint point) {
    if (point != observe::SemaphorePoint::kAfterTake ||
        std::this_thread::get_id() != inject_thread) return;
    Frontend* frontend = inject_target.load();
    if (frontend == nullptr || semaphore != frontend->mutex_) return;
    const auto predicate = inject_when.load();
    if (predicate == nullptr || !predicate(*frontend)) return;
    inject_target = nullptr;
    InjectHeadroomState(*frontend);
}
void ArmInjection(Frontend& frontend, bool (*predicate)(const Frontend&)) {
    inject_thread = std::this_thread::get_id();
    inject_when = predicate;
    inject_target = &frontend;
    observe::SetSemaphoreHook(InjectHook);
}
bool InjectionFired() { return inject_target.load() == nullptr; }
void DisarmInjection() {
    observe::SetSemaphoreHook(nullptr);
    inject_target = nullptr;
}

struct StreamingFixture {
    rodakos::AudioCodecInput input;
    Frontend frontend;
    explicit StreamingFixture(Frontend::VolumeReader volume = nullptr) : frontend(input, volume) {
        host::Reset();
        control::BeginStreaming();
    }
    ~StreamingFixture() {
        observe::ReleaseAll();
        control::ForceReleaseAll();
        host::ReleaseAllAudioReads();
        frontend.Deinit();
    }
    template<class T> auto Locked(T read) {
        xSemaphoreTake(frontend.mutex_, portMAX_DELAY);
        const auto value = read();
        xSemaphoreGive(frontend.mutex_);
        return value;
    }
};

template<class T> bool WaitUntil(T predicate) {
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (!predicate()) {
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(1ms);
    }
    return true;
}
}

RODAK_TEST("Microphone open reports its own result even if the next capture read fails") {
    for (auto mode : {Frontend::Mode::kWakeOnly, Frontend::Mode::kConversation}) {
        DirectFixture fixture;
        auto& frontend = fixture.frontend;
        frontend.mode_ = mode;
        observe::ArmSemaphore(frontend.mutex_, "external", observe::SemaphorePoint::kAfterGive);
        bool opened = false;
        std::thread opener([&] { opened = frontend.EnsureInputForMode(mode); });
        const bool paused = observe::WaitSemaphoreBlocked();
        if (paused) {
            // Model the capture task publishing a read failure after the
            // open released the mutex but before the caller received its result.
            xSemaphoreTake(frontend.mutex_, portMAX_DELAY);
            frontend.input_open_ = false;
            xSemaphoreGive(frontend.mutex_);
        }
        observe::ReleaseSemaphore();
        opener.join();
        RODAK_CHECK(paused);
        RODAK_CHECK(opened);
        RODAK_CHECK_FALSE(frontend.input_open_);
    }
}

RODAK_TEST("Conversation and wake AEC track volume and protect the same acoustic peaks at every gain") {
    static int volume = 0;
    for (auto mode : {Frontend::Mode::kConversation, Frontend::Mode::kWakeOnly}) {
        host::Reset();
        rodakos_test::wake_frontend::Reset();
        rodakos::AudioCodecInput input;
        Frontend frontend(input, [] { return volume; });
        frontend.mode_ = mode;
        if (mode == Frontend::Mode::kWakeOnly) {
            RODAK_CHECK(frontend.wake_frontend_.Start(true, false));
        }
        auto check = [&](int mic, Profile reference) {
            RODAK_CHECK(frontend.EnsureInputForMode(mode));
            const auto open = host::InputOpens().back();
            RODAK_CHECK_EQ(open.gain, mic);
            RODAK_CHECK_EQ(open.profile, reference);
        };
        std::vector<int16_t> selected;
        struct Step { int volume; Profile profile; int16_t threshold; };
        constexpr Step steps[] = {
            {0, Profile::kAecReference9Db, 24576}, {68, Profile::kAecReference9Db, 24576},
            {69, Profile::kAecReference6Db, 17398}, {81, Profile::kAecReference6Db, 17398},
            {82, Profile::kAecReference3Db, 12317}, {93, Profile::kAecReference3Db, 12317},
            {94, Profile::kAecReference0Db, 8720}, {100, Profile::kAecReference0Db, 8720},
        };
        volume = 100;
        check(30, Profile::kAecReference0Db);
        for (const auto& step : steps) {
            frontend.SelectMainMicrophone(Tdm(320, 500), selected);
            RODAK_CHECK(frontend.mic_selector_.playback_hold());
            volume = step.volume;
            check(30, step.profile);
            RODAK_CHECK_FALSE(frontend.adc_headroom_active_);
        }
        for (const auto& step : steps) {
            volume = step.volume;
            check(30, step.profile);
            auto tdm = Tdm(320, step.threshold - 1);
            tdm[1] = tdm[5] = tdm[9] = step.threshold;
            frontend.SelectMainMicrophone(tdm, selected);
            check(30, step.profile);
            tdm[13] = -step.threshold;
            frontend.SelectMainMicrophone(tdm, selected);
            check(24, Profile::kAecReference0Db);
            volume = 75;
            frontend.SelectMainMicrophone(Tdm(320, 500), selected);
            check(24, Profile::kAecReference0Db);
            PlaybackStopped(frontend);
            check(30, Profile::kAecReference6Db);
        }
        if (mode == Frontend::Mode::kWakeOnly) {
            frontend.wake_frontend_.Stop();
            LoudPlayback(frontend);
            check(30, Profile::kUniform);
        }
    }
}

RODAK_TEST("Conversation opens at the current volume before the first read") {
    host::Reset();
    rodakos::AudioCodecInput input;
    Frontend frontend(input, [] { return 100; });
    RODAK_CHECK(frontend.Start({}));
    const auto opens = host::InputOpens();
    RODAK_CHECK_FALSE(opens.empty());
    RODAK_CHECK_EQ(opens.front().gain, 30);
    RODAK_CHECK_EQ(opens.front().profile, Profile::kAecReference0Db);
    RODAK_CHECK_EQ(frontend.reference_headroom_level_, 8720);
    frontend.Deinit();
}

RODAK_TEST("Main-mic overload below MIC3 threshold enters 24 dB for conversation and 18 dB only for wake") {
    static int volume = 100;
    for (const auto slot : {0, 2}) {
        for (auto mode : {Frontend::Mode::kConversation, Frontend::Mode::kWakeOnly}) {
            host::Reset();
            rodakos_test::wake_frontend::Reset();
            rodakos::AudioCodecInput input;
            Frontend frontend(input, [] { return volume; });
            frontend.mode_ = mode;
            if (mode == Frontend::Mode::kWakeOnly) {
                RODAK_CHECK(frontend.wake_frontend_.Start(true, true));
            }
            auto check = [&](int mic, Profile reference) {
                RODAK_CHECK(frontend.EnsureInputForMode(mode));
                const auto open = host::InputOpens().back();
                RODAK_CHECK_EQ(open.gain, mic);
                RODAK_CHECK_EQ(open.profile, reference);
            };
            std::vector<int16_t> selected;
            // Reference amplitude 2000 is well below Vol 100 MIC3 threshold (8720),
            // but sustained (>1024 RMS) while slot hits ±30,000.
            auto tdm = Tdm(512, 2000);
            tdm[slot] = INT16_MIN;
            tdm[slot + 4] = 30000;
            check(30, Profile::kAecReference0Db);
            frontend.SelectMainMicrophone(tdm, selected);
            check(24, Profile::kAecReference0Db);
            // Two 512-sample blocks (1,024 samples = 64 ms) drain the RX DMA settling window.
            for (int i = 0; i < 2; ++i) {
                frontend.SelectMainMicrophone(tdm, selected);
                check(24, Profile::kAecReference0Db);
            }
            tdm[slot + 4] = 29999;
            frontend.SelectMainMicrophone(tdm, selected);
            check(24, Profile::kAecReference0Db);
            tdm[slot + 4] = -30000;
            frontend.SelectMainMicrophone(tdm, selected);
            check(mode == Frontend::Mode::kWakeOnly ? 18 : 24, Profile::kAecReference0Db);
            PlaybackStopped(frontend);
            check(30, Profile::kAecReference0Db);
        }
    }
}

RODAK_TEST("Conversation 30 to 24 dB switch marks gain_transition through AFE delay then clears") {
    DirectFixture fixture;
    auto& frontend = fixture.frontend;
    RODAK_CHECK(OpenedAtNormalGain(frontend));
    frontend.adc_headroom_has_read_ = true;
    LoudPlayback(frontend);
    RODAK_CHECK(OpenedAtHeadroom(frontend));
    RODAK_CHECK_EQ(frontend.adc_gain_settle_samples_, size_t{1024});

    // Simulate settled timestamp after the 64 ms DMA settle window.
    frontend.adc_headroom_last_read_valid_ = true;
    frontend.adc_headroom_last_read_us_ = observe::NowUs();
    frontend.adc_gain_transition_valid_ = true;
    frontend.adc_gain_transition_last_read_us_ = observe::NowUs();
    Afe(frontend, true);
    rodakos::VoicePcmFrame frame;
    RODAK_CHECK(frontend.PopFrame(frame));
    RODAK_CHECK(frame.adc_headroom);
    RODAK_CHECK(frame.gain_transition);

    observe::AdvanceUs(150 * kMs);
    frontend.adc_headroom_last_read_us_ = observe::NowUs();
    Afe(frontend, true);
    RODAK_CHECK(frontend.PopFrame(frame));
    RODAK_CHECK(frame.adc_headroom);
    RODAK_CHECK(frame.gain_transition);

    observe::AdvanceUs(60 * kMs);
    frontend.adc_headroom_last_read_us_ = observe::NowUs();
    Afe(frontend, true);
    RODAK_CHECK(frontend.PopFrame(frame));
    RODAK_CHECK(frame.adc_headroom);
    RODAK_CHECK_FALSE(frame.gain_transition);
}

RODAK_TEST("ADC headroom holds 24 dB through AFE speech after playback and releases after 600 ms silence") {
    DirectFixture fixture;
    auto& frontend = fixture.frontend;
    LoudPlayback(frontend);
    RODAK_CHECK(OpenedAtHeadroom(frontend));
    RODAK_CHECK(frontend.adc_headroom_active_);
    Afe(frontend, true);
    RODAK_CHECK(frontend.adc_headroom_speech_hold_active_);

    PlaybackStopped(frontend);
    RODAK_CHECK_FALSE(frontend.mic_selector_.needs_adc_headroom());
    RODAK_CHECK(OpenedAtHeadroom(frontend));
    RODAK_CHECK(frontend.adc_headroom_non_playback_started_);

    // Continued speech keeps extending the hold beyond the first 600 ms window.
    observe::AdvanceUs(400 * kMs);
    Afe(frontend, true);
    RODAK_CHECK(OpenedAtHeadroom(frontend));
    observe::AdvanceUs(400 * kMs);
    Afe(frontend, false);
    RODAK_CHECK(OpenedAtHeadroom(frontend));
    observe::AdvanceUs(100 * kMs);
    Afe(frontend, false);
    RODAK_CHECK(OpenedAtHeadroom(frontend));

    // 650 ms after the last speech frame the user has finished; return to 30 dB.
    observe::AdvanceUs(150 * kMs);
    RODAK_CHECK(OpenedAtNormalGain(frontend));
    RODAK_CHECK_FALSE(frontend.adc_headroom_active_);
    RODAK_CHECK_FALSE(frontend.adc_headroom_speech_hold_active_);
    RODAK_CHECK_FALSE(frontend.adc_headroom_non_playback_started_);

    // Speech at 30 dB does not re-enter the reduced gain without playback.
    Afe(frontend, true);
    RODAK_CHECK_FALSE(frontend.adc_headroom_speech_hold_active_);
    RODAK_CHECK(OpenedAtNormalGain(frontend));
}

RODAK_TEST("ADC headroom ignores loud raw noise that AFE VAD labels silence") {
    DirectFixture fixture;
    auto& frontend = fixture.frontend;
    LoudPlayback(frontend);
    RODAK_CHECK(OpenedAtHeadroom(frontend));
    // Steady fan noise: high microphone energy but VAD_SILENCE after noise suppression.
    for (int i = 0; i < 5; ++i) Afe(frontend, false, 20000);
    RODAK_CHECK_FALSE(frontend.adc_headroom_speech_hold_active_);
    PlaybackStopped(frontend);
    RODAK_CHECK(OpenedAtNormalGain(frontend));
    // VAD-valid speech is required; invalid VAD frames do not hold the gain either.
    LoudPlayback(frontend);
    RODAK_CHECK(OpenedAtHeadroom(frontend));
    const std::vector<int16_t> samples(320, 1000);
    frontend.ProcessConversationSamples(samples.data(), samples.size(),
                                        frontend.conversation_generation_, false, true);
    RODAK_CHECK_FALSE(frontend.adc_headroom_speech_hold_active_);
}

RODAK_TEST("ADC headroom speech hold is capped at 15 s without playback") {
    DirectFixture fixture;
    auto& frontend = fixture.frontend;
    LoudPlayback(frontend);
    RODAK_CHECK(OpenedAtHeadroom(frontend));
    Afe(frontend, true);
    PlaybackStopped(frontend);
    RODAK_CHECK(OpenedAtHeadroom(frontend));
    bool held_until_cap = true;
    for (int step = 1; step <= 29; ++step) {
        observe::AdvanceUs(500 * kMs);
        Afe(frontend, true);
        held_until_cap = OpenedAtHeadroom(frontend) && held_until_cap;
    }
    RODAK_CHECK(held_until_cap);
    observe::AdvanceUs(1000 * kMs);
    Afe(frontend, true);
    RODAK_CHECK(OpenedAtNormalGain(frontend));
    RODAK_CHECK_FALSE(frontend.adc_headroom_speech_hold_active_);
    RODAK_CHECK_FALSE(frontend.adc_headroom_non_playback_started_);
    Afe(frontend, true);
    RODAK_CHECK(OpenedAtNormalGain(frontend));

    // New playback restores headroom and gives the next utterance a fresh budget.
    LoudPlayback(frontend);
    RODAK_CHECK(OpenedAtHeadroom(frontend));
    Afe(frontend, true);
    PlaybackStopped(frontend);
    observe::AdvanceUs(500 * kMs);
    Afe(frontend, true);
    RODAK_CHECK(OpenedAtHeadroom(frontend));
}

RODAK_TEST("ADC headroom frame flag survives the 200 ms AFE delay window and then clears") {
    DirectFixture fixture;
    auto& frontend = fixture.frontend;
    frontend.adc_headroom_last_read_valid_ = true;
    frontend.adc_headroom_last_read_us_ = observe::NowUs();
    Afe(frontend, false);
    observe::AdvanceUs(150 * kMs);
    Afe(frontend, false);
    observe::AdvanceUs(60 * kMs);
    Afe(frontend, false);
    rodakos::VoicePcmFrame frame;
    RODAK_CHECK(frontend.PopFrame(frame));
    RODAK_CHECK(frame.adc_headroom);
    RODAK_CHECK(frontend.PopFrame(frame));
    RODAK_CHECK(frame.adc_headroom);
    RODAK_CHECK(frontend.PopFrame(frame));
    RODAK_CHECK_FALSE(frame.adc_headroom);
    RODAK_CHECK_FALSE(frontend.PopFrame(frame));

    // An invalid last read never marks frames, even with a matching timestamp.
    frontend.adc_headroom_last_read_valid_ = false;
    frontend.adc_headroom_last_read_us_ = observe::NowUs();
    Afe(frontend, false);
    RODAK_CHECK(frontend.PopFrame(frame));
    RODAK_CHECK_FALSE(frame.adc_headroom);
}

RODAK_TEST("ADC headroom state clears on Stop") {
    DirectFixture fixture;
    auto& frontend = fixture.frontend;
    InjectHeadroomState(frontend);
    frontend.Stop();
    RODAK_CHECK(HeadroomStateCleared(frontend));
}

RODAK_TEST("Wake stop and assistant handoff keep the selected microphone for the session") {
    DirectFixture fixture;
    auto& frontend = fixture.frontend;
    frontend.mode_ = Frontend::Mode::kIdle;
    frontend.mic_selector_.selected_mic_ = 1;
    LoudPlayback(frontend);
    frontend.StopListening();
    RODAK_CHECK_EQ(frontend.mic_selector_.selected_mic(), 1);
    RODAK_CHECK_FALSE(frontend.mic_selector_.needs_adc_headroom());
    LoudPlayback(frontend);
    frontend.PrepareForAssistantHandoff();
    RODAK_CHECK_EQ(frontend.mic_selector_.selected_mic(), 1);
    RODAK_CHECK_FALSE(frontend.mic_selector_.needs_adc_headroom());
    frontend.Deinit();
    RODAK_CHECK_EQ(frontend.mic_selector_.selected_mic(), 2);
}

RODAK_TEST("Conversation continues without analysis on a two-slot codec or failed PSRAM allocation") {
    for (bool four_slot : {false, true}) {
        StreamingFixture fixture;
        fixture.input.four_slot = four_slot;
        host::SupplyAudioReads(10);
        rodakos_test::fail_large_aligned_allocation = four_slot;
        const bool started = fixture.frontend.Start({});
        rodakos_test::fail_large_aligned_allocation = false;
        RODAK_CHECK(started);
        RODAK_CHECK_FALSE(fixture.frontend.dual_mic_.enabled());
        fixture.frontend.SetPlaybackActive(true);
        RODAK_CHECK(control::WaitFlowSamples(2560));
        RODAK_CHECK_FALSE(fixture.frontend.PlaybackDuckRequested());
        RODAK_CHECK(WaitUntil([&] {
            rodakos::VoicePcmFrame frame;
            return fixture.frontend.PopFrame(frame);
        }));
    }
}

RODAK_TEST("Four-slot analysis starts once and releases its PSRAM when the session ends") {
    StreamingFixture fixture;
    host::SupplyAudioReads(10);
    RODAK_CHECK(fixture.frontend.Start({}));
    RODAK_CHECK(fixture.frontend.dual_mic_.enabled());
    RODAK_CHECK(control::WaitFlowSamples(2560));
    host::ReleaseAllAudioReads();
    fixture.frontend.Stop();
    RODAK_CHECK_FALSE(fixture.frontend.dual_mic_.enabled());
    RODAK_CHECK_FALSE(fixture.frontend.PlaybackDuckRequested());
}

RODAK_TEST("ADC headroom capture marks frames read at 24 dB after AFE delay") {
    StreamingFixture fixture;
    host::SetAudioReferenceAmplitude(kLoudReference);
    host::SupplyAudioReads(10);
    RODAK_CHECK(fixture.frontend.Start({}));
    RODAK_CHECK(control::WaitFlowSamples(2560));
    std::vector<rodakos::VoicePcmFrame> frames;
    RODAK_CHECK(WaitUntil([&] {
        rodakos::VoicePcmFrame frame;
        while (fixture.frontend.PopFrame(frame)) frames.push_back(std::move(frame));
        return frames.size() >= 3;
    }));
    bool all_marked = !frames.empty();
    for (const auto& frame : frames) all_marked = all_marked && frame.adc_headroom;
    RODAK_CHECK(all_marked);
    bool opened_normal = false;
    bool opened_headroom = false;
    for (const auto& open : host::InputOpens()) {
        if (open.owner != "voice-conversation-frontend") continue;
        opened_normal = opened_normal || (open.gain == 30 && open.profile == Profile::kAecReference10Db);
        opened_headroom = opened_headroom || (open.gain == 24 && open.profile == Profile::kAecReference0Db);
    }
    RODAK_CHECK(opened_normal);
    RODAK_CHECK(opened_headroom);
    RODAK_CHECK(fixture.Locked([&] { return fixture.frontend.adc_headroom_last_read_valid_; }));
}

RODAK_TEST("ADC headroom speech hold survives normal AFE output but clears on AFE resync") {
    for (const bool resync : {false, true}) {
        StreamingFixture fixture;
        RODAK_CHECK(fixture.frontend.Start({}));
        fixture.Locked([&] {
            LoudPlayback(fixture.frontend);
            fixture.frontend.adc_headroom_speech_hold_active_ = true;
            fixture.frontend.adc_headroom_speech_hold_until_us_ = observe::NowUs() + 60 * 1000 * kMs;
            return true;
        });
        host::SetAudioReferenceAmplitude(kLoudReference);
        if (resync) {
            for (int index = 0; index < 4; ++index) control::QueueStreamingFailure(0);
            host::SupplyAudioReads(8);
            RODAK_CHECK(control::WaitFlowResets(1));
            RODAK_CHECK(WaitUntil([&] {
                return fixture.Locked([&] { return !fixture.frontend.adc_headroom_speech_hold_active_; });
            }));
        } else {
            host::SupplyAudioReads(6);
            RODAK_CHECK(control::WaitFlowSamples(1024));
            RODAK_CHECK(WaitUntil([&] {
                return fixture.Locked([&] { return fixture.frontend.adc_headroom_last_read_valid_; });
            }));
            RODAK_CHECK(fixture.Locked([&] { return fixture.frontend.adc_headroom_speech_hold_active_; }));
            RODAK_CHECK_EQ(control::FlowSnapshot().resets, size_t{0});
        }
    }
}

RODAK_TEST("ADC headroom state injected after the internal stop clears when a conversation starts") {
    StreamingFixture fixture;
    RODAK_CHECK(fixture.frontend.Init());
    ArmInjection(fixture.frontend, [](const Frontend& frontend) {
        return frontend.conversation_starting_;
    });
    RODAK_CHECK(fixture.frontend.Start({}));
    const bool fired = InjectionFired();
    DisarmInjection();
    RODAK_CHECK(fired);
    RODAK_CHECK(fixture.Locked([&] {
        return !fixture.frontend.adc_headroom_last_read_valid_ &&
               fixture.frontend.adc_headroom_last_read_us_ == 0 &&
               !fixture.frontend.adc_headroom_speech_hold_active_ &&
               !fixture.frontend.adc_headroom_non_playback_started_;
    }));
}

RODAK_TEST("ADC headroom state injected after the internal stop clears on Deinit") {
    StreamingFixture fixture;
    RODAK_CHECK(fixture.frontend.Init());
    ArmInjection(fixture.frontend, [](const Frontend& frontend) {
        return frontend.deinitializing_ && !frontend.task_running_ && frontend.initialized_;
    });
    fixture.frontend.Deinit();
    const bool fired = InjectionFired();
    DisarmInjection();
    RODAK_CHECK(fired);
    RODAK_CHECK(fixture.Locked([&] { return HeadroomStateCleared(fixture.frontend); }));
}

RODAK_TEST("Active conversation TTS playback latches 24 dB across inter-clause pauses until playback ends") {
    DirectFixture fixture;
    auto& frontend = fixture.frontend;
    RODAK_CHECK(OpenedAtNormalGain(frontend));
    frontend.SetPlaybackActive(true);
    RODAK_CHECK(OpenedAtNormalGain(frontend));

    LoudPlayback(frontend);
    RODAK_CHECK(OpenedAtHeadroom(frontend));
    PlaybackStopped(frontend);
    RODAK_CHECK_FALSE(frontend.mic_selector_.needs_adc_headroom());
    RODAK_CHECK(OpenedAtHeadroom(frontend));

    frontend.SetPlaybackActive(false);
    RODAK_CHECK(OpenedAtNormalGain(frontend));
}

RODAK_TEST("Active conversation TTS playback pre-engages 24 dB immediately when user volume is >= 75") {
    static int volume = 100;
    host::Reset();
    rodakos::AudioCodecInput input;
    Frontend frontend(input, [] { return volume; });
    frontend.mode_ = Frontend::Mode::kConversation;

    auto check = [&](int expected_gain, Profile expected_profile) {
        RODAK_CHECK(frontend.EnsureInputForMode(Frontend::Mode::kConversation));
        const auto open = LastConversationOpen();
        RODAK_CHECK_EQ(open.gain, expected_gain);
        RODAK_CHECK_EQ(open.profile, expected_profile);
    };

    // Before TTS playback begins, user prompt capture opens at full 30 dB sensitivity even at Vol 100.
    volume = 100;
    check(30, Profile::kAecReference0Db);

    // Below volume 75, playback start keeps 30 dB unless acoustic reference trips headroom.
    volume = 74;
    frontend.SetPlaybackActive(true);
    check(30, Profile::kAecReference6Db);
    RODAK_CHECK_FALSE(frontend.adc_headroom_active_);

    // At volume >= 75 (75..100, covering Vol 80), playback start pre-engages 24 dB immediately
    // without waiting for a mid-utterance loud syllable peak, and holds it steady across pauses.
    for (const int engaged_volume : {75, 80, 85}) {
        volume = engaged_volume;
        check(24, Profile::kAecReference0Db);
        RODAK_CHECK(frontend.adc_headroom_active_);
    }

    volume = 100;
    PlaybackStopped(frontend);
    check(24, Profile::kAecReference0Db);
    RODAK_CHECK(frontend.adc_headroom_active_);

    // Ending TTS playback without active speech hold returns cleanly to 30 dB.
    frontend.SetPlaybackActive(false);
    check(30, Profile::kAecReference0Db);
    RODAK_CHECK_FALSE(frontend.adc_headroom_active_);
}

RODAK_TEST("Successful AFE resync preserves active playback epoch and resumes dual-mic analysis") {
    StreamingFixture fixture([] { return 100; });
    auto& frontend = fixture.frontend;
    host::SetAudioReferenceAmplitude(kLoudReference);
    host::BlockAudioReadAt(1);
    host::SupplyAudioReads(6);
    RODAK_CHECK(frontend.Start({}));
    RODAK_CHECK(host::WaitAudioReadBlocked());
    frontend.SetPlaybackActive(true);
    const uint32_t active_epoch = frontend.playback_epoch_.load();
    RODAK_CHECK((active_epoch & 1U) != 0U);
    // The in-flight read sampled the pre-playback epoch. Park the producer
    // between reads before inspecting its non-atomic detector statistics.
    host::BlockAudioReadAt(6);
    host::ReleaseAudioRead();
    RODAK_CHECK(host::WaitAudioReadBlocked());
    RODAK_CHECK_EQ(frontend.dual_mic_.stats().hops, 8U);
    const uint32_t revocation_before = frontend.PlaybackDuckRevocationEpoch();

    for (int index = 0; index < 4; ++index) control::QueueStreamingFailure(0);
    host::BlockAudioReadAt(15);
    host::SupplyAudioReads(9);
    host::ReleaseAudioRead();
    RODAK_CHECK(host::WaitAudioReadBlocked());
    RODAK_CHECK(control::WaitFlowResets(1));
    RODAK_CHECK(WaitUntil([&] {
        return fixture.Locked([&] { return !frontend.afe_resync_pending_; }) &&
               frontend.PlaybackDuckRevocationEpoch() > revocation_before;
    }));
    RODAK_CHECK_EQ(frontend.playback_epoch_.load(), active_epoch);
    RODAK_CHECK_FALSE(frontend.PlaybackDuckRequested());

    const uint32_t hops_after_resync = frontend.dual_mic_.stats().hops;
    host::BlockAudioReadAt(19);
    host::SupplyAudioReads(4);
    host::ReleaseAudioRead();
    RODAK_CHECK(host::WaitAudioReadBlocked());
    RODAK_CHECK(frontend.dual_mic_.stats().hops >= hops_after_resync + 4U);
    RODAK_CHECK_EQ(frontend.playback_epoch_.load(), active_epoch);
}

RODAK_TEST("A dropped AFE feed revokes an active request without waiting for a stream reset") {
    StreamingFixture fixture([] { return 100; });
    auto& frontend = fixture.frontend;
    fixture.input.fill_tdm = [](int16_t* tdm, size_t frames, size_t read) {
        observe::AdvanceUs(20 * kMs);
        for (size_t i = 0; i < frames; ++i) {
            const double t = static_cast<double>(i) * 6.283185307179586 / 16000.;
            const double ref = 6000. * (std::sin(375 * t) + .4 * std::sin(875 * t));
            const double echo = 900. * (std::cos(750 * t) + std::sin(1250 * t) + .6 * std::cos(1750 * t));
            const double voice = read <= 50 ? 0. : 1200. * (std::sin(500 * t) + std::sin(1000 * t) +
                                                            std::cos(1500 * t) + std::sin(2000 * t));
            tdm[4 * i] = static_cast<int16_t>(-.24 * ref - .8 * echo + .85 * voice);
            tdm[4 * i + 1] = static_cast<int16_t>(ref);
            tdm[4 * i + 2] = static_cast<int16_t>(.3 * ref + echo + voice);
            tdm[4 * i + 3] = 0;
        }
    };
    host::BlockAudioReadAt(60);
    RODAK_CHECK(frontend.Start({}));
    frontend.SetPlaybackActive(true);
    host::SupplyAudioReads(62);
    RODAK_CHECK(host::WaitAudioReadBlocked());
    RODAK_CHECK(frontend.PlaybackDuckRequested());
    const auto revocation = frontend.PlaybackDuckRevocationEpoch();
    control::SetFeedResult(0);
    for (size_t read : {61U, 62U}) {
        host::BlockAudioReadAt(read);
        host::ReleaseAudioRead();
        RODAK_CHECK(host::WaitAudioReadBlocked());
        RODAK_CHECK_FALSE(frontend.PlaybackDuckRequested());
    }
    RODAK_CHECK(frontend.PlaybackDuckRevocationEpoch() != revocation);
    RODAK_CHECK_EQ(control::FlowSnapshot().resets, 0U);
}

RODAK_TEST("The effective volume epoch invalidates direct requests between capture reads") {
    host::Reset();
    static Frontend::DuckVolume volume;
    volume = {7, 100};
    rodakos::AudioCodecInput input;
    Frontend frontend(input, [] { return 100; }, [] { return volume; });
    frontend.SetPlaybackActive(true);
    frontend.duck_published_ms_.store(static_cast<uint32_t>(observe::NowUs() / 1000));
    frontend.duck_volume_epoch_.store(volume.epoch);
    frontend.duck_epoch_.store(frontend.playback_epoch_.load());
    RODAK_CHECK(frontend.PlaybackDuckRequested());
    volume.effective = 59;
    RODAK_CHECK_FALSE(frontend.PlaybackDuckRequested());
    volume.effective = 80;
    RODAK_CHECK(frontend.PlaybackDuckRequested());
    volume = {8, 100};
    RODAK_CHECK_FALSE(frontend.PlaybackDuckRequested());
    frontend.duck_volume_epoch_.store(volume.epoch);
    RODAK_CHECK(frontend.PlaybackDuckRequested());
}

RODAK_TEST("A late sidechannel result cannot cross a playback edge, expiry or session reset") {
    DirectFixture fixture;
    auto& frontend = fixture.frontend;
    const auto stamp_now = [&] {
        frontend.duck_published_ms_.store(
            static_cast<uint32_t>(observe::NowUs() / 1000), std::memory_order_release);
    };
    RODAK_CHECK_FALSE(frontend.PlaybackDuckRequested());
    frontend.SetPlaybackActive(true);
    const auto epoch = frontend.playback_epoch_.load();
    stamp_now();
    frontend.duck_epoch_.store(epoch);
    RODAK_CHECK(frontend.PlaybackDuckRequested());
    observe::AdvanceUs(260 * kMs);
    RODAK_CHECK_FALSE(frontend.PlaybackDuckRequested());
    stamp_now();
    RODAK_CHECK(frontend.PlaybackDuckRequested());
    frontend.SetPlaybackActive(true);
    RODAK_CHECK(frontend.PlaybackDuckRequested());
    frontend.SetPlaybackActive(false);
    RODAK_CHECK_FALSE(frontend.PlaybackDuckRequested());
    frontend.SetPlaybackActive(true);
    stamp_now();
    frontend.duck_epoch_.store(epoch);
    RODAK_CHECK_FALSE(frontend.PlaybackDuckRequested());
    frontend.duck_epoch_.store(frontend.playback_epoch_.load());
    RODAK_CHECK(frontend.PlaybackDuckRequested());
    const uint32_t revocation_before = frontend.PlaybackDuckRevocationEpoch();
    frontend.ResetAdcHeadroomLocked();
    RODAK_CHECK_FALSE(frontend.PlaybackDuckRequested());
    RODAK_CHECK(frontend.PlaybackDuckRevocationEpoch() > revocation_before);
}
