#include "host_runtime.h"
#include "allocation_probe.h"
#include "delayed_recording_failure.h"
#include "test_framework.h"
#include "task_retirement_host.h"
#include "phone_os/task-retirement.h"
#include "phone_os/audio_output_service.h"
#include "phone_os/realtime_voice_contract.h"
#include "phone_os/voice_assistant_service.h"
#include "phone_os/voice_inbound_event_queue.h"
#include "phone_os/voice_status_light_tracker.h"
#ifndef RODAK_ASSISTANT_LEGACY_BASELINE
#include "phone_os/voice_audio_frontend.h"
#include "phone_os/voice_serial_diagnostics.h"
#include <esp_heap_caps.h>
#include <opus_decoder.h>
#include <opus_encoder.h>
#endif

#include <algorithm>
#include <cJSON.h>
#include <esp_codec_dev.h>
#include <esp_timer.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace rodakos { class MusicPlayerService {}; }

#ifndef RODAK_ASSISTANT_LEGACY_BASELINE
namespace rodakos {
bool HandleVoiceAecDiagnosticCommand(VoiceAudioFrontend&, const std::string&) { return false; }
bool StartWakeEchoDiagnostic(AudioOutputService&, const std::string&, VoiceAudioFrontend*) { return false; }
}  // namespace rodakos
#endif

namespace {
using namespace std::chrono_literals;
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
using rodakos::VoiceInboundEvent;
using rodakos::VoiceInboundEventType;
const std::string kInitialize = R"({"jsonrpc":"2.0","id":"init","method":"initialize","params":{"protocolVersion":"2024-11-05","capabilities":{}}})";
// assistant_io plus assistant_play.
constexpr size_t kInteractionWorkers = 2;

bool WaitUntil(const std::function<bool()>& predicate) {
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) return true;
        std::this_thread::sleep_for(1ms);
    }
    return predicate();
}

std::string Call(int id = 1) {
    return "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) +
        ",\"method\":\"tools/call\",\"params\":{\"name\":\"self.audio_speaker.volume_up\","
        "\"arguments\":{},\"_meta\":{\"rodak/deviceEffect\":{\"effectId\":\"service-effect\","
        "\"parametersHash\":\"" + std::string(64, 'a') + "\"}}}}";
}


class Recorder final : public rodakos::VoiceRecorderService {
public:
    // Production calls Init with the service mutex held.
    bool Init() override { if (on_init) on_init(); return true; }
    void Deinit() override { running = false; if (on_deinit) on_deinit(); }
    bool Start(const rodakos::VoiceRecorderConfig&) override {
        if (!start_ok) return false;
        running = true;
        return true;
    }
    void Stop() override { running = false; }
    bool IsRunning() const override {
        const bool snapshot = running;
        if (on_running_snapshot) on_running_snapshot();
        return snapshot;
    }
    bool PopFrame(rodakos::VoicePcmFrame& frame) override {
        std::lock_guard<std::mutex> lock(frames_mutex);
        if (frames.empty()) { ++empty_polls; return false; }
        frame = std::move(frames.front());
        frames.erase(frames.begin());
        ++popped;
        return true;
    }
    void PushFrame(rodakos::VoicePcmFrame frame) {
        std::lock_guard<std::mutex> lock(frames_mutex);
        frames.push_back(std::move(frame));
    }
    std::mutex frames_mutex;
    std::vector<rodakos::VoicePcmFrame> frames;
    std::atomic<unsigned> popped{0};
    std::atomic<bool> duck{false};
    std::atomic<uint32_t> duck_revocation_epoch{0};
    bool PlaybackDuckRequested() const override { return duck.load(); }
    uint32_t PlaybackDuckRevocationEpoch() const override { return duck_revocation_epoch.load(); }
    const char* name() const override { if (on_name) on_name(); return "esp-sr-multinet"; }
    const char* last_error() const override { return "host recorder error"; }
    // GetState calls name() with the service mutex held.
    std::function<void()> on_name;
    std::function<void()> on_init;
    std::function<void()> on_deinit;
    std::function<void()> on_running_snapshot;
    std::atomic<unsigned> empty_polls{0};
    std::atomic<bool> start_ok{true};
    void FailCapture() { running = false; }
private:
    std::atomic<bool> running{false};
};

class Transport final : public rodakos::VoiceAssistantTransport {
public:
    rodakos::VoiceCredentialPath path = rodakos::VoiceCredentialPath::kCached;
    bool Start() override { return true; }
    bool PrepareInteraction(rodakos::VoiceOpenGuard can_continue = {},
                            rodakos::VoiceStartupObserver startup = {}) override {
        ++prepare_calls;
        if (on_prepare) on_prepare();
        if (can_continue && !can_continue()) return false;
        if (prepare_ok) startup.Mark(rodakos::VoiceStartupObserver::Stage::kCredentialReady, 0, path);
        return prepare_ok;
    }
    void SetSessionAnnounce(uint32_t announce_seq) override {
        if (announce_seq != 0) opened_announces.push_back(announce_seq);
    }
    std::vector<uint32_t> opened_announces;
    bool OpenAudioChannel(rodakos::VoiceOpenGuard can_continue = {},
                          rodakos::VoiceStartupObserver startup = {}) override {
        if (can_continue && !can_continue()) return false;
        ++generation;
        open = true;
        {
            std::lock_guard<std::mutex> lock(mutex);
            session_gate.Clear();
            session_gate.Establish(generation, SessionId(generation));
        }
        startup.Mark(rodakos::VoiceStartupObserver::Stage::kTransportConnected, generation);
        if (on_open) on_open();
        const bool current = !can_continue || can_continue();
        if (current) startup.Mark(rodakos::VoiceStartupObserver::Stage::kSessionReady, generation);
        // Runs after the transport's own last guard check, before the service commits.
        if (after_open) after_open();
        return current;
    }
    void CloseAudioChannel() override {
        if (on_close) on_close();
        open = false;
        std::lock_guard<std::mutex> lock(mutex);
        session_gate.Clear();
    }
    void WaitForAudioChannelClosed() override {}
    bool IsAudioChannelOpen() const override { return open; }
    uint32_t connection_generation() const override { return generation; }
    std::function<void(unsigned)> on_send_audio;
    bool SendAudio(const rodakos::VoiceAudioPacket&, uint32_t expected) override {
        const unsigned send_index = ++audio_sends;
        if (on_send_audio) on_send_audio(send_index);
        return Current(expected);
    }
    bool SendStartListening(rodakos::VoiceListeningMode, uint32_t expected) override {
        ++listen_starts;
        return Current(expected);
    }
    std::atomic<unsigned> input_stops{0};
    std::atomic<unsigned> session_ends{0};
    bool SendStopListening(uint32_t expected) override {
        ++input_stops;
        return Current(expected);
    }
    bool SendSessionEnd(uint32_t expected) override {
        if (!Current(expected)) return false;
        ++session_ends;
        return true;
    }
    bool SendWakeWordDetected(const std::string&, uint32_t expected) override {
        return Current(expected);
    }
    std::function<void()> on_send_abort;
    std::function<void()> on_send_vad_start;
    bool SendAbortSpeaking(rodakos::VoiceAbortReason, uint32_t expected, uint32_t) override {
        if (on_send_abort) on_send_abort();
        ++aborts;
        return Current(expected);
    }
    bool SendVadStart(const char*, uint32_t sequence, uint32_t onset, uint32_t expected,
                      uint32_t epoch) override {
        if (on_send_vad_start) on_send_vad_start();
        {
            std::lock_guard<std::mutex> lock(mutex);
            vad_start_log.emplace_back(sequence, epoch);
            last_vad_onset = onset;
        }
        ++vad_starts;
        return Current(expected);
    }
    bool SendVadEnd(const char*, uint32_t sequence, uint32_t, uint32_t expected,
                    uint32_t epoch) override {
        {
            std::lock_guard<std::mutex> lock(mutex);
            vad_end_log.emplace_back(sequence, epoch);
        }
        ++vad_ends;
        return Current(expected);
    }
    // (sequence, playbackEpoch) of each vad event, in send order.
    using VadLog = std::vector<std::pair<uint32_t, uint32_t>>;
    VadLog VadStarts() {
        std::lock_guard<std::mutex> lock(mutex);
        return vad_start_log;
    }
    VadLog VadEnds() {
        std::lock_guard<std::mutex> lock(mutex);
        return vad_end_log;
    }
    bool SuppressesDeviceVadEvents(uint32_t expected) const override {
        return Current(expected) && suppress_vad;
    }
    bool UsesDeviceAuthoritativeVad(uint32_t expected) const override {
        return Current(expected) && device_authoritative_vad;
    }
    bool SendMcpMessage(const std::string& payload, uint32_t expected) override {
        std::lock_guard<std::mutex> lock(mutex);
        if (!Current(expected)) return false;
        const std::string wire = rodakos::BuildRealtimeVoiceMcpMessage(SessionId(expected), payload);
        Json envelope(cJSON_Parse(wire.c_str()), cJSON_Delete);
        VoiceInboundEvent decoded;
        std::string error;
        if (!rodakos::ParseRealtimeVoiceMcpInbound(
                envelope.get(), expected, session_gate, decoded, error)) return false;
        wire_responses.push_back(wire);
        responses.push_back(std::move(decoded.payload));
        changed.notify_all();
        return true;
    }
    void SetInboundHandler(rodakos::VoiceInboundHandler value) override {
        std::lock_guard<std::mutex> lock(mutex);
        handler = std::move(value);
    }
    const char* name() const override { return "rodak-realtime-voice"; }
    std::string last_error() const override { return "host transport error"; }
    rodakos::VoiceTransportFailure last_failure() const override { return failure; }

    void Emit(const std::string& payload, uint32_t expected = 0) {
        const uint32_t scope = expected == 0 ? generation.load() : expected;
        EmitEnvelope(rodakos::BuildRealtimeVoiceMcpMessage(SessionId(scope), payload), scope);
    }
    bool EmitEnvelope(const std::string& envelope, uint32_t expected = 0) {
        Json root(cJSON_Parse(envelope.c_str()), cJSON_Delete);
        VoiceInboundEvent event;
        std::string error;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!rodakos::ParseRealtimeVoiceMcpInbound(root.get(),
                    expected == 0 ? generation.load() : expected, session_gate, event, error)) {
                return false;
            }
        }
        Deliver(std::move(event));
        return true;
    }
    // 已被旧 transport 捕获、延迟到新 scope 才送出的回调仍由真实 service 再次校验。
    void EmitCaptured(const std::string& payload, uint32_t expected) {
        VoiceInboundEvent event;
        event.type = VoiceInboundEventType::kMcp;
        event.transport_generation = expected;
        event.payload = payload;
        Deliver(std::move(event));
    }
    void FailConnection() {
        VoiceInboundEvent event;
        event.type = VoiceInboundEventType::kError;
        event.transport_generation = generation;
        event.failure.kind = rodakos::VoiceTransportFailureKind::kNetwork;
        event.failure.code = "test_disconnect";
        event.failure.message = "test disconnect";
        event.failure.retryable = true;
        event.failure.transport_generation = generation;
        open = false;
        Deliver(std::move(event));
    }
    void EndSession() {
        VoiceInboundEvent event;
        event.type = VoiceInboundEventType::kSessionFinished;
        event.transport_generation = generation;
        Deliver(std::move(event));
    }
    void SpeakingEvent(VoiceInboundEventType type, uint32_t epoch = 1, std::string text = {}) {
        VoiceInboundEvent event;
        event.type = type;
        event.transport_generation = generation;
        event.playback_epoch = epoch;
        event.payload = std::move(text);
        Deliver(std::move(event));
    }
    void Caption(uint32_t epoch, uint32_t first, uint32_t last, std::string text) {
        VoiceInboundEvent event;
        event.type = VoiceInboundEventType::kCaption;
        event.transport_generation = generation;
        event.playback_epoch = epoch;
        event.payload = std::move(text);
        event.caption_first_audio_seq = first;
        event.caption_last_audio_seq = last;
        Deliver(std::move(event));
    }
    void TurnAccepted() {
        VoiceInboundEvent event;
        event.type = VoiceInboundEventType::kTurnAccepted;
        event.transport_generation = generation;
        Deliver(std::move(event));
    }
    void TurnProgress(rodakos::VoiceTurnStage stage, std::string label = {}) {
        VoiceInboundEvent event;
        event.type = VoiceInboundEventType::kTurnProgress;
        event.transport_generation = generation;
        event.turn_stage = stage;
        event.payload = std::move(label);
        Deliver(std::move(event));
    }
    // One 60 ms TTS frame; the host decoder fills it with `marker`.
    void SpeakingAudio(uint8_t marker, uint32_t epoch = 1, int sample_rate = 16000,
                       uint32_t sequence = 0, uint32_t connection = 0) {
        VoiceInboundEvent event;
        event.type = VoiceInboundEventType::kAudio;
        event.transport_generation = connection ? connection : generation.load();
        event.playback_epoch = epoch;
        event.audio_sequence = sequence;
        event.audio.sample_rate = sample_rate;
        event.audio.frame_duration_ms = 60;
        event.audio.payload = {marker};
        Deliver(std::move(event));
    }
    std::atomic<unsigned> audio_sends{0};
    std::atomic<unsigned> aborts{0};
    std::atomic<unsigned> listen_starts{0};
    std::atomic<unsigned> vad_starts{0};
    std::atomic<uint32_t> last_vad_onset{0};
    std::atomic<unsigned> vad_ends{0};
    std::atomic<bool> suppress_vad{false};
    std::atomic<bool> device_authoritative_vad{false};
    size_t ResponseCount() {
        std::lock_guard<std::mutex> lock(mutex);
        return responses.size();
    }
    std::string WaitResponse(size_t index) {
        std::unique_lock<std::mutex> lock(mutex);
        RODAK_CHECK(changed.wait_for(lock, 3s, [this, index]() {
            return responses.size() > index;
        }));
        return responses[index];
    }
    std::string Exchange(const std::string& payload) {
        const size_t index = ResponseCount();
        Emit(payload);
        return WaitResponse(index);
    }
    std::string WireResponse(size_t index) {
        std::lock_guard<std::mutex> lock(mutex);
        return wire_responses.at(index);
    }
    // The service's registered handler, copied out so a test can arm a fault right before it.
    rodakos::VoiceInboundHandler Handler() {
        std::lock_guard<std::mutex> lock(mutex);
        return handler;
    }

    std::function<void()> on_open;
    std::function<void()> after_open;
    std::function<void()> on_prepare;
    std::function<void()> on_close;
    bool prepare_ok = true;
    unsigned prepare_calls = 0;
    rodakos::VoiceTransportFailure failure;

private:
    static std::string SessionId(uint32_t value) {
        return "host-session-" + std::to_string(value);
    }
    bool Current(uint32_t expected) const { return open && expected == generation; }
    void Deliver(VoiceInboundEvent&& event) {
        rodakos::VoiceInboundHandler callback;
        {
            std::lock_guard<std::mutex> lock(mutex);
            callback = handler;
        }
        if (callback) callback(std::move(event));
    }
    std::atomic<bool> open{false};
    std::atomic<uint32_t> generation{0};
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<std::string> responses;
    std::vector<std::string> wire_responses;
    VadLog vad_start_log;
    VadLog vad_end_log;
    rodakos::VoiceInboundHandler handler;
    rodakos::RealtimeVoiceSessionGate session_gate;
};

struct Fixture {
    Fixture() {
        rodakos_test::ResetTimerOffset();
        fake_codec::Reset();
        rodakos_test::ResetWorkers();
    }
    ~Fixture() {
        rodakos_test::SetAfterSemaphoreGiveHook({});
        rodakos_test::ResumeWorkers();
        service.StopInteraction();
        rodakos_test::JoinWorkers();
        rodakos_test::ResetTimerOffset();
    }
    bool Start() {
        return service.StartInteraction(rodakos::VoiceAssistantTrigger::kWakeWord, "你好达克");
    }
    void StartInitialized() {
        RODAK_CHECK(Start());
        RODAK_CHECK(WaitUntil([&]() { return service.GetState().transport_active; }));
    }

    rodakos::MusicPlayerService music;
    rodakos::AudioOutputService output;
    rodakos::AudioFocusService focus{music, output};
    Transport transport;
    Recorder recorder;
    rodakos::VoiceAssistantService service{focus, transport, recorder, output};
};
}

#ifndef RODAK_ASSISTANT_LEGACY_BASELINE
namespace {
struct ReplayEncoder {
    ReplayEncoder() {
        fake_opus_encoder::encoded = 0;
        fake_opus_encoder::emit_payload = true;
        fake_opus_decoder::samples_per_byte = 320;
    }
    ~ReplayEncoder() {
        fake_opus_encoder::emit_payload = false;
        fake_opus_decoder::samples_per_byte = 960;
    }
};
using Mode = rodakos::VoiceReplayMode;
using Status = rodakos::VoiceReplayStatus;

// The production callback is a plain function pointer. Keep its target alive until
// the fixture has joined both workers, even if an assertion unwinds the test.
struct ReplayResult {
    ReplayResult() { active = this; }
    ~ReplayResult() { active = nullptr; }

    static void Receive(const rodakos::VoiceReplayStats& result) {
        auto& self = *active;
        if (self.on_result) self.on_result();
        self.stats = result;
        ++self.calls;
    }

    inline static ReplayResult* active = nullptr;
    std::function<void()> on_result;
    rodakos::VoiceReplayStats stats;
    std::atomic<unsigned> calls{0};
};
}

RODAK_TEST("offline replay rejects active wake and announce without changing their generation") {
    using M = rodakos::VoiceStartupMilestones;
    Fixture f;
    rodakos::VoiceAudioFrontend frontend;
    const rodakos::VoiceSerialDiagnosticTargets targets{frontend, f.output, f.service};
    for (bool announce : {false, true}) {
        RODAK_CHECK(announce ? f.service.StartAnnounce(20) : f.Start());
        const auto before = f.service.GetStartupMilestones();
        RODAK_CHECK_EQ(before.ms[M::kCaptureReady] == M::kMissing, announce);
        RODAK_CHECK(before.ms[M::kSessionReady] != M::kMissing);
        RODAK_CHECK_FALSE(rodakos::HandleVoiceSerialDiagnosticCommand(targets, "voice_diag jitter"));
        RODAK_CHECK_FALSE(rodakos::HandleVoiceSerialDiagnosticCommand(targets, "voice_diag burst"));
        RODAK_CHECK(rodakos::HandleVoiceSerialDiagnosticCommand(targets, "voice_diag startup"));
        RODAK_CHECK_EQ(before.generation, f.service.GetStartupMilestones().generation);
        RODAK_CHECK_EQ(before.ms, f.service.GetStartupMilestones().ms);
        RODAK_CHECK(f.service.GetState().transport_active);
        f.service.StopInteraction();
    }
}

RODAK_TEST("offline replay preencodes 300 packets and drains both profiles without capture or cloud") {
    ReplayEncoder encoder;
    ReplayResult result;
    rodakos::VoiceStartupMilestones completed;
    Status retry = Status::kIdle;
    bool settled = false;
    Fixture f;
    result.on_result = [&] {
        completed = f.service.GetStartupMilestones();
        settled = f.service.IsIdleForAnnounce() && f.service.ObserveResources().bits == 0;
        // Fail before encoding so the next replay cannot add samples to the completed one.
        fake_heap::fail_next = true;
        retry = f.service.StartPlaybackDiagnostic(Mode::kJitter);
        if (retry != Status::kRunning) fake_heap::fail_next = false;
    };
    rodakos::VoiceAudioFrontend frontend;
    const rodakos::VoiceSerialDiagnosticTargets targets{frontend, f.output, f.service};
    RODAK_CHECK_FALSE(rodakos::HandleVoiceSerialDiagnosticCommand(targets, "voice_diag burst 9"));
    std::atomic<unsigned> cloud{0}, captures{0};
    f.transport.on_open = f.transport.on_close = [&] { ++cloud; };
    f.recorder.on_init = [&] { ++captures; };
    for (auto mode : {Mode::kJitter, Mode::kBurst}) {
        if (mode == Mode::kBurst) {
            RODAK_CHECK(f.output.OpenForOwner("warm", 16000, 1, 16));
            f.output.CloseForOwner("warm");
        }
        fake_opus_encoder::encoded = 0;
        std::atomic<unsigned> first_write{0};
        fake_codec::SetOnWrite([&] {
            if (!first_write.load()) first_write = fake_opus_encoder::encoded.load();
        });
        const auto baseline = fake_heap::live.load();
        const auto psram = fake_heap::psram_requests.load();
        if (mode == Mode::kBurst) {
            RODAK_CHECK_EQ(f.service.StartPlaybackDiagnostic(mode, ReplayResult::Receive), Status::kRunning);
        } else {
            RODAK_CHECK(rodakos::HandleVoiceSerialDiagnosticCommand(targets, "voice_diag jitter"));
        }
        RODAK_CHECK_EQ(f.service.StartPlaybackDiagnostic(mode), Status::kBusy);
        RODAK_CHECK_FALSE(f.Start());
        RODAK_CHECK_FALSE(f.service.StartAnnounce(35));
        const auto until = std::chrono::steady_clock::now() + 12s;
        while (((mode == Mode::kBurst && result.calls == 0) || !f.service.IsIdleForAnnounce()) &&
               std::chrono::steady_clock::now() < until) {
            std::this_thread::sleep_for(10ms);
        }
        fake_codec::SetOnWrite({});
        if (mode == Mode::kBurst) {
            RODAK_CHECK_EQ(result.calls.load(), 1U);
            RODAK_CHECK(settled);
            RODAK_CHECK_EQ(retry, Status::kRunning);
            RODAK_CHECK_EQ(f.service.GetPlaybackDiagnostic().status, Status::kNoMemory);
        }
        const auto s = mode == Mode::kBurst ? result.stats : f.service.GetPlaybackDiagnostic();
        RODAK_CHECK_EQ(s.status, Status::kComplete);
        RODAK_CHECK_EQ(s.mode, mode);
        RODAK_CHECK_EQ(first_write.load(), 300U);
        RODAK_CHECK_EQ(s.submitted, 300U);
        RODAK_CHECK_EQ(s.written, 300U);
        RODAK_CHECK_EQ(s.rx_drops + s.playback_drops, 0U);
        {
            std::lock_guard<std::mutex> lock(fake_codec::written_mutex);
            RODAK_CHECK_EQ(fake_codec::format.sample_rate, 16000U);
            RODAK_CHECK_EQ(fake_codec::written.size(), 6U * 16000U * fake_codec::format.channel);
            RODAK_CHECK(std::any_of(fake_codec::written.begin(), fake_codec::written.end(),
                                   [](int16_t sample) { return sample != 0; }));
            fake_codec::written.clear();
        }
        RODAK_CHECK_EQ(s.underruns, s.reprimes);
        RODAK_CHECK(s.rx_queue_age_max_us && s.decode_max_us && s.speaker_write_max_us);
        RODAK_CHECK_FALSE(fake_codec::open);
        RODAK_CHECK_EQ(f.service.ObserveResources().bits, 0U);
        RODAK_CHECK(fake_heap::psram_requests > psram);
        RODAK_CHECK_EQ(fake_heap::live.load(), baseline);
        RODAK_CHECK_EQ(f.output.IsReady(), mode == Mode::kBurst);
        using M = rodakos::VoiceStartupMilestones;
        const auto m = mode == Mode::kBurst ? completed : f.service.GetStartupMilestones();
        RODAK_CHECK_EQ(m.ms[M::kCaptureReady], M::kMissing);
        RODAK_CHECK_EQ(m.ms[M::kSessionReady], M::kMissing);
        RODAK_CHECK(m.ms[M::kFirstAudioRx] <= m.ms[M::kFirstCodecWrite]);
        RODAK_CHECK(m.ms[M::kFirstCodecWrite] != M::kMissing);
    }
    RODAK_CHECK_EQ(captures.load(), 0U);
    RODAK_CHECK_EQ(f.transport.prepare_calls, 0U);
    RODAK_CHECK_EQ(f.transport.audio_sends.load(), 0U);
    RODAK_CHECK_EQ(cloud.load(), 0U);
}

RODAK_TEST("offline replay reports a failed I/O task creation once after cleanup") {
    ReplayResult result;
    bool idle = false;
    Fixture f;
    result.on_result = [&] { idle = f.service.IsIdleForAnnounce(); };
    retirement_host::SetCreationAllowed(false);
    const auto status = f.service.StartPlaybackDiagnostic(Mode::kBurst, ReplayResult::Receive);
    retirement_host::SetCreationAllowed(true);
    RODAK_CHECK_EQ(status, Status::kTaskError);
    RODAK_CHECK(idle);
    RODAK_CHECK_EQ(result.calls.load(), 1U);
    RODAK_CHECK_EQ(result.stats.status, Status::kTaskError);
    RODAK_CHECK_EQ(result.stats.mode, Mode::kBurst);
    RODAK_CHECK_EQ(f.service.ObserveResources().bits, 0U);
    f.StartInitialized();
    RODAK_CHECK_EQ(f.service.StartPlaybackDiagnostic(Mode::kJitter, ReplayResult::Receive), Status::kBusy);
    RODAK_CHECK_EQ(result.calls.load(), 2U);
    RODAK_CHECK_EQ(result.stats.status, Status::kBusy);
    RODAK_CHECK_EQ(result.stats.mode, Mode::kJitter);
    f.service.StopInteraction();
    RODAK_CHECK_EQ(result.calls.load(), 2U);
}

RODAK_TEST("cold offline replay defers an announce and hands it off on stop") {
    ReplayEncoder encoder;
    std::atomic<unsigned> calls{0};
    rodakos::VoiceAnnounceRecord handed_off;
    Fixture f;
    f.service.SetDeferredAnnounceCallback([&](const rodakos::VoiceAnnounceRecord& record) {
        handed_off = record;
        ++calls;
    });
    RODAK_CHECK_EQ(f.service.StartPlaybackDiagnostic(Mode::kBurst), Status::kRunning);
    const rodakos::VoiceAnnounceRecord record{35, 7, 12, esp_timer_get_time()};
    RODAK_CHECK_EQ(f.service.DeferAnnounceUnlessIdle(record), rodakos::VoiceAnnounceDeferResult::kDeferred);
    RODAK_CHECK_EQ(calls.load(), 0U);
    RODAK_CHECK(f.service.RequestPlaybackDiagnosticStop());
    RODAK_CHECK(WaitUntil([&] { return calls.load() != 0; }));
    RODAK_CHECK(f.service.IsIdleForAnnounce());
    RODAK_CHECK_EQ(calls.load(), 1U);
    RODAK_CHECK_EQ(handed_off.seq, record.seq);
    RODAK_CHECK_EQ(handed_off.binding_epoch, record.binding_epoch);
    RODAK_CHECK_EQ(handed_off.admission, record.admission);
    RODAK_CHECK_EQ(handed_off.admitted_us, record.admitted_us);
}

RODAK_TEST("deinit cancels replay once and drops deferred announcements before a restart") {
    ReplayEncoder encoder;
    ReplayResult result;
    Status retry = Status::kIdle;
    std::atomic<unsigned> announcements{0};
    Fixture f;
    f.service.SetDeferredAnnounceCallback([&](const rodakos::VoiceAnnounceRecord&) { ++announcements; });
    result.on_result = [&] { retry = f.service.StartPlaybackDiagnostic(Mode::kJitter); };
    RODAK_CHECK_EQ(f.service.StartPlaybackDiagnostic(Mode::kBurst, ReplayResult::Receive), Status::kRunning);
    RODAK_CHECK(WaitUntil([&] { return f.service.GetPlaybackDiagnostic().written > 0; }));
    RODAK_CHECK_EQ(f.service.DeferAnnounceUnlessIdle({42, 7, 12, esp_timer_get_time()}),
                   rodakos::VoiceAnnounceDeferResult::kDeferred);
    f.service.Deinit();
    RODAK_CHECK_EQ(result.calls.load(), 1U);
    RODAK_CHECK_EQ(result.stats.status, Status::kCancelled);
    RODAK_CHECK_EQ(retry, Status::kBusy);
    RODAK_CHECK_EQ(f.service.ObserveResources().bits, 0U);
    f.StartInitialized();
    f.service.StopInteraction();
    RODAK_CHECK_EQ(announcements.load(), 0U);
    RODAK_CHECK_EQ(result.calls.load(), 1U);
}

RODAK_TEST("offline replay releases PSRAM after encoder error, allocation failure and cancellation") {
    Fixture f;
    const auto baseline = fake_heap::live.load();
    for (auto expected : {Status::kEncodeError, Status::kNoMemory}) {
        fake_heap::fail_next = expected == Status::kNoMemory;
        RODAK_CHECK_EQ(f.service.StartPlaybackDiagnostic(Mode::kBurst), Status::kRunning);
        RODAK_CHECK(WaitUntil([&] { return f.service.IsIdleForAnnounce(); }));
        RODAK_CHECK_EQ(f.service.GetPlaybackDiagnostic().status, expected);
        RODAK_CHECK_EQ(fake_heap::live.load(), baseline);
    }
    ReplayEncoder encoder;
    rodakos::VoiceAudioFrontend frontend;
    const rodakos::VoiceSerialDiagnosticTargets targets{frontend, f.output, f.service};
    RODAK_CHECK_EQ(f.service.StartPlaybackDiagnostic(Mode::kBurst), Status::kRunning);
    RODAK_CHECK(WaitUntil([&] { return f.service.GetPlaybackDiagnostic().written > 0; }));
    RODAK_CHECK(rodakos::HandleVoiceSerialDiagnosticCommand(targets, "stop"));
    RODAK_CHECK(WaitUntil([&] { return f.service.IsIdleForAnnounce(); }));
    RODAK_CHECK_EQ(f.service.GetPlaybackDiagnostic().status, Status::kCancelled);
    RODAK_CHECK_EQ(fake_heap::live.load(), baseline);
    f.StartInitialized();
    RODAK_CHECK_FALSE(f.service.RequestPlaybackDiagnosticStop());
    RODAK_CHECK(f.service.GetState().transport_active);
}

RODAK_TEST("offline replay reports output failure and restores a cold output before retry") {
    ReplayEncoder encoder;
    Fixture f;
    const auto baseline = fake_heap::live.load();
    fake_codec::required_sample_rate = 48000;
    RODAK_CHECK_EQ(f.service.StartPlaybackDiagnostic(Mode::kJitter), Status::kRunning);
    RODAK_CHECK(WaitUntil([&] { return f.service.IsIdleForAnnounce(); }));
    fake_codec::required_sample_rate = 0;
    const auto result = f.service.GetPlaybackDiagnostic();
    RODAK_CHECK_EQ(result.status, Status::kOutputError);
    RODAK_CHECK_EQ(result.written, 0U);
    RODAK_CHECK_FALSE(f.output.IsReady());
    RODAK_CHECK_EQ(fake_heap::live.load(), baseline);
    RODAK_CHECK_EQ(f.service.ObserveResources().bits, 0U);
    f.StartInitialized();
}

RODAK_TEST("blocked offline speaker counts queue drops and a cancelled write never marks startup") {
    using M = rodakos::VoiceStartupMilestones;
    ReplayEncoder encoder;
    ReplayResult result;
    Fixture f;
    const auto baseline = fake_heap::live.load();
    retirement_host::Gate write_gate;
    std::atomic<bool> hold{true};
    fake_codec::SetOnWrite([&] { if (hold.exchange(false)) write_gate.Enter(); });
    const auto started = f.service.StartPlaybackDiagnostic(Mode::kBurst, ReplayResult::Receive);
    const bool writing = write_gate.Wait();
    rodakos::VoiceReplayStats stalled;
    const bool overflow = WaitUntil([&] {
        stalled = f.service.GetPlaybackDiagnostic();
        // Wait until the current arrival batch has also finished decoding.
        return stalled.playback_drops && stalled.submitted == 1U + 50U + stalled.playback_drops;
    });
    std::thread stop([&] { f.service.StopInteraction(); });
    const bool stopping = WaitUntil([&] { return f.service.GetState().stopping; });
    const bool io_exited = WaitUntil([] { return retirement_host::Snapshot().task_deletes == 1; });
    const auto calls_before_write_returned = result.calls.load();
    write_gate.Release();
    stop.join();
    fake_codec::SetOnWrite({});
    RODAK_CHECK_EQ(started, Status::kRunning);
    RODAK_CHECK(writing && overflow && stopping && io_exited);
    RODAK_CHECK_EQ(calls_before_write_returned, 0U);
    RODAK_CHECK_EQ(result.calls.load(), 1U);
    RODAK_CHECK_EQ(stalled.rx_drops, 0U);
    RODAK_CHECK_EQ(stalled.underruns, 0U);
    RODAK_CHECK_EQ(stalled.written, 0U);
    RODAK_CHECK_EQ(stalled.submitted, 1U + 50U + stalled.playback_drops);
    const auto stopped = f.service.GetPlaybackDiagnostic();
    RODAK_CHECK_EQ(stopped.status, Status::kCancelled);
    RODAK_CHECK_EQ(stopped.written, 0U);
    RODAK_CHECK(stopped.speaker_write_max_us > 0);
    RODAK_CHECK_EQ(result.stats.status, stopped.status);
    RODAK_CHECK_EQ(result.stats.written, stopped.written);
    RODAK_CHECK_EQ(result.stats.speaker_write_max_us, stopped.speaker_write_max_us);
    RODAK_CHECK_EQ(f.service.GetStartupMilestones().ms[M::kFirstCodecWrite], M::kMissing);
    RODAK_CHECK_EQ(fake_heap::live.load(), baseline);
    RODAK_CHECK_EQ(f.service.ObserveResources().bits, 0U);
}

RODAK_TEST("startup timestamps are first-only, allocation free and retained across shutdown") {
    using M = rodakos::VoiceStartupMilestones;
    Fixture f;
    RODAK_CHECK_EQ(f.service.GetStartupMilestones().ms[M::kAccepted], M::kMissing);
    f.transport.path = rodakos::VoiceCredentialPath::kRefreshed;
    f.transport.on_open = [&] {
        const auto s = f.service.GetStartupMilestones();
        RODAK_CHECK(s.ms[M::kTransportConnected] != M::kMissing);
        RODAK_CHECK_EQ(s.ms[M::kSessionReady], M::kMissing);
        std::this_thread::sleep_for(2ms);
    };
    f.StartInitialized();
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted);
    f.transport.SpeakingAudio(1);
    RODAK_CHECK(WaitUntil([&] {
        return f.service.GetStartupMilestones().ms[M::kFirstCodecWrite] != M::kMissing;
    }));
    rodakos_test::BeginAllocationProbe();
    const auto s = f.service.GetStartupMilestones();
    const auto allocations = rodakos_test::EndAllocationProbe();
    RODAK_CHECK_EQ(allocations.count, 0U);
    RODAK_CHECK_EQ(s.credential_path, rodakos::VoiceCredentialPath::kRefreshed);
    RODAK_CHECK_EQ(s.ms[M::kAccepted], 0U);
    RODAK_CHECK(std::is_sorted(s.ms.begin(), s.ms.end()));
    RODAK_CHECK(s.ms[M::kSessionReady] > s.ms[M::kTransportConnected]);
    f.transport.SpeakingAudio(2);
    f.service.StopInteraction();
    RODAK_CHECK_EQ(f.service.GetStartupMilestones().ms, s.ms);
}

RODAK_TEST("cancelled handshake and reconnect isolate startup timestamps and stale audio") {
    using M = rodakos::VoiceStartupMilestones;
    Fixture f;
    f.transport.on_open = [&] { f.service.StopInteraction(); };
    RODAK_CHECK_FALSE(f.Start());
    const auto cancelled = f.service.GetStartupMilestones();
    RODAK_CHECK(cancelled.ms[M::kTransportConnected] != M::kMissing);
    RODAK_CHECK_EQ(cancelled.ms[M::kSessionReady], M::kMissing);
    f.transport.on_open = {};
    f.StartInitialized();
    const auto before = f.service.GetStartupMilestones();
    RODAK_CHECK(before.generation != cancelled.generation);
    RODAK_CHECK_EQ(before.credential_path, rodakos::VoiceCredentialPath::kCached);
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted);
    f.transport.SpeakingAudio(3);
    RODAK_CHECK(WaitUntil([&] {
        return f.service.GetStartupMilestones().ms[M::kFirstCodecWrite] != M::kMissing;
    }));
    f.transport.FailConnection();
    RODAK_CHECK(WaitUntil([&] {
        return f.transport.connection_generation() != before.transport_generation &&
               f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kListening;
    }));
    f.transport.SpeakingAudio(4, 1, 16000, 1, before.transport_generation);
    const auto next = f.service.GetStartupMilestones();
    RODAK_CHECK_EQ(next.generation, before.generation);
    RODAK_CHECK_EQ(next.transport_generation, f.transport.connection_generation());
    RODAK_CHECK_EQ(next.ms[M::kCredentialReady], before.ms[M::kCredentialReady]);
    RODAK_CHECK(next.ms[M::kSessionReady] != M::kMissing);
    RODAK_CHECK_EQ(next.ms[M::kFirstAudioRx], M::kMissing);
    RODAK_CHECK_EQ(next.ms[M::kFirstCodecWrite], M::kMissing);
    f.service.StopInteraction();
    f.transport.prepare_ok = false;
    RODAK_CHECK_FALSE(f.Start());
    const auto failed = f.service.GetStartupMilestones();
    RODAK_CHECK(failed.ms[M::kCaptureReady] != M::kMissing);
    RODAK_CHECK_EQ(failed.ms[M::kCredentialReady], M::kMissing);
    RODAK_CHECK_EQ(failed.transport_generation, 0U);
}

RODAK_TEST("phase snapshot follows real assistant phases without allocating diagnostic strings") {
    Fixture f;
    const std::string long_message(1024, 'm');
    const auto check_phase = [&](rodakos::VoiceAssistantPhase expected) {
        rodakos_test::BeginAllocationProbe();
        const auto phase = f.service.GetPhaseSnapshot();
        const auto narrow = rodakos_test::EndAllocationProbe();
        RODAK_CHECK_EQ(phase, expected);
        RODAK_CHECK_EQ(narrow.count, 0u);
        rodakos_test::BeginAllocationProbe();
        const auto full = f.service.GetState();
        const auto copied = rodakos_test::EndAllocationProbe();
        RODAK_CHECK_EQ(full.phase, phase);
        RODAK_CHECK(copied.count > 0);
        if (expected != rodakos::VoiceAssistantPhase::kIdle) {
            RODAK_CHECK_EQ(full.message, long_message);
            RODAK_CHECK(copied.bytes >= long_message.size() + 1);
        }
    };
    RODAK_CHECK_FALSE(f.service.GetState().initialized);
    check_phase(rodakos::VoiceAssistantPhase::kIdle);
    RODAK_CHECK(f.service.Init());
    check_phase(rodakos::VoiceAssistantPhase::kIdle);
    f.service.MarkConnecting(long_message.c_str());
    check_phase(rodakos::VoiceAssistantPhase::kConnecting);
    f.service.MarkListening(long_message.c_str());
    check_phase(rodakos::VoiceAssistantPhase::kListening);
    f.service.MarkSpeaking(long_message.c_str());
    check_phase(rodakos::VoiceAssistantPhase::kSpeaking);
    f.service.MarkError(long_message);
    check_phase(rodakos::VoiceAssistantPhase::kError);
    f.service.Deinit();
    check_phase(rodakos::VoiceAssistantPhase::kIdle);
}

RODAK_TEST("empty capture queue keeps the real assistant listening while recorder runs") {
    Fixture f;
    f.StartInitialized();
    const auto before = f.recorder.empty_polls.load();
    RODAK_CHECK(WaitUntil([&] { return f.recorder.empty_polls.load() >= before + 3; }));
    const auto state = f.service.GetState();
    RODAK_CHECK_EQ(state.phase, rodakos::VoiceAssistantPhase::kListening);
    RODAK_CHECK(state.recorder_active && state.transport_active && state.focus_active);
    RODAK_CHECK_FALSE(state.stopping);
}

RODAK_TEST("local realtime exit ends only the active session without submitting the tail") {
    Fixture f;
    f.StartInitialized();
    f.service.StopInteraction();
    f.service.StopInteraction();
    RODAK_CHECK_EQ(f.transport.session_ends.load(), 1U);
    RODAK_CHECK_EQ(f.transport.input_stops.load(), 0U);
}

RODAK_TEST("peer session end closes without echoing a session or input stop") {
    Fixture f;
    f.StartInitialized();
    f.transport.EndSession();
    RODAK_CHECK(WaitUntil([&] { return !f.service.GetState().transport_active; }));
    f.service.StopInteraction();
    RODAK_CHECK_EQ(f.transport.session_ends.load(), 0U);
    RODAK_CHECK_EQ(f.transport.input_stops.load(), 0U);
}

RODAK_TEST("terminal capture failure exits real listening and speaking then permits restart") {
    for (const bool speaking : {false, true}) {
        Fixture f;
        f.StartInitialized();
        if (speaking) f.service.MarkSpeaking("Speaking");
        f.recorder.FailCapture();
        const bool failed = WaitUntil([&] {
            const auto state = f.service.GetState();
            return state.phase == rodakos::VoiceAssistantPhase::kError && !state.stopping;
        });
        const auto state = f.service.GetState();
        RODAK_CHECK(failed);
        RODAK_CHECK_EQ(state.message, "Voice capture stopped unexpectedly");
        RODAK_CHECK_EQ(state.diagnostic, rodakos::CloudDiagnosticCode::kVoiceUnavailable);
        RODAK_CHECK_FALSE(state.recorder_active || state.transport_active || state.focus_active);
        RODAK_CHECK_FALSE(f.transport.IsAudioChannelOpen());
        RODAK_CHECK_EQ(f.transport.session_ends.load(), 0U);
        RODAK_CHECK_EQ(f.transport.input_stops.load(), 0U);
        RODAK_CHECK(f.Start());
        RODAK_CHECK_EQ(f.service.GetPhaseSnapshot(), rodakos::VoiceAssistantPhase::kListening);
    }
}

RODAK_TEST("normal Stop wins over a delayed terminal recorder observation") {
    Fixture f;
    retirement_host::Gate observation;
    std::atomic<bool> armed{false};
    f.recorder.on_running_snapshot = [&] {
        if (retirement_host::IsWorkerTask() && armed.exchange(false)) observation.Enter();
    };
    f.StartInitialized();
    RODAK_CHECK(rodakos_test::PauseWorkers());
    f.recorder.FailCapture();
    armed = true;
    rodakos_test::ResumeWorkers();
    const bool observed = observation.Wait();
    std::thread stop([&] { f.service.StopInteraction(); });
    const bool stopping = WaitUntil([&] { return f.service.GetState().stopping; });
    observation.Release();
    stop.join();
    f.recorder.on_running_snapshot = {};
    const auto state = f.service.GetState();
    RODAK_CHECK(observed && stopping);
    RODAK_CHECK_EQ(state.phase, rodakos::VoiceAssistantPhase::kIdle);
    RODAK_CHECK_EQ(state.message, "Ready");
    RODAK_CHECK_FALSE(state.stopping || state.focus_active || state.recorder_active);
}

RODAK_TEST("delayed capture failure endpoint rejects an old transport after real reconnect") {
    Fixture f;
    uint32_t interaction = 0;
    RODAK_CHECK(f.service.StartInteraction(
        rodakos::VoiceAssistantTrigger::kWakeWord, "", {}, &interaction));
    const auto old_transport = f.transport.connection_generation();
    f.transport.FailConnection();
    RODAK_CHECK(WaitUntil([&] {
        return f.transport.connection_generation() != old_transport &&
               f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kListening;
    }));
    uint32_t unchanged_interaction = 0;
    RODAK_CHECK(f.service.StartInteraction(
        rodakos::VoiceAssistantTrigger::kWakeWord, "", {}, &unchanged_interaction));
    RODAK_CHECK_EQ(unchanged_interaction, interaction);
    rodakos_test::SubmitDelayedRecordingFailure(f.service, interaction, old_transport);
    const auto state = f.service.GetState();
    RODAK_CHECK_EQ(state.phase, rodakos::VoiceAssistantPhase::kListening);
    RODAK_CHECK(state.transport_active && state.recorder_active && state.focus_active);
    RODAK_CHECK_FALSE(state.stopping);
}

RODAK_TEST("delayed capture failure endpoint rejects an old interaction after restart") {
    Fixture f;
    uint32_t old_interaction = 0, new_interaction = 0;
    RODAK_CHECK(f.service.StartInteraction(
        rodakos::VoiceAssistantTrigger::kWakeWord, "", {}, &old_interaction));
    const auto old_transport = f.transport.connection_generation();
    f.service.StopInteraction();
    RODAK_CHECK(f.service.StartInteraction(
        rodakos::VoiceAssistantTrigger::kWakeWord, "", {}, &new_interaction));
    RODAK_CHECK_NE(old_interaction, new_interaction);
    rodakos_test::SubmitDelayedRecordingFailure(f.service, old_interaction, old_transport);
    const auto state = f.service.GetState();
    RODAK_CHECK_EQ(state.phase, rodakos::VoiceAssistantPhase::kListening);
    RODAK_CHECK(state.transport_active && state.recorder_active && state.focus_active);
    RODAK_CHECK_FALSE(state.stopping);
}

namespace {
using Observation = rodakos::VoiceAssistantService::ResourceObservation;
constexpr uint32_t kAllActive = Observation::kFocus | Observation::kTransport |
                                Observation::kRecorder;

uint32_t LegacyBits(const rodakos::VoiceAssistantState& state) {
    return (state.focus_active ? Observation::kFocus : 0U) |
           (state.transport_active ? Observation::kTransport : 0U) |
           (state.recorder_active ? Observation::kRecorder : 0U);
}

uint32_t ResourceBits(uint32_t bits) { return bits & kAllActive; }

// A settled observation must equal the legacy flags exactly.
bool SettledAndMatches(const rodakos::VoiceAssistantService& service,
                       const rodakos::VoiceAssistantState& state, uint32_t expected) {
    const uint32_t bits = service.ObserveResources().bits;
    return bits == expected && LegacyBits(state) == expected && !state.stopping;
}

// Recorder::name() runs inside GetState's critical section, so the word read there must already
// carry every flag GetState copies in that same section.
struct CoherenceProbe {
    explicit CoherenceProbe(Fixture& fixture) : f(fixture) {
        f.recorder.on_name = [this] { probed_bits = f.service.ObserveResources().bits; probed = true; };
    }
    ~CoherenceProbe() {
        rodakos_test::SetAfterSemaphoreGiveHook({});
        f.recorder.on_name = {};
    }
    void Sample() {
        probed = false;
        const auto state = f.service.GetState();
        if (!probed) { ++mismatches; return; }
        ++samples;
        const bool unsettled = (probed_bits & Observation::kUnsettled) != 0;
        if (ResourceBits(probed_bits) != LegacyBits(state) || (state.stopping && !unsettled)) {
            if (mismatches.fetch_add(1) == 0) first_bad = probed_bits | (LegacyBits(state) << 8);
        }
        if (unsettled) ++unsettled_samples;
    }
    void SampleEveryUnlock() {
        rodakos_test::SetAfterSemaphoreGiveHook([this] { Sample(); });
    }
    Fixture& f;
    static thread_local uint32_t probed_bits;
    static thread_local bool probed;
    std::atomic<unsigned> samples{0};
    std::atomic<unsigned> unsettled_samples{0};
    std::atomic<unsigned> mismatches{0};
    std::atomic<uint32_t> first_bad{0};
};
thread_local uint32_t CoherenceProbe::probed_bits = 0;
thread_local bool CoherenceProbe::probed = false;
}  // namespace

RODAK_TEST("resource observation answers while Init pauses with the service lock held") {
    Fixture f;
    constexpr auto kBound = 2s;
    std::atomic<bool> observed{false}, observed_while_held{false};
    std::atomic<bool> locked_getter_returned{false}, owner_released{false};
    std::atomic<uint32_t> held_bits{0xFFFFFFFFU};
    std::atomic<bool> locked_getter_blocked{false};
    std::thread reader, locked_getter;
    // The owner stays inside recorder Init, holding the mutex, until the reader answers.
    f.recorder.on_init = [&] {
        locked_getter = std::thread([&] {
            (void)f.service.GetPhaseSnapshot();
            locked_getter_returned = true;
        });
        reader = std::thread([&] {
            held_bits = f.service.ObserveResources().bits;
            observed = true;
        });
        const auto deadline = std::chrono::steady_clock::now() + kBound;
        while (!observed.load() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(1ms);
        }
        std::this_thread::sleep_for(50ms);
        observed_while_held = observed.load();
        locked_getter_blocked = !locked_getter_returned.load();
        owner_released = true;
    };
    RODAK_CHECK(f.service.ObserveResources().bits == 0U);
    RODAK_CHECK(f.service.Init());
    f.recorder.on_init = {};
    reader.join();
    locked_getter.join();
    std::cout << "HELD_LOCK_OBSERVATION observed_while_held=" << observed_while_held.load()
              << " bits=" << held_bits.load()
              << " lock_taking_getter_blocked=" << locked_getter_blocked.load() << std::endl;
    RODAK_CHECK(owner_released.load());
    RODAK_CHECK(observed_while_held.load());
    RODAK_CHECK(locked_getter_blocked.load());
    RODAK_CHECK(locked_getter_returned.load());
    // Unsettled init claims no resource it has not committed.
    RODAK_CHECK_EQ(held_bits.load(), Observation::kUnsettled);
    RODAK_CHECK(SettledAndMatches(f.service, f.service.GetState(), 0U));

    std::atomic<uint32_t> deinit_bits{0};
    f.recorder.on_deinit = [&] { deinit_bits = f.service.ObserveResources().bits; };
    f.service.Deinit();
    f.recorder.on_deinit = {};
    RODAK_CHECK_EQ(deinit_bits.load(), Observation::kUnsettled);
    RODAK_CHECK(SettledAndMatches(f.service, f.service.GetState(), 0U));
}

RODAK_TEST("resource observation follows wake admission flags and settles to legacy state") {
    Fixture f;
    std::atomic<uint32_t> prepare_bits{0}, prepare_legacy{0xFF}, open_bits{0}, open_legacy{0xFF};
    f.transport.on_prepare = [&] {
        prepare_bits = f.service.ObserveResources().bits;
        prepare_legacy = LegacyBits(f.service.GetState());
    };
    f.transport.on_open = [&] {
        open_bits = f.service.ObserveResources().bits;
        open_legacy = LegacyBits(f.service.GetState());
    };
    RODAK_CHECK(f.Start());
    f.transport.on_prepare = {};
    f.transport.on_open = {};
    RODAK_CHECK_EQ(prepare_bits.load(), Observation::kUnsettled | Observation::kRecorder);
    RODAK_CHECK_EQ(prepare_legacy.load(), Observation::kRecorder);
    RODAK_CHECK_EQ(open_bits.load(),
                   Observation::kUnsettled | Observation::kFocus | Observation::kRecorder);
    RODAK_CHECK_EQ(open_legacy.load(), Observation::kFocus | Observation::kRecorder);
    RODAK_CHECK(SettledAndMatches(f.service, f.service.GetState(), kAllActive));
    f.service.StopInteraction();
    RODAK_CHECK(SettledAndMatches(f.service, f.service.GetState(), 0U));
}

RODAK_TEST("resource observation follows announce flags without a recorder claim") {
    Fixture f;
    std::atomic<uint32_t> prepare_bits{0xFF}, open_bits{0}, open_legacy{0xFF};
    f.transport.on_prepare = [&] { prepare_bits = f.service.ObserveResources().bits; };
    f.transport.on_open = [&] {
        open_bits = f.service.ObserveResources().bits;
        open_legacy = LegacyBits(f.service.GetState());
    };
    RODAK_CHECK(f.service.StartAnnounce(7));
    f.transport.on_prepare = {};
    f.transport.on_open = {};
    RODAK_CHECK_EQ(prepare_bits.load(), Observation::kUnsettled);
    RODAK_CHECK_EQ(open_bits.load(), Observation::kUnsettled | Observation::kFocus);
    RODAK_CHECK_EQ(open_legacy.load(), Observation::kFocus);
    const auto state = f.service.GetState();
    RODAK_CHECK(state.announce);
    RODAK_CHECK(SettledAndMatches(f.service, state,
                                  Observation::kFocus | Observation::kTransport));
    f.service.StopInteraction();
    RODAK_CHECK_EQ(f.transport.session_ends.load(), 0U);
    RODAK_CHECK_EQ(f.transport.input_stops.load(), 0U);
    RODAK_CHECK(SettledAndMatches(f.service, f.service.GetState(), 0U));
}

RODAK_TEST("resource observation drops transport during real reconnect and restores it") {
    Fixture f;
    f.StartInitialized();
    const auto old_transport = f.transport.connection_generation();
    std::atomic<uint32_t> reopen_bits{0}, reopen_legacy{0xFF};
    f.transport.on_open = [&] {
        reopen_bits = f.service.ObserveResources().bits;
        reopen_legacy = LegacyBits(f.service.GetState());
    };
    f.transport.FailConnection();
    RODAK_CHECK(WaitUntil([&] {
        return f.transport.connection_generation() != old_transport &&
               f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kListening;
    }));
    f.transport.on_open = {};
    RODAK_CHECK_EQ(reopen_bits.load(),
                   Observation::kUnsettled | Observation::kFocus | Observation::kRecorder);
    RODAK_CHECK_EQ(reopen_legacy.load(), Observation::kFocus | Observation::kRecorder);
    RODAK_CHECK(SettledAndMatches(f.service, f.service.GetState(), kAllActive));
}

RODAK_TEST("resource observation settles after startup failures and a later retry") {
    Fixture f;
    f.recorder.start_ok = false;
    RODAK_CHECK_FALSE(f.Start());
    auto state = f.service.GetState();
    RODAK_CHECK_EQ(state.phase, rodakos::VoiceAssistantPhase::kError);
    RODAK_CHECK(SettledAndMatches(f.service, state, 0U));
    f.recorder.start_ok = true;

    // Preparation fails after the recorder was admitted, from the start task itself.
    f.transport.prepare_ok = false;
    f.transport.failure = {rodakos::VoiceTransportFailureKind::kConfiguration,
        "credential_refresh_failed", "", false, 0, rodakos::CloudDiagnosticCode::kRefreshFailed};
    RODAK_CHECK_FALSE(f.Start());
    state = f.service.GetState();
    RODAK_CHECK_EQ(state.phase, rodakos::VoiceAssistantPhase::kError);
    RODAK_CHECK(SettledAndMatches(f.service, state, 0U));
    f.transport.prepare_ok = true;

    f.StartInitialized();
    RODAK_CHECK(SettledAndMatches(f.service, f.service.GetState(), kAllActive));
}

RODAK_TEST("resource observation keeps flags through cleanup and clears them as one group") {
    Fixture f;
    f.StartInitialized();
    std::atomic<uint32_t> closing_bits{0}, closing_legacy{0xFF};
    std::atomic<bool> closing_stopping{false};
    f.transport.on_close = [&] {
        closing_bits = f.service.ObserveResources().bits;
        const auto state = f.service.GetState();
        closing_legacy = LegacyBits(state);
        closing_stopping = state.stopping;
    };
    f.service.StopInteraction();
    f.transport.on_close = {};
    RODAK_CHECK(closing_stopping.load());
    RODAK_CHECK_EQ(closing_bits.load(), Observation::kUnsettled | kAllActive);
    RODAK_CHECK_EQ(closing_legacy.load(), kAllActive);
    RODAK_CHECK(SettledAndMatches(f.service, f.service.GetState(), 0U));
}

RODAK_TEST("old interaction and transport cleanups cannot publish over a newer observation") {
    Fixture f;
    uint32_t old_interaction = 0, interaction = 0;
    RODAK_CHECK(f.service.StartInteraction(
        rodakos::VoiceAssistantTrigger::kWakeWord, "", {}, &old_interaction));
    const auto first_transport = f.transport.connection_generation();
    f.service.StopInteraction();
    RODAK_CHECK(f.service.StartInteraction(
        rodakos::VoiceAssistantTrigger::kWakeWord, "", {}, &interaction));
    rodakos_test::SubmitDelayedRecordingFailure(f.service, old_interaction, first_transport);
    RODAK_CHECK(SettledAndMatches(f.service, f.service.GetState(), kAllActive));

    const auto old_transport = f.transport.connection_generation();
    f.transport.FailConnection();
    RODAK_CHECK(WaitUntil([&] {
        return f.transport.connection_generation() != old_transport &&
               f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kListening;
    }));
    rodakos_test::SubmitDelayedRecordingFailure(f.service, interaction, old_transport);
    RODAK_CHECK(SettledAndMatches(f.service, f.service.GetState(), kAllActive));
}

RODAK_TEST("resource observation is coherent with locked flags at every real unlock") {
    Fixture f;
    CoherenceProbe probe(f);
    probe.SampleEveryUnlock();
    RODAK_CHECK(f.service.Init());
    f.transport.prepare_ok = false;
    f.transport.failure = {rodakos::VoiceTransportFailureKind::kConfiguration,
        "credential_refresh_failed", "", false, 0, rodakos::CloudDiagnosticCode::kRefreshFailed};
    RODAK_CHECK_FALSE(f.Start());
    f.transport.prepare_ok = true;
    RODAK_CHECK(f.Start());
    const auto old_transport = f.transport.connection_generation();
    f.transport.FailConnection();
    RODAK_CHECK(WaitUntil([&] {
        return f.transport.connection_generation() != old_transport &&
               f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kListening;
    }));
    f.service.StopInteraction();
    RODAK_CHECK(f.service.StartAnnounce(9));
    f.service.StopInteraction();
    f.service.Deinit();
    rodakos_test::SetAfterSemaphoreGiveHook({});
    std::cout << "COHERENCE samples=" << probe.samples.load()
              << " unsettled=" << probe.unsettled_samples.load()
              << " mismatches=" << probe.mismatches.load() << std::endl;
    RODAK_CHECK_EQ(probe.mismatches.load(), 0u);
    RODAK_CHECK(probe.samples.load() > 50u);
    RODAK_CHECK(probe.unsettled_samples.load() > 0u);
    RODAK_CHECK(SettledAndMatches(f.service, f.service.GetState(), 0U));
}

#endif

RODAK_TEST("Voice service ignores MCP messages and never changes volume through them") {
    Fixture f;
    f.transport.on_open = [&]() {
        f.transport.Emit(kInitialize);
        f.transport.Emit(Call());
    };
    f.StartInitialized();
    f.transport.Emit(kInitialize);
    f.transport.Emit(Call(2));
    // 入站事件按序处理：会话结束生效时，前面的 MCP 消息必然已经处理完。
    f.transport.EndSession();
    RODAK_CHECK(WaitUntil([&]() {
        const auto state = f.service.GetState();
        return state.phase == rodakos::VoiceAssistantPhase::kIdle && !state.stopping;
    }));
    RODAK_CHECK_EQ(f.transport.ResponseCount(), 0u);
    RODAK_CHECK_EQ(f.output.volume(), 60);
    RODAK_CHECK_EQ(fake_codec::volume_writes, 0);
}

RODAK_TEST("Voice diagnostics distinguish preparation failures without exposing backend messages") {
    using rodakos::CloudDiagnosticCode;
    for (auto code : {CloudDiagnosticCode::kUnconfigured, CloudDiagnosticCode::kCredentialsRejected,
                      CloudDiagnosticCode::kCredentialsExpired, CloudDiagnosticCode::kRefreshFailed,
                      CloudDiagnosticCode::kNetworkUnavailable, CloudDiagnosticCode::kVoiceUnavailable}) {
        Fixture f;
        RODAK_CHECK(f.service.Init());
        RODAK_CHECK_EQ(f.transport.prepare_calls, 0U);
        RODAK_CHECK_EQ(f.transport.connection_generation(), 0U);
        f.transport.prepare_ok = false;
        f.transport.failure = {rodakos::VoiceTransportFailureKind::kConfiguration,
            "credential_refresh_failed", "raw-secret-token-response", false, 0, code};
        RODAK_CHECK_FALSE(f.Start());
        const auto state = f.service.GetState();
        RODAK_CHECK_EQ(state.phase, rodakos::VoiceAssistantPhase::kError);
        RODAK_CHECK_EQ(state.diagnostic, code);
        RODAK_CHECK_EQ(state.message, rodakos::CloudDiagnosticTitle(code));
        RODAK_CHECK_EQ(f.transport.connection_generation(), 0U);
        RODAK_CHECK_FALSE(f.recorder.IsRunning());
        f.transport.prepare_ok = true;
        RODAK_CHECK(f.Start());
        RODAK_CHECK_EQ(f.service.GetState().phase, rodakos::VoiceAssistantPhase::kListening);
        RODAK_CHECK_EQ(f.service.GetState().diagnostic, CloudDiagnosticCode::kReady);
    }
}

RODAK_TEST("Stopping during credential preparation cannot publish a stale error or open voice") {
    Fixture f;
    f.transport.on_prepare = [&] { f.service.StopInteraction(); };
    f.transport.failure = {rodakos::VoiceTransportFailureKind::kCancelled,
                          "prepare_cancelled", "raw-secret-token-response", false};
    RODAK_CHECK_FALSE(f.Start());
    RODAK_CHECK_EQ(f.service.GetState().phase, rodakos::VoiceAssistantPhase::kIdle);
    RODAK_CHECK_EQ(f.transport.connection_generation(), 0U);
    RODAK_CHECK_FALSE(f.recorder.IsRunning());
    f.transport.on_prepare = {};
    RODAK_CHECK(f.Start());
}

RODAK_TEST("before-transport callback runs after capture starts and before credential preparation") {
    Fixture f;
    std::vector<std::string> order;
    f.service.SetBeforeTransportCallback([&] {
        order.push_back(f.recorder.IsRunning() ? "before:recording" : "before:idle");
    });
    f.transport.on_prepare = [&] { order.push_back("prepare"); };
    RODAK_CHECK(f.Start());
    RODAK_CHECK_EQ(order.size(), 2U);
    RODAK_CHECK_EQ(order[0], std::string("before:recording"));
    RODAK_CHECK_EQ(order[1], std::string("prepare"));
    f.service.StopInteraction();

    // A Stop that lands while the callback runs (Camera teardown can take ~300 ms)
    // must keep the transport closed.
    order.clear();
    f.service.SetBeforeTransportCallback([&] { f.service.StopInteraction(); });
    RODAK_CHECK_FALSE(f.Start());
    RODAK_CHECK(order.empty());
    RODAK_CHECK_EQ(f.service.GetState().phase, rodakos::VoiceAssistantPhase::kIdle);
    RODAK_CHECK_FALSE(f.recorder.IsRunning());
}

RODAK_TEST("retirement assistant exits without allocating an IDF cleanup task") {
    Fixture f;
    f.StartInitialized();
    const auto before = retirement_host::Snapshot();
    std::cout << "ASSISTANT_IO_STARTED_REAL_SERVICE" << std::endl;
    f.service.StopInteraction();
    const auto after = retirement_host::Snapshot();
    RODAK_CHECK_EQ(after.cleanup_create_attempts, 0u);
    RODAK_CHECK_EQ(after.live_tasks, 0u);
    RODAK_CHECK_EQ(after.live_task_buffers, 0u);
    RODAK_CHECK_EQ(after.task_deletes, kInteractionWorkers);
    RODAK_CHECK_EQ(after.allocation_calls, before.allocation_calls);
}

namespace {
std::atomic<bool> publication_observed{false};
void ObserveUnpublishedAssistant(TaskHandle_t) { publication_observed = true; }

void ParkAfterNativeIdle(Fixture& f, retirement_host::Gate& gate,
                         std::atomic<bool>& armed) {
    rodakos_test::SetAfterSemaphoreGiveHook([&] {
        if (!retirement_host::IsWorkerTask() || !armed.load()) return;
        const auto state = f.service.GetState();
        if (state.phase == rodakos::VoiceAssistantPhase::kIdle && !state.stopping &&
            armed.exchange(false)) gate.Enter();
    });
}
}

RODAK_TEST("retirement assistant publishes before the scheduled worker enters its body") {
    Fixture f;
    publication_observed = false;
    retirement_host::SetBeforeCreateReturnsHook(ObserveUnpublishedAssistant);
    const bool started = f.Start();
    retirement_host::SetBeforeCreateReturnsHook(nullptr);
    f.service.StopInteraction();
    RODAK_CHECK(started);
    RODAK_CHECK(publication_observed.load());
    RODAK_CHECK_EQ(retirement_host::Snapshot().task_deletes, kInteractionWorkers);
}

RODAK_TEST("retirement assistant late idle Stop waits for the complete old body") {
    Fixture f;
    f.StartInitialized();
    retirement_host::Gate tail;
    std::atomic<bool> armed{true}, returned{false};
    ParkAfterNativeIdle(f, tail, armed);
    f.transport.EndSession();
    const bool reached = tail.Wait();
    std::thread stopper([&] { f.service.StopInteraction(); returned = true; });
    std::this_thread::sleep_for(40ms);
    const bool returned_early = returned.load();
    const size_t deleted_early = retirement_host::Snapshot().task_deletes;
    tail.Release();
    stopper.join();
    rodakos_test::SetAfterSemaphoreGiveHook({});
    RODAK_CHECK(reached);
    RODAK_CHECK_FALSE(returned_early);
    // The playback worker exits during cleanup; only the parked I/O body is still pending.
    RODAK_CHECK(deleted_early < kInteractionWorkers);
    RODAK_CHECK(returned.load());
    RODAK_CHECK_EQ(retirement_host::Snapshot().task_deletes, kInteractionWorkers);
}

RODAK_TEST("retirement assistant failed replacement preserves the previous ticket") {
    Fixture f;
    f.StartInitialized();
    retirement_host::Gate tail;
    std::atomic<bool> armed{true}, returned{false}, accepted{true};
    ParkAfterNativeIdle(f, tail, armed);
    f.transport.EndSession();
    const bool reached = tail.Wait();
    retirement_host::SetCreationAllowed(false);
    std::thread starter([&] { accepted = f.Start(); returned = true; });
    std::this_thread::sleep_for(40ms);
    const bool returned_early = returned.load();
    retirement_host::SetCreationAllowed(true);
    tail.Release();
    starter.join();
    rodakos_test::SetAfterSemaphoreGiveHook({});
    const auto reclaimed = retirement_host::Snapshot();
    const bool retried = f.Start();
    f.service.StopInteraction();
    RODAK_CHECK(reached);
    RODAK_CHECK_FALSE(accepted.load());
    RODAK_CHECK_FALSE(returned_early);
    RODAK_CHECK_EQ(reclaimed.task_deletes, kInteractionWorkers);
    RODAK_CHECK_EQ(reclaimed.live_task_buffers, 0u);
    RODAK_CHECK(retried);
    RODAK_CHECK_EQ(retirement_host::Snapshot().task_deletes, 2 * kInteractionWorkers);
}

RODAK_TEST("retirement assistant autonomous session end is reaped without external Stop") {
    Fixture f;
    f.StartInitialized();
    f.transport.EndSession();
    const bool idle = WaitUntil([&] {
        const auto state = f.service.GetState();
        return state.phase == rodakos::VoiceAssistantPhase::kIdle && !state.stopping;
    });
    const bool reclaimed = WaitUntil([&] {
        rodakos::PumpTaskRetirements();
        return retirement_host::Snapshot().task_deletes == kInteractionWorkers;
    });
    RODAK_CHECK(idle);
    RODAK_CHECK(reclaimed);
    RODAK_CHECK_EQ(retirement_host::Snapshot().live_task_buffers, 0u);
    RODAK_CHECK_EQ(retirement_host::Snapshot().cleanup_create_attempts, 0u);
}

RODAK_TEST("retirement assistant concurrent Stops and pump reclaim one old task") {
    Fixture f;
    f.StartInitialized();
    retirement_host::Gate tail;
    std::atomic<bool> armed{true}, first_done{false}, second_done{false}, pump_running{true};
    ParkAfterNativeIdle(f, tail, armed);
    f.transport.EndSession();
    const bool reached = tail.Wait();
    std::thread first([&] { f.service.StopInteraction(); first_done = true; });
    const bool stopping = WaitUntil([&] { return f.service.GetState().stopping; });
    std::thread second([&] { f.service.StopInteraction(); second_done = true; });
    std::thread pump([&] {
        while (pump_running) { rodakos::PumpTaskRetirements(); std::this_thread::sleep_for(1ms); }
    });
    std::this_thread::sleep_for(40ms);
    const bool returned_early = first_done || second_done;
    tail.Release();
    first.join();
    second.join();
    pump_running = false;
    pump.join();
    rodakos_test::SetAfterSemaphoreGiveHook({});
    RODAK_CHECK(reached && stopping);
    RODAK_CHECK_FALSE(returned_early);
    RODAK_CHECK_EQ(retirement_host::Snapshot().task_deletes, kInteractionWorkers);
    RODAK_CHECK_EQ(retirement_host::Snapshot().live_task_buffers, 0u);
}

RODAK_TEST("retirement assistant Deinit preserves later Init and Start admission") {
    Fixture f;
    f.StartInitialized();
    f.service.Deinit();
    const auto first = retirement_host::Snapshot();
    RODAK_CHECK_FALSE(f.service.GetState().initialized);
    const bool initialized = f.service.Init();
    const bool restarted = f.Start();
    f.service.Deinit();
    RODAK_CHECK_EQ(first.live_tasks, 0u);
    RODAK_CHECK_EQ(first.live_task_buffers, 0u);
    RODAK_CHECK(initialized && restarted);
    RODAK_CHECK_EQ(retirement_host::Snapshot().task_deletes, 2 * kInteractionWorkers);
}

RODAK_TEST("retirement assistant cleanup waiter does not follow a replacement cleanup") {
    Fixture f;
    f.StartInitialized();
    retirement_host::Gate replacement_close;
    std::atomic<TaskHandle_t> first_identity{nullptr};
    std::atomic<bool> replaced{false}, first_done{false}, replacement_started{false};
    std::thread replacement_stopper;
    rodakos_test::SetAfterSemaphoreGiveHook([&] {
        if (retirement_host::IsWorkerTask() ||
            xTaskGetCurrentTaskHandle() != first_identity.load() || replaced.load()) return;
        const auto state = f.service.GetState();
        if (state.phase != rodakos::VoiceAssistantPhase::kIdle || state.stopping ||
            replaced.exchange(true)) return;
        replacement_started = f.Start();
        f.transport.on_close = [&] { replacement_close.Enter(); };
        replacement_stopper = std::thread([&] { f.service.StopInteraction(); });
        replacement_close.Wait();
    });
    std::thread first([&] {
        first_identity = xTaskGetCurrentTaskHandle();
        f.service.StopInteraction();
        first_done = true;
    });
    const bool reached = replacement_close.Wait();
    const bool old_only = WaitUntil([&] { return first_done.load(); });
    replacement_close.Release();
    first.join();
    if (replacement_stopper.joinable()) replacement_stopper.join();
    f.transport.on_close = {};
    rodakos_test::SetAfterSemaphoreGiveHook({});
    RODAK_CHECK(reached && replacement_started);
    RODAK_CHECK(old_only);
    RODAK_CHECK_EQ(retirement_host::Snapshot().task_deletes, 2 * kInteractionWorkers);
}

RODAK_TEST("retirement assistant Deinit waiter stays with its captured generation") {
    Fixture f;
    f.StartInitialized();
    retirement_host::Gate first_recorder, waiter_admitted, replacement_recorder;
    std::atomic<TaskHandle_t> waiter_identity{nullptr};
    std::atomic<bool> waiter_armed{true}, waiter_done{false};
    f.recorder.on_deinit = [&] { first_recorder.Enter(); };
    std::thread first([&] { f.service.Deinit(); });
    const bool first_reached = first_recorder.Wait();
    rodakos_test::SetAfterSemaphoreGiveHook([&] {
        if (xTaskGetCurrentTaskHandle() == waiter_identity.load() &&
            waiter_armed.exchange(false)) waiter_admitted.Enter();
    });
    std::thread waiter([&] {
        waiter_identity = xTaskGetCurrentTaskHandle();
        f.service.Deinit();
        waiter_done = true;
    });
    const bool waiter_reached = waiter_admitted.Wait();
    first_recorder.Release();
    first.join();
    const bool initialized = f.service.Init();
    const bool restarted = f.Start();
    f.recorder.on_deinit = [&] { replacement_recorder.Enter(); };
    std::thread replacement([&] { f.service.Deinit(); });
    const bool replacement_reached = replacement_recorder.Wait();
    waiter_admitted.Release();
    const bool old_only = WaitUntil([&] { return waiter_done.load(); });
    replacement_recorder.Release();
    replacement.join();
    waiter.join();
    f.recorder.on_deinit = {};
    rodakos_test::SetAfterSemaphoreGiveHook({});
    RODAK_CHECK(first_reached && waiter_reached && initialized && restarted && replacement_reached);
    RODAK_CHECK(old_only);
    RODAK_CHECK_EQ(retirement_host::Snapshot().task_deletes, 2 * kInteractionWorkers);
}

RODAK_TEST("retirement assistant destructor closes admission before Deinit completes") {
    Fixture f;
    auto service = std::make_unique<rodakos::VoiceAssistantService>(
        f.focus, f.transport, f.recorder, f.output);
    auto* active = service.get();
    const bool started = active->StartInteraction(rodakos::VoiceAssistantTrigger::kWakeWord);
    std::atomic<bool> recorder_deinitialized{false}, admission_checked{false}, accepted{false};
    f.recorder.on_deinit = [&] { recorder_deinitialized = true; };
    rodakos_test::SetAfterSemaphoreGiveHook([&] {
        if (retirement_host::IsWorkerTask() || !recorder_deinitialized || admission_checked.exchange(true)) return;
        accepted = active->StartInteraction(rodakos::VoiceAssistantTrigger::kWakeWord);
        if (accepted) active->StopInteraction();
    });
    service.reset();
    rodakos_test::SetAfterSemaphoreGiveHook({});
    f.recorder.on_deinit = {};
    RODAK_CHECK(started);
    RODAK_CHECK(admission_checked.load());
    RODAK_CHECK_FALSE(accepted.load());
    RODAK_CHECK_EQ(retirement_host::Snapshot().live_tasks, 0u);
    RODAK_CHECK_EQ(retirement_host::Snapshot().live_task_buffers, 0u);
}

RODAK_TEST("retirement assistant stale generation Stop does not wait for the replacement") {
    Fixture f;
    uint32_t first_generation = 0, second_generation = 0;
    RODAK_CHECK(f.service.StartInteraction(rodakos::VoiceAssistantTrigger::kWakeWord, "", {}, &first_generation));
    f.service.StopInteraction();
    RODAK_CHECK(f.service.StartInteraction(rodakos::VoiceAssistantTrigger::kWakeWord, "", {}, &second_generation));
    f.service.StopInteractionIfCurrent(first_generation);
    const auto state = f.service.GetState();
    const auto before = retirement_host::Snapshot();
    f.service.StopInteractionIfCurrent(second_generation);
    RODAK_CHECK(first_generation != second_generation);
    RODAK_CHECK(state.transport_active && !state.stopping);
    RODAK_CHECK_EQ(before.live_tasks, kInteractionWorkers);
    RODAK_CHECK_EQ(retirement_host::Snapshot().task_deletes, 2 * kInteractionWorkers);
}

RODAK_TEST("retirement assistant stopping waiter joins only its captured old task") {
    Fixture f;
    f.StartInitialized();
    retirement_host::Gate self_cleanup, waiter_admitted;
    std::atomic<TaskHandle_t> waiter_identity{nullptr};
    std::atomic<bool> replacement_attempted{false}, replacement_started{false}, waiter_done{false}, admitted{false};
    f.transport.on_close = [&] {
        if (retirement_host::IsWorkerTask()) self_cleanup.Enter();
    };
    f.transport.EndSession();
    const bool reached = self_cleanup.Wait();
    rodakos_test::SetAfterSemaphoreGiveHook([&] {
        if (retirement_host::IsWorkerTask() ||
            xTaskGetCurrentTaskHandle() != waiter_identity.load() || replacement_attempted.load()) return;
        const auto state = f.service.GetState();
        if (state.stopping && !admitted.exchange(true)) waiter_admitted.Enter();
        if (state.phase == rodakos::VoiceAssistantPhase::kIdle && !state.stopping &&
            !replacement_attempted.exchange(true)) replacement_started = f.Start();
    });
    std::thread waiter([&] {
        waiter_identity = xTaskGetCurrentTaskHandle();
        f.service.StopInteraction();
        waiter_done = true;
    });
    const bool waiter_reached = waiter_admitted.Wait();
    self_cleanup.Release();
    waiter_admitted.Release();
    const bool old_only = WaitUntil([&] { return waiter_done.load(); });
    f.service.StopInteraction();
    waiter.join();
    f.transport.on_close = {};
    rodakos_test::SetAfterSemaphoreGiveHook({});
    RODAK_CHECK(reached && waiter_reached && replacement_started);
    RODAK_CHECK(old_only);
    RODAK_CHECK_EQ(retirement_host::Snapshot().task_deletes, 2 * kInteractionWorkers);
}

namespace {
rodakos::VoicePcmFrame SpeechFrame(uint32_t timestamp_ms) {
    rodakos::VoicePcmFrame frame;
    frame.config.frame_duration_ms = 60;
    frame.timestamp_ms = timestamp_ms;
    frame.samples.resize(960);
    // Alternating +/-1000: AC power 1e6, well above the barge-in energy floor.
    for (size_t i = 0; i < frame.samples.size(); ++i) frame.samples[i] = i % 2 ? 1000 : -1000;
    frame.vad_valid = true;
    frame.vad_speech = true;
    return frame;
}

uint32_t NowMs() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }

size_t CountMarker(int16_t marker) {
    std::lock_guard<std::mutex> lock(fake_codec::written_mutex);
    size_t count = 0;
    for (const int16_t sample : fake_codec::written) count += sample == marker ? 1 : 0;
    return count;
}
}  // namespace

RODAK_TEST("speaker writes run off the I/O task so the uplink keeps flowing while TTS plays") {
    Fixture f;
    f.StartInitialized();
    retirement_host::Gate write_gate;
    std::atomic<bool> hold{true};
    fake_codec::SetOnWrite([&] { if (hold.exchange(false)) write_gate.Enter(); });
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted);
    f.transport.SpeakingAudio(7);
    const bool writing = write_gate.Wait();
    // The speaker write is parked; microphone frames must still be encoded and sent.
    const unsigned sent_before = f.transport.audio_sends.load();
    const unsigned popped_before = f.recorder.popped.load();
    for (int i = 0; i < 5; ++i) f.recorder.PushFrame(SpeechFrame(NowMs()));
    const bool uplink = WaitUntil([&] { return f.recorder.popped.load() >= popped_before + 5; });
    write_gate.Release();
    fake_codec::SetOnWrite({});
    RODAK_CHECK(writing);
    RODAK_CHECK(uplink);
    RODAK_CHECK_EQ(f.service.GetPhaseSnapshot(), rodakos::VoiceAssistantPhase::kSpeaking);
    (void)sent_before;
}

#ifndef RODAK_ASSISTANT_LEGACY_BASELINE
RODAK_TEST("A short TTS burst beyond 50 queued frames preserves every sample and the uplink") {
    ReplayEncoder encoder;
    fake_opus_decoder::samples_per_byte = 960;
    Fixture f;
    f.StartInitialized();
    retirement_host::Gate write_gate;
    std::atomic<bool> hold{true};
    fake_codec::SetOnWrite([&] { if (hold.exchange(false)) write_gate.Enter(); });
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted);
    f.transport.SpeakingAudio(1);
    const bool writing = write_gate.Wait();
    const auto polls = f.recorder.empty_polls.load();
    for (uint8_t marker = 2; marker <= 56; ++marker) f.transport.SpeakingAudio(marker);
    const bool full = WaitUntil([&] { return f.recorder.empty_polls.load() >= polls + 60; });
    const auto sent = f.transport.audio_sends.load();
    f.recorder.PushFrame(SpeechFrame(NowMs()));
    const bool uplink = WaitUntil([&] { return f.transport.audio_sends.load() > sent; });
    write_gate.Release();
    fake_codec::SetOnWrite({});
    RODAK_CHECK(writing && full && uplink);
    RODAK_CHECK(WaitUntil([] { return CountMarker(56) == 960 * 4; }));
    std::lock_guard<std::mutex> lock(fake_codec::written_mutex);
    RODAK_CHECK_EQ(fake_codec::written.size(), size_t{56 * 960 * 4});
    for (size_t i = 0; i < fake_codec::written.size(); ++i) {
        RODAK_CHECK_EQ(fake_codec::written[i], static_cast<int16_t>(i / (960 * 4) + 1));
    }
}

RODAK_TEST("An interrupt can preempt a burst while the decoded TTS queue is full") {
    Fixture f;
    f.StartInitialized();
    retirement_host::Gate write_gate;
    std::atomic<bool> hold{true};
    fake_codec::SetOnWrite([&] { if (hold.exchange(false)) write_gate.Enter(); });
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted);
    f.transport.SpeakingAudio(1);
    const bool writing = write_gate.Wait();
    const auto polls = f.recorder.empty_polls.load();
    for (uint8_t marker = 2; marker <= 56; ++marker) f.transport.SpeakingAudio(marker);
    const bool full = WaitUntil([&] { return f.recorder.empty_polls.load() >= polls + 60; });
    const bool interrupted = f.service.InterruptSpeaking();
    const bool aborted = WaitUntil([&] { return f.transport.aborts.load() == 1; });
    write_gate.Release();
    fake_codec::SetOnWrite({});
    RODAK_CHECK(writing && full && interrupted && aborted);
    RODAK_CHECK(WaitUntil([&] {
        return f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kListening;
    }));
    RODAK_CHECK_EQ(CountMarker(2), size_t{0});
    RODAK_CHECK_EQ(CountMarker(56), size_t{0});
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted, 2);
    f.transport.SpeakingAudio(77, 2);
    RODAK_CHECK(WaitUntil([] { return CountMarker(77) == 960 * 4; }));
}

RODAK_TEST("An independent duck request follows the configured depth without authorizing an abort") {
    static_assert(RODAKOS_VOICE_DUCK_DB == 0 || RODAKOS_VOICE_DUCK_DB == 6 || RODAKOS_VOICE_DUCK_DB == 9);
    Fixture f;
    RODAK_CHECK(f.output.SetVolume(100));
    f.StartInitialized();
    f.recorder.duck = true;
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted);
    for (int i = 0; i < 5; ++i) f.transport.SpeakingAudio(100);
    constexpr size_t kFrame = 960 * 4;
    auto written = [](size_t frames) {
        return WaitUntil([&] {
            std::lock_guard<std::mutex> lock(fake_codec::written_mutex);
            return fake_codec::written.size() >= frames * kFrame;
        });
    };
    RODAK_CHECK(written(5));
    f.recorder.duck = false;
    for (int i = 0; i < 4; ++i) f.transport.SpeakingAudio(100);
    RODAK_CHECK(written(9));

    // A fresh reply starts at unity even if the previous reply left a request.
    // Four 60 ms frames then give one plateau and a 240 ms release interval.
    const double target = 100. * std::pow(10., -RODAKOS_VOICE_DUCK_DB / 20.);
    const double released = 100. - (100. - target) * std::exp(-240. / 160.);
    {
        std::lock_guard<std::mutex> lock(fake_codec::written_mutex);
        RODAK_CHECK(std::abs(fake_codec::written[kFrame - 1] - 100) <= 1);
        RODAK_CHECK(std::abs(fake_codec::written[5 * kFrame - 1] - target) <= 1.);
        RODAK_CHECK(std::abs(fake_codec::written[5 * kFrame] - target) <= 1.);
        RODAK_CHECK(std::abs(fake_codec::written[9 * kFrame - 1] - released) <= 1.);
    }
    RODAK_CHECK_EQ(f.transport.aborts.load(), 0U);
    RODAK_CHECK_EQ(f.output.volume(), 100);
}

RODAK_TEST("AFE VAD keeps an active duck alive without initiating ducking on its own") {
    static_assert(RODAKOS_VOICE_DUCK_DB == 0 || RODAKOS_VOICE_DUCK_DB == 6 || RODAKOS_VOICE_DUCK_DB == 9);
    Fixture f;
    RODAK_CHECK(f.output.SetVolume(100));
    f.StartInitialized();
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted);
    constexpr size_t kFrame = 960 * 4;
    auto written = [](size_t frames) {
        return WaitUntil([&] {
            std::lock_guard<std::mutex> lock(fake_codec::written_mutex);
            return fake_codec::written.size() >= frames * kFrame;
        });
    };
    // Quiet VAD-positive frames without a sidechannel request must stay at exact unity.
    auto vad_frame = [](uint32_t ts, bool speech) {
        rodakos::VoicePcmFrame pcm = SpeechFrame(ts);
        pcm.vad_speech = speech;
        std::fill(pcm.samples.begin(), pcm.samples.end(), 10);
        return pcm;
    };
    auto push_and_process = [&](bool speech) {
        const unsigned next_popped = f.recorder.popped.load() + 1;
        f.recorder.PushFrame(vad_frame(NowMs(), speech));
        RODAK_CHECK(WaitUntil([&] { return f.recorder.popped.load() >= next_popped; }));
        // The next empty poll proves SendNextAudioFrame finished updating playback_vad_speech_active_.
        const unsigned empty_after_pop = f.recorder.empty_polls.load();
        RODAK_CHECK(WaitUntil([&] { return f.recorder.empty_polls.load() > empty_after_pop; }));
    };
    f.transport.SpeakingAudio(100);
    RODAK_CHECK(written(1));
    push_and_process(true);
    for (int i = 0; i < 3; ++i) f.transport.SpeakingAudio(100);
    RODAK_CHECK(written(4));
    {
        std::lock_guard<std::mutex> lock(fake_codec::written_mutex);
        RODAK_CHECK(std::abs(fake_codec::written[4 * kFrame - 1] - 100) <= 1);
    }

    // Once the sidechannel engages ducking, active VAD speech holds the target depth
    // after the sidechannel request drops, and VAD silence releases it cleanly.
    f.recorder.duck = true;
    for (int i = 0; i < 4; ++i) f.transport.SpeakingAudio(100);
    RODAK_CHECK(written(8));
    f.recorder.duck = false;
    push_and_process(true);
    for (int i = 0; i < 3; ++i) f.transport.SpeakingAudio(100);
    RODAK_CHECK(written(11));

    const double target = 100. * std::pow(10., -RODAKOS_VOICE_DUCK_DB / 20.);
    {
        std::lock_guard<std::mutex> lock(fake_codec::written_mutex);
        RODAK_CHECK(std::abs(fake_codec::written[11 * kFrame - 1] - target) <= 1.);
    }

    push_and_process(false);
    for (int i = 0; i < 4; ++i) f.transport.SpeakingAudio(100);
    RODAK_CHECK(written(15));
    const double released = 100. - (100. - target) * std::exp(-240. / 160.);
    {
        std::lock_guard<std::mutex> lock(fake_codec::written_mutex);
        RODAK_CHECK(std::abs(fake_codec::written[15 * kFrame - 1] - released) <= 1.);
    }
    RODAK_CHECK_EQ(f.transport.aborts.load(), 0U);
}

RODAK_TEST("Playback worker retries a claimed frame once after transient codec open exhaustion") {
    Fixture f;
    f.StartInitialized();
    // Adapter retries once internally (2 failed opens); service backoff retries this exact frame.
    fake_codec::fail_open_count = 2;
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted, 1);
    f.transport.SpeakingAudio(41, 1);
    f.transport.SpeakingAudio(42, 1);
    RODAK_CHECK(WaitUntil([] { return CountMarker(42) == 960 * 4; }));
    RODAK_CHECK_EQ(CountMarker(41), size_t{960 * 4});
    RODAK_CHECK_EQ(CountMarker(42), size_t{960 * 4});
    RODAK_CHECK_EQ(fake_codec::opens, 3);
    RODAK_CHECK_EQ(f.service.GetPhaseSnapshot(), rodakos::VoiceAssistantPhase::kSpeaking);
    RODAK_CHECK_EQ(f.transport.aborts.load(), 0U);
}

RODAK_TEST("Interrupting during playback open backoff abandons the frame without faulting the session") {
    Fixture f;
    f.StartInitialized();
    fake_codec::fail_open_count = 2;
    retirement_host::Gate exhausted;
    std::atomic<bool> hold{true};
    rodakos_test::SetAfterSemaphoreGiveHook([&] {
        if (std::string_view(retirement_host::CurrentTaskName()) == "assistant_play" &&
            fake_codec::opens == 2 && hold.exchange(false)) {
            exhausted.Enter();
        }
    });
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted, 1);
    RODAK_CHECK(WaitUntil([&] {
        return f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kSpeaking;
    }));
    f.transport.SpeakingAudio(41, 1);
    const bool blocked = exhausted.Wait();
    const bool interrupted = f.service.InterruptSpeaking();
    exhausted.Release();
    rodakos_test::SetAfterSemaphoreGiveHook({});
    RODAK_CHECK(blocked && interrupted);
    RODAK_CHECK(WaitUntil([&] {
        return f.transport.aborts.load() == 1U &&
               f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kListening;
    }));
    // Confirm the abandoned write cleared writing_ without latching failed_ on the next reply.
    RODAK_CHECK_EQ(fake_codec::opens, 2);
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted, 2);
    f.transport.SpeakingAudio(55, 2);
    RODAK_CHECK(WaitUntil([] { return CountMarker(55) == 960 * 4; }));
    RODAK_CHECK_EQ(CountMarker(41), size_t{0});
    RODAK_CHECK_EQ(f.service.GetPhaseSnapshot(), rodakos::VoiceAssistantPhase::kSpeaking);
}

RODAK_TEST("An interrupt during codec reopen cancels the claimed frame before its first write") {
    Fixture f;
    f.StartInitialized();
    fake_codec::fail_open_count = 2;
    retirement_host::Gate opened;
    std::atomic<bool> hold{true};
    rodakos_test::SetAfterSemaphoreGiveHook([&] {
        if (std::string_view(retirement_host::CurrentTaskName()) == "assistant_play" &&
            fake_codec::open.load() && hold.exchange(false)) {
            opened.Enter();
        }
    });
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted, 1);
    f.transport.SpeakingAudio(41, 1);
    const bool blocked = opened.Wait();
    const bool interrupted = f.service.InterruptSpeaking();
    const bool aborted = WaitUntil([&] { return f.transport.aborts.load() == 1U; });
    opened.Release();
    rodakos_test::SetAfterSemaphoreGiveHook({});
    RODAK_CHECK(blocked && interrupted && aborted);
    RODAK_CHECK(WaitUntil([&] {
        return f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kListening;
    }));
    RODAK_CHECK_EQ(CountMarker(41), size_t{0});
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted, 2);
    f.transport.SpeakingAudio(55, 2);
    RODAK_CHECK(WaitUntil([] { return CountMarker(55) == 960 * 4; }));
}

RODAK_TEST("Crossing volume 85 or a detector revocation clears VAD duck keep-alive") {
    static_assert(RODAKOS_VOICE_DUCK_DB == 0 || RODAKOS_VOICE_DUCK_DB == 6 || RODAKOS_VOICE_DUCK_DB == 9);
    Fixture f;
    RODAK_CHECK(f.output.SetVolume(100));
    f.StartInitialized();
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted, 1);
    constexpr size_t kFrame = 960 * 4;
    auto written = [](size_t frames) {
        return WaitUntil([&] {
            std::lock_guard<std::mutex> lock(fake_codec::written_mutex);
            return fake_codec::written.size() >= frames * kFrame;
        });
    };
    auto push_vad = [&](bool speech) {
        rodakos::VoicePcmFrame pcm = SpeechFrame(NowMs());
        pcm.vad_speech = speech;
        std::fill(pcm.samples.begin(), pcm.samples.end(), 10);
        const unsigned next_popped = f.recorder.popped.load() + 1;
        f.recorder.PushFrame(std::move(pcm));
        RODAK_CHECK(WaitUntil([&] { return f.recorder.popped.load() >= next_popped; }));
        const unsigned empty_after_pop = f.recorder.empty_polls.load();
        RODAK_CHECK(WaitUntil([&] { return f.recorder.empty_polls.load() > empty_after_pop; }));
    };

    f.transport.SpeakingAudio(100, 1);
    RODAK_CHECK(written(1));
    f.recorder.duck = true;
    for (int i = 0; i < 4; ++i) f.transport.SpeakingAudio(100, 1);
    RODAK_CHECK(written(5));
    f.recorder.duck = false;
    push_vad(true);

    // Bounce 100 -> 85 -> 100 even without an intervening frame; VAD must not resurrect ducking.
    RODAK_CHECK(f.output.SetVolume(85));
    RODAK_CHECK(f.output.SetVolume(100));
    for (int i = 0; i < 4; ++i) f.transport.SpeakingAudio(100, 1);
    RODAK_CHECK(written(9));
    {
        std::lock_guard<std::mutex> lock(fake_codec::written_mutex);
        RODAK_CHECK(std::abs(fake_codec::written[9 * kFrame - 1] - 100) <= 1);
    }

    // Re-engage ducking, hold via VAD, then bump detector revocation epoch.
    f.recorder.duck = true;
    for (int i = 0; i < 4; ++i) f.transport.SpeakingAudio(100, 1);
    RODAK_CHECK(written(13));
    f.recorder.duck = false;
    push_vad(true);
    ++f.recorder.duck_revocation_epoch;
    for (int i = 0; i < 4; ++i) f.transport.SpeakingAudio(100, 1);
    RODAK_CHECK(written(17));
    const double target = 100. * std::pow(10., -RODAKOS_VOICE_DUCK_DB / 20.);
    const double released = 100. - (100. - target) * std::exp(-240. / 160.);
    {
        std::lock_guard<std::mutex> lock(fake_codec::written_mutex);
        RODAK_CHECK(std::abs(fake_codec::written[17 * kFrame - 1] - released) <= 1.);
    }
}

RODAK_TEST("Stale in-flight write from the previous reply cannot arm ducking for the next reply") {
    static_assert(RODAKOS_VOICE_DUCK_DB == 0 || RODAKOS_VOICE_DUCK_DB == 6 || RODAKOS_VOICE_DUCK_DB == 9);
    Fixture f;
    RODAK_CHECK(f.output.SetVolume(100));
    f.StartInitialized();
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted, 1);
    constexpr size_t kFrame = 960 * 4;
    auto written = [](size_t frames) {
        return WaitUntil([&] {
            std::lock_guard<std::mutex> lock(fake_codec::written_mutex);
            return fake_codec::written.size() >= frames * kFrame;
        });
    };
    f.transport.SpeakingAudio(100, 1);
    RODAK_CHECK(written(1));
    f.recorder.duck = true;
    for (int i = 0; i < 4; ++i) f.transport.SpeakingAudio(100, 1);
    RODAK_CHECK(written(5));

    // Hold frame 6 of epoch 1 in flight while output.stop(1) and output.start(2) arrive.
    retirement_host::Gate write_gate;
    std::atomic<bool> hold{true};
    fake_codec::SetOnWrite([&] { if (hold.exchange(false)) write_gate.Enter(); });
    f.transport.SpeakingAudio(100, 1);
    RODAK_CHECK(write_gate.Wait());
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStopped, 1);
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted, 2);
    f.transport.SpeakingAudio(100, 2);
    // Let assistant_io process epoch 2 start and enqueue its frame before releasing epoch 1's write.
    std::this_thread::sleep_for(20ms);
    write_gate.Release();
    fake_codec::SetOnWrite({});

    RODAK_CHECK(written(7));
    {
        std::lock_guard<std::mutex> lock(fake_codec::written_mutex);
        // Frame 7 (first frame of epoch 2) must jump straight to unity (PlaybackDuck::kOff),
        // not stay attenuated or ramp via kRelease from epoch 1's duck envelope.
        RODAK_CHECK(std::abs(fake_codec::written[6 * kFrame] - 100) <= 1);
        RODAK_CHECK(std::abs(fake_codec::written[7 * kFrame - 1] - 100) <= 1);
    }
}

RODAK_TEST("VAD duck keep-alive expires on stale VAD and bounded 1400 ms total duck window") {
    static_assert(RODAKOS_VOICE_DUCK_DB == 0 || RODAKOS_VOICE_DUCK_DB == 6 || RODAKOS_VOICE_DUCK_DB == 9);
    Fixture f;
    RODAK_CHECK(f.output.SetVolume(100));
    f.StartInitialized();
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted, 1);
    constexpr size_t kFrame = 960 * 4;
    auto written = [](size_t frames) {
        return WaitUntil([&] {
            std::lock_guard<std::mutex> lock(fake_codec::written_mutex);
            return fake_codec::written.size() >= frames * kFrame;
        });
    };
    auto push_vad = [&](bool speech, uint32_t age_ms) {
        rodakos::VoicePcmFrame pcm = SpeechFrame(NowMs() - age_ms);
        pcm.vad_speech = speech;
        std::fill(pcm.samples.begin(), pcm.samples.end(), 10);
        const unsigned next_popped = f.recorder.popped.load() + 1;
        f.recorder.PushFrame(std::move(pcm));
        RODAK_CHECK(WaitUntil([&] { return f.recorder.popped.load() >= next_popped; }));
        const unsigned empty_after_pop = f.recorder.empty_polls.load();
        RODAK_CHECK(WaitUntil([&] { return f.recorder.empty_polls.load() > empty_after_pop; }));
    };

    f.transport.SpeakingAudio(100, 1);
    RODAK_CHECK(written(1));
    f.recorder.duck = true;
    for (int i = 0; i < 4; ++i) f.transport.SpeakingAudio(100, 1);
    RODAK_CHECK(written(5));
    f.recorder.duck = false;
    // The 300 ms budget includes time spent in the recorder queue.
    push_vad(true, 210);
    rodakos_test::AdvanceTimerUs(150 * 1000);
    for (int i = 0; i < 4; ++i) f.transport.SpeakingAudio(100, 1);
    RODAK_CHECK(written(9));
    const double target = 100. * std::pow(10., -RODAKOS_VOICE_DUCK_DB / 20.);
    const double released = 100. - (100. - target) * std::exp(-240. / 160.);
    {
        std::lock_guard<std::mutex> lock(fake_codec::written_mutex);
        RODAK_CHECK(std::abs(fake_codec::written[9 * kFrame - 1] - released) <= 1.);
    }

    // Re-engage direct ducking and keep duck=true past the 1400 ms unified window cap.
    f.recorder.duck = true;
    for (int i = 0; i < 4; ++i) f.transport.SpeakingAudio(100, 1);
    RODAK_CHECK(written(13));
    rodakos_test::AdvanceTimerUs(1450 * 1000);
    for (int i = 0; i < 4; ++i) f.transport.SpeakingAudio(100, 1);
    RODAK_CHECK(written(17));
    {
        std::lock_guard<std::mutex> lock(fake_codec::written_mutex);
        RODAK_CHECK(std::abs(fake_codec::written[17 * kFrame - 1] - released) <= 1.);
    }
}

RODAK_TEST("Early measured-clear speech initiates smooth ducking at volume 80 before barge-in confirmation") {
    static_assert(RODAKOS_VOICE_DUCK_DB == 0 || RODAKOS_VOICE_DUCK_DB == 6 || RODAKOS_VOICE_DUCK_DB == 9);
    Fixture f;
    RODAK_CHECK(f.output.SetVolume(80));
    f.StartInitialized();
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted, 1);
    constexpr size_t kFrame = 960 * 4;
    auto written = [](size_t frames) {
        return WaitUntil([&] {
            std::lock_guard<std::mutex> lock(fake_codec::written_mutex);
            return fake_codec::written.size() >= frames * kFrame;
        });
    };
    auto push_and_settle = [&](rodakos::VoicePcmFrame pcm) {
        const unsigned next_popped = f.recorder.popped.load() + 1;
        f.recorder.PushFrame(std::move(pcm));
        RODAK_CHECK(WaitUntil([&] { return f.recorder.popped.load() >= next_popped; }));
        const unsigned empty_after_pop = f.recorder.empty_polls.load();
        RODAK_CHECK(WaitUntil([&] { return f.recorder.empty_polls.load() > empty_after_pop; }));
    };

    f.transport.SpeakingAudio(100, 1);
    RODAK_CHECK(written(1));
    std::this_thread::sleep_for(480ms);
    uint32_t frame_ts = NowMs();
    for (int i = 0; i < 4; ++i) {
        rodakos::VoicePcmFrame quiet = SpeechFrame(frame_ts);
        quiet.vad_speech = false;
        quiet.adc_headroom = true;
        quiet.input_power = 50000;
        std::fill(quiet.samples.begin(), quiet.samples.end(), 0);
        push_and_settle(std::move(quiet));
        std::this_thread::sleep_for(60ms);
        frame_ts += 60;
    }

    // One 60 ms armed 24 dB measured-clear speech frame (< 240 ms confirm) ducks output at Vol 80
    // without triggering playback.abort or altering user volume.
    rodakos::VoicePcmFrame clear_onset = SpeechFrame(frame_ts);
    clear_onset.adc_headroom = true;
    clear_onset.input_power = 300000;
    for (size_t i = 0; i < clear_onset.samples.size(); ++i) {
        clear_onset.samples[i] = static_cast<int16_t>(i % 2 ? 330 : -330);
    }
    push_and_settle(std::move(clear_onset));
    for (int i = 0; i < 4; ++i) f.transport.SpeakingAudio(100, 1);
    RODAK_CHECK(written(5));

    const double target = 100. * std::pow(10., -RODAKOS_VOICE_DUCK_DB / 20.);
    {
        std::lock_guard<std::mutex> lock(fake_codec::written_mutex);
        RODAK_CHECK(std::abs(fake_codec::written[5 * kFrame - 1] - target) <= 1.);
    }
    RODAK_CHECK_EQ(f.transport.aborts.load(), 0U);
    RODAK_CHECK_EQ(f.output.volume(), 80);

    // Silence before confirmation releases smoothly back toward unity; dropping below 60 revokes.
    rodakos::VoicePcmFrame silence = SpeechFrame(NowMs());
    silence.vad_speech = false;
    silence.adc_headroom = true;
    silence.input_power = 50000;
    std::fill(silence.samples.begin(), silence.samples.end(), 0);
    push_and_settle(std::move(silence));
    for (int i = 0; i < 4; ++i) f.transport.SpeakingAudio(100, 1);
    RODAK_CHECK(written(9));
    const double released = 100. - (100. - target) * std::exp(-240. / 160.);
    {
        std::lock_guard<std::mutex> lock(fake_codec::written_mutex);
        RODAK_CHECK(std::abs(fake_codec::written[9 * kFrame - 1] - released) <= 1.);
    }

    // Re-engage via direct request at Vol 80, then bounce 80 -> 59 -> 80 to verify low-volume reset.
    f.recorder.duck = true;
    for (int i = 0; i < 4; ++i) f.transport.SpeakingAudio(100, 1);
    RODAK_CHECK(written(13));
    f.recorder.duck = false;
    rodakos::VoicePcmFrame hold_vad = SpeechFrame(NowMs());
    hold_vad.vad_speech = true;
    std::fill(hold_vad.samples.begin(), hold_vad.samples.end(), 10);
    push_and_settle(std::move(hold_vad));
    RODAK_CHECK(f.output.SetVolume(59));
    RODAK_CHECK(f.output.SetVolume(80));
    for (int i = 0; i < 4; ++i) f.transport.SpeakingAudio(100, 1);
    RODAK_CHECK(written(17));
    {
        std::lock_guard<std::mutex> lock(fake_codec::written_mutex);
        RODAK_CHECK(std::abs(fake_codec::written[17 * kFrame - 1] - 100) <= 1);
    }
    RODAK_CHECK_EQ(f.transport.aborts.load(), 0U);
}
#endif

RODAK_TEST("TTS frames reach the codec in order on the playback task") {
    Fixture f;
    f.StartInitialized();
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted);
    for (uint8_t marker = 1; marker <= 4; ++marker) f.transport.SpeakingAudio(marker);
    const bool played = WaitUntil([] { return CountMarker(4) == 960 * 4; });
    RODAK_CHECK(played);
    RODAK_CHECK_EQ(CountMarker(1), size_t{960 * 4});
    RODAK_CHECK_EQ(CountMarker(2), size_t{960 * 4});
    RODAK_CHECK_EQ(CountMarker(3), size_t{960 * 4});
    // Order: every sample of frame 1 precedes frame 2, and so on.
    size_t last_one = 0;
    size_t first_four = 0;
    {
        std::lock_guard<std::mutex> lock(fake_codec::written_mutex);
        first_four = fake_codec::written.size();
        for (size_t i = 0; i < fake_codec::written.size(); ++i) {
            if (fake_codec::written[i] == 1) last_one = i;
            if (fake_codec::written[i] == 4 && i < first_four) first_four = i;
        }
    }
    RODAK_CHECK(last_one < first_four);
}

RODAK_TEST("device barge-in during playback aborts the reply and drops queued audio") {
    Fixture f;
    f.StartInitialized();
    // The first frame plays and opens the barge-in window; frame 2 then blocks like a
    // full DMA ring, with four more frames queued behind it. AudioCodecOutput writes a
    // 960-sample frame as two codec chunks, so frame 2 starts at codec write #2.
    retirement_host::Gate write_gate;
    std::atomic<int> writes{0};
    fake_codec::SetOnWrite([&] { if (writes.fetch_add(1) == 2) write_gate.Enter(); });
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted);
    for (uint8_t marker = 1; marker <= 6; ++marker) f.transport.SpeakingAudio(marker);
    const bool writing = write_gate.Wait();
    // Uplink frames arrive in real time: after the 400 ms playback grace, 180 ms of
    // silence arms the policy, then 360 ms of loud speech confirms barge-in.
    std::this_thread::sleep_for(480ms);
    uint32_t frame_ts = NowMs();
    rodakos::VoicePcmFrame quiet = SpeechFrame(0);
    quiet.vad_speech = false;
    std::fill(quiet.samples.begin(), quiet.samples.end(), 0);
    for (int i = 0; i < 4; ++i) {
        quiet.timestamp_ms = frame_ts;
        f.recorder.PushFrame(quiet);
        std::this_thread::sleep_for(60ms);
        frame_ts += 60;
    }
    for (int i = 0; i < 8 && f.transport.aborts.load() == 0; ++i) {
        f.recorder.PushFrame(SpeechFrame(frame_ts));
        std::this_thread::sleep_for(60ms);
        frame_ts += 60;
    }
    const bool aborted = WaitUntil([&] { return f.transport.aborts.load() == 1; });
    write_gate.Release();
    const bool listening = WaitUntil([&] {
        return f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kListening;
    });
    fake_codec::SetOnWrite({});
    RODAK_CHECK(writing);
    RODAK_CHECK(aborted);
    RODAK_CHECK(listening);
    // Frames queued behind the blocked write never reach the codec after the abort.
    std::this_thread::sleep_for(50ms);
    for (int16_t marker = 3; marker <= 6; ++marker) RODAK_CHECK_EQ(CountMarker(marker), size_t{0});
    RODAK_CHECK_FALSE(fake_codec::open);
}

RODAK_TEST("barge-in confirmation drops queued playback immediately before uplink and control sends") {
    fake_opus_encoder::emit_payload = true;
    Fixture f;
    f.StartInitialized();
    retirement_host::Gate write_gate;
    retirement_host::Gate send_audio_gate;
    std::atomic<int> writes{0};
    fake_codec::SetOnWrite([&] { if (writes.fetch_add(1) == 2) write_gate.Enter(); });
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted, 1);
    for (uint8_t marker = 1; marker <= 6; ++marker) f.transport.SpeakingAudio(marker, 1);
    const bool writing = write_gate.Wait();
    std::this_thread::sleep_for(480ms);
    uint32_t frame_ts = NowMs();
    rodakos::VoicePcmFrame quiet = SpeechFrame(0);
    quiet.vad_speech = false;
    std::fill(quiet.samples.begin(), quiet.samples.end(), 0);
    for (int i = 0; i < 4; ++i) {
        quiet.timestamp_ms = frame_ts;
        f.recorder.PushFrame(quiet);
        std::this_thread::sleep_for(60ms);
        frame_ts += 60;
    }
    for (int i = 0; i < 5; ++i) {
        f.recorder.PushFrame(SpeechFrame(frame_ts));
        std::this_thread::sleep_for(60ms);
        frame_ts += 60;
    }
    const unsigned expected_popped = f.recorder.popped.load();
    RODAK_CHECK(WaitUntil([&] { return f.transport.audio_sends.load() >= expected_popped; }));
    const unsigned sends_before_confirm = f.transport.audio_sends.load();
    f.transport.on_send_audio = [&](unsigned send_index) {
        if (send_index == sends_before_confirm + 1U) send_audio_gate.Enter();
    };
    f.recorder.PushFrame(SpeechFrame(frame_ts));
    const bool send_parked = send_audio_gate.Wait();
    // ProcessInterrupt has not run yet (aborts == 0), and SendAudio is still blocked.
    // Releasing the in-flight speaker write must close the output immediately without
    // claiming or writing queued frames 3..6.
    const unsigned aborts_while_parked = f.transport.aborts.load();
    write_gate.Release();
    const bool closed_while_send_blocked = WaitUntil([&] { return !fake_codec::open; });
    size_t leaked_while_send_blocked = 0;
    for (int16_t marker = 3; marker <= 6; ++marker) {
        leaked_while_send_blocked += CountMarker(marker);
    }
    send_audio_gate.Release();
    const bool aborted = WaitUntil([&] { return f.transport.aborts.load() == 1; });
    const bool listening = WaitUntil([&] {
        return f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kListening;
    });
    f.transport.on_send_audio = {};
    fake_codec::SetOnWrite({});
    fake_opus_encoder::emit_payload = false;
    RODAK_CHECK(writing);
    RODAK_CHECK(send_parked);
    RODAK_CHECK_EQ(aborts_while_parked, 0U);
    RODAK_CHECK(closed_while_send_blocked);
    RODAK_CHECK_EQ(leaked_while_send_blocked, size_t{0});
    RODAK_CHECK(aborted);
    RODAK_CHECK(listening);
    RODAK_CHECK_FALSE(fake_codec::open);
}

RODAK_TEST("barge-in closes output and resets downlink decoder before SendVadStart and SendAbortSpeaking") {
    struct ReleaseGatesOnExit {
        std::vector<retirement_host::Gate*> gates;
        decltype(Fixture::transport)* transport = nullptr;
        ~ReleaseGatesOnExit() {
            if (transport != nullptr) {
                transport->on_send_vad_start = {};
                transport->on_send_abort = {};
                transport->on_send_audio = {};
            }
            fake_codec::SetOnWrite({});
            for (auto* g : gates) g->Release();
        }
    };
    struct EmitPayloadScope {
        EmitPayloadScope() { fake_opus_encoder::emit_payload = true; }
        ~EmitPayloadScope() { fake_opus_encoder::emit_payload = false; }
    } emit_payload_scope;
    {
        // Auto barge-in: block SendVadStart, then block SendAbortSpeaking.
        Fixture f;
        f.StartInitialized();
        retirement_host::Gate write_gate;
        retirement_host::Gate vad_gate;
        retirement_host::Gate abort_gate;
        ReleaseGatesOnExit cleanup{{&write_gate, &vad_gate, &abort_gate}, &f.transport};
        std::atomic<int> writes{0};
        fake_codec::SetOnWrite([&] { if (writes.fetch_add(1) == 2) write_gate.Enter(); });
        f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted, 1);
        for (uint8_t marker = 1; marker <= 6; ++marker) f.transport.SpeakingAudio(marker, 1);
        RODAK_CHECK(write_gate.Wait());
        std::this_thread::sleep_for(480ms);
        const int destructions_before = fake_opus_decoder::destructions.load();

        std::atomic<bool> open_at_vad{true};
        std::atomic<int> destructions_at_vad{0};
        std::atomic<bool> open_at_abort{true};
        std::atomic<int> destructions_at_abort{0};
        std::atomic<unsigned> vad_count_at_abort{0};
        f.transport.on_send_vad_start = [&] {
            open_at_vad.store(fake_codec::open.load());
            destructions_at_vad.store(fake_opus_decoder::destructions.load());
            vad_gate.Enter();
        };
        f.transport.on_send_abort = [&] {
            open_at_abort.store(fake_codec::open.load());
            destructions_at_abort.store(fake_opus_decoder::destructions.load());
            vad_count_at_abort.store(f.transport.vad_starts.load());
            abort_gate.Enter();
        };

        uint32_t frame_ts = NowMs();
        rodakos::VoicePcmFrame quiet = SpeechFrame(0);
        quiet.vad_speech = false;
        std::fill(quiet.samples.begin(), quiet.samples.end(), 0);
        for (int i = 0; i < 4; ++i) {
            quiet.timestamp_ms = frame_ts;
            f.recorder.PushFrame(quiet);
            std::this_thread::sleep_for(60ms);
            frame_ts += 60;
        }
        write_gate.Release();
        for (int i = 0; i < 6; ++i) {
            f.recorder.PushFrame(SpeechFrame(frame_ts));
            std::this_thread::sleep_for(60ms);
            frame_ts += 60;
        }

        RODAK_CHECK(vad_gate.Wait());
        RODAK_CHECK_FALSE(open_at_vad.load());
        RODAK_CHECK(destructions_at_vad.load() > destructions_before);
        vad_gate.Release();

        RODAK_CHECK(abort_gate.Wait());
        RODAK_CHECK_FALSE(open_at_abort.load());
        RODAK_CHECK(destructions_at_abort.load() > destructions_before);
        RODAK_CHECK_EQ(vad_count_at_abort.load(), 1U);
        // Late server output.stop ack arriving while abort is in flight must not cause
        // a false follow-up input.start rearm.
        const unsigned listen_before_abort = f.transport.listen_starts.load();
        f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStopped, 1);
        abort_gate.Release();

        RODAK_CHECK(WaitUntil([&] {
            return f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kListening;
        }));
        std::this_thread::sleep_for(60ms);
        RODAK_CHECK_EQ(f.transport.listen_starts.load(), listen_before_abort);
    }

    {
        // Manual barge-in: output closed and decoder reset before SendAbortSpeaking,
        // no device VAD start emitted, and follow-up listening explicitly re-arms.
        Fixture f;
        f.StartInitialized();
        retirement_host::Gate write_gate;
        retirement_host::Gate abort_gate;
        ReleaseGatesOnExit cleanup{{&write_gate, &abort_gate}, &f.transport};
        std::atomic<int> writes{0};
        fake_codec::SetOnWrite([&] { if (writes.fetch_add(1) == 1) write_gate.Enter(); });
        f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted, 1);
        for (uint8_t marker = 1; marker <= 4; ++marker) f.transport.SpeakingAudio(marker, 1);
        RODAK_CHECK(write_gate.Wait());
        const int destructions_before = fake_opus_decoder::destructions.load();
        const unsigned listen_before = f.transport.listen_starts.load();

        std::atomic<bool> open_at_abort{true};
        std::atomic<int> destructions_at_abort{0};
        f.transport.on_send_abort = [&] {
            open_at_abort.store(fake_codec::open.load());
            destructions_at_abort.store(fake_opus_decoder::destructions.load());
            abort_gate.Enter();
        };

        RODAK_CHECK(f.service.InterruptSpeaking());
        write_gate.Release();
        RODAK_CHECK(abort_gate.Wait());
        RODAK_CHECK_FALSE(open_at_abort.load());
        RODAK_CHECK(destructions_at_abort.load() > destructions_before);
        RODAK_CHECK_EQ(f.transport.vad_starts.load(), 0U);
        abort_gate.Release();

        RODAK_CHECK(WaitUntil([&] { return f.transport.listen_starts.load() == listen_before + 1U; }));
        RODAK_CHECK(WaitUntil([&] {
            return f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kListening;
        }));
    }

    {
        // Tail barge-in (auto VAD): natural output.stop arrives while playback drains before barge-in.
        // Output closes and decoder resets before abort, no unpaired vad:start is sent,
        // and follow-up listening explicitly re-arms once.
        Fixture f;
        f.StartInitialized();
        retirement_host::Gate write_gate;
        retirement_host::Gate abort_gate;
        ReleaseGatesOnExit cleanup{{&write_gate, &abort_gate}, &f.transport};
        std::atomic<int> writes{0};
        fake_codec::SetOnWrite([&] { if (writes.fetch_add(1) == 2) write_gate.Enter(); });
        f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted, 1);
        for (uint8_t marker = 1; marker <= 6; ++marker) f.transport.SpeakingAudio(marker, 1);
        RODAK_CHECK(write_gate.Wait());
        const int destructions_before = fake_opus_decoder::destructions.load();
        f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStopped, 1);
        std::this_thread::sleep_for(480ms);
        const unsigned listen_before = f.transport.listen_starts.load();

        std::atomic<bool> open_at_abort{true};
        std::atomic<int> destructions_at_abort{0};
        f.transport.on_send_abort = [&] {
            open_at_abort.store(fake_codec::open.load());
            destructions_at_abort.store(fake_opus_decoder::destructions.load());
            abort_gate.Enter();
        };

        uint32_t frame_ts = NowMs();
        rodakos::VoicePcmFrame quiet = SpeechFrame(0);
        quiet.vad_speech = false;
        std::fill(quiet.samples.begin(), quiet.samples.end(), 0);
        for (int i = 0; i < 4; ++i) {
            quiet.timestamp_ms = frame_ts;
            f.recorder.PushFrame(quiet);
            std::this_thread::sleep_for(60ms);
            frame_ts += 60;
        }
        write_gate.Release();
        for (int i = 0; i < 6; ++i) {
            f.recorder.PushFrame(SpeechFrame(frame_ts));
            std::this_thread::sleep_for(60ms);
            frame_ts += 60;
        }
        RODAK_CHECK(abort_gate.Wait());
        RODAK_CHECK_FALSE(open_at_abort.load());
        RODAK_CHECK(destructions_at_abort.load() > destructions_before);
        RODAK_CHECK_EQ(f.transport.vad_starts.load(), 0U);
        abort_gate.Release();

        RODAK_CHECK(WaitUntil([&] { return f.transport.listen_starts.load() == listen_before + 1U; }));
        std::this_thread::sleep_for(60ms);
        RODAK_CHECK_EQ(f.transport.listen_starts.load(), listen_before + 1U);
    }
}

RODAK_TEST("interrupt timing records monotonic close-before-network milestones and blocks duplicate interrupt") {
    struct ReleaseGatesOnExit {
        std::vector<retirement_host::Gate*> gates;
        decltype(Fixture::transport)* transport = nullptr;
        ~ReleaseGatesOnExit() {
            if (transport != nullptr) {
                transport->on_send_vad_start = {};
                transport->on_send_abort = {};
                transport->on_send_audio = {};
            }
            fake_codec::SetOnWrite({});
            for (auto* g : gates) g->Release();
        }
    };
    struct EmitPayloadScope {
        EmitPayloadScope() { fake_opus_encoder::emit_payload = true; }
        ~EmitPayloadScope() { fake_opus_encoder::emit_payload = false; }
    } emit_payload_scope;

    Fixture f;
    f.StartInitialized();
    retirement_host::Gate write_gate;
    retirement_host::Gate send_audio_gate;
    retirement_host::Gate abort_gate;
    ReleaseGatesOnExit cleanup{{&write_gate, &send_audio_gate, &abort_gate}, &f.transport};
    std::atomic<int> writes{0};
    fake_codec::SetOnWrite([&] { if (writes.fetch_add(1) == 2) write_gate.Enter(); });
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted, 1);
    for (uint8_t marker = 1; marker <= 6; ++marker) f.transport.SpeakingAudio(marker, 1);
    RODAK_CHECK(write_gate.Wait());
    std::this_thread::sleep_for(480ms);

    uint32_t frame_ts = NowMs();
    rodakos::VoicePcmFrame quiet = SpeechFrame(0);
    quiet.vad_speech = false;
    std::fill(quiet.samples.begin(), quiet.samples.end(), 0);
    for (int i = 0; i < 4; ++i) {
        quiet.timestamp_ms = frame_ts;
        f.recorder.PushFrame(quiet);
        std::this_thread::sleep_for(60ms);
        frame_ts += 60;
    }
    for (int i = 0; i < 5; ++i) {
        f.recorder.PushFrame(SpeechFrame(frame_ts));
        std::this_thread::sleep_for(60ms);
        frame_ts += 60;
    }
    const unsigned expected_popped = f.recorder.popped.load();
    RODAK_CHECK(WaitUntil([&] { return f.transport.audio_sends.load() >= expected_popped; }));
    const unsigned sends_before_confirm = f.transport.audio_sends.load();
    f.transport.on_send_audio = [&](unsigned send_index) {
        if (send_index == sends_before_confirm + 1U) send_audio_gate.Enter();
    };
    f.transport.on_send_abort = [&] { abort_gate.Enter(); };

    f.recorder.PushFrame(SpeechFrame(frame_ts));
    RODAK_CHECK(send_audio_gate.Wait());
    // Release the in-flight speaker write while SendAudio stalls for 250 ms; PlaybackTask
    // must close hardware immediately and finish long before SendAudio unblocks.
    write_gate.Release();
    RODAK_CHECK(WaitUntil([&] { return !fake_codec::open; }));
    std::this_thread::sleep_for(250ms);
    send_audio_gate.Release();

    // While ProcessInterrupt is blocked in SendAbortSpeaking, a duplicate manual
    // InterruptSpeaking request must be rejected with zero extra aborts.
    RODAK_CHECK(abort_gate.Wait());
    RODAK_CHECK_FALSE(f.service.InterruptSpeaking());
    abort_gate.Release();

    RODAK_CHECK(WaitUntil([&] {
        return f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kListening;
    }));
    RODAK_CHECK_EQ(f.transport.aborts.load(), 1U);

    const auto timing = f.service.GetLastInterruptTimingSnapshot();
    RODAK_CHECK(timing.closed_by_playback_task);
    RODAK_CHECK_FALSE(timing.manual);
    RODAK_CHECK_FALSE(timing.was_draining_tail);
    RODAK_CHECK(timing.interrupt_confirm_us > 0);
    RODAK_CHECK(timing.playback_quiesced_us >= timing.interrupt_confirm_us);
    RODAK_CHECK(timing.last_write_return_us >= timing.interrupt_confirm_us);
    RODAK_CHECK(timing.output_close_begin_us >= timing.playback_quiesced_us);
    RODAK_CHECK(timing.output_close_return_us >= timing.output_close_begin_us);
    RODAK_CHECK(timing.output_close_return_us - timing.interrupt_confirm_us <= 80 * 1000);
    RODAK_CHECK(timing.send_audio_return_us > timing.output_close_return_us);
    RODAK_CHECK(timing.interrupt_process_enter_us >= timing.send_audio_return_us);
    RODAK_CHECK(timing.vad_start_begin_us >= timing.interrupt_process_enter_us);
    RODAK_CHECK(timing.vad_start_return_us >= timing.vad_start_begin_us);
    RODAK_CHECK(timing.abort_begin_us >= timing.vad_start_return_us);
    RODAK_CHECK(timing.abort_return_us >= timing.abort_begin_us);
}

RODAK_TEST("turn.accepted shows waiting for a reply until output.start") {
    Fixture f;
    f.StartInitialized();
    RODAK_CHECK_FALSE(f.service.GetStatusLightSnapshot().awaiting_reply);
    f.transport.TurnAccepted();
    const bool waiting = WaitUntil([&] { return f.service.GetStatusLightSnapshot().awaiting_reply; });
    RODAK_CHECK(waiting);
    // The wake supervisor reads this to keep its session watchdog off an accepted turn.
    RODAK_CHECK(f.service.GetState().awaiting_reply);
    RODAK_CHECK_EQ(f.service.GetPhaseSnapshot(), rodakos::VoiceAssistantPhase::kListening);
    RODAK_CHECK_EQ(f.service.GetStatusLightSnapshot().follow_up_remaining_ms, int64_t{-1});
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted);
    const bool speaking = WaitUntil([&] {
        const auto snapshot = f.service.GetStatusLightSnapshot();
        return snapshot.phase == rodakos::VoiceAssistantPhase::kSpeaking && !snapshot.awaiting_reply;
    });
    RODAK_CHECK(speaking);
    RODAK_CHECK_FALSE(f.service.GetState().awaiting_reply);
    // A turn.accepted that arrives while the reply plays is dropped.
    f.transport.TurnAccepted();
    std::this_thread::sleep_for(50ms);
    RODAK_CHECK_FALSE(f.service.GetStatusLightSnapshot().awaiting_reply);
}

RODAK_TEST("turn.progress shows the latest step only while the accepted turn waits") {
    using rodakos::VoiceTurnStage;
    Fixture f;
    f.StartInitialized();
    // Progress before turn.accepted is dropped.
    f.transport.TurnProgress(VoiceTurnStage::kThinking);
    std::this_thread::sleep_for(50ms);
    RODAK_CHECK_FALSE(f.service.GetTurnProgressSnapshot().awaiting_reply);
    RODAK_CHECK(f.service.GetTurnProgressSnapshot().stage == VoiceTurnStage::kNone);

    f.transport.TurnAccepted();
    const bool waiting = WaitUntil([&] { return f.service.GetTurnProgressSnapshot().awaiting_reply; });
    RODAK_CHECK(waiting);
    RODAK_CHECK(f.service.GetTurnProgressSnapshot().stage == VoiceTurnStage::kNone);
    f.transport.TurnProgress(VoiceTurnStage::kTool, "正在查询天气");
    const bool tool = WaitUntil([&] {
        const auto snapshot = f.service.GetTurnProgressSnapshot();
        return snapshot.stage == VoiceTurnStage::kTool && snapshot.label == "正在查询天气";
    });
    RODAK_CHECK(tool);
    RODAK_CHECK(f.service.GetState().turn_stage == VoiceTurnStage::kTool);
    // A step without a label clears the previous label.
    f.transport.TurnProgress(VoiceTurnStage::kComposing);
    const bool composing = WaitUntil([&] {
        const auto snapshot = f.service.GetTurnProgressSnapshot();
        return snapshot.stage == VoiceTurnStage::kComposing && snapshot.label.empty();
    });
    RODAK_CHECK(composing);

    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted);
    const bool speaking = WaitUntil([&] { return !f.service.GetTurnProgressSnapshot().awaiting_reply; });
    RODAK_CHECK(speaking);
    RODAK_CHECK(f.service.GetTurnProgressSnapshot().stage == VoiceTurnStage::kNone);
    RODAK_CHECK(f.service.GetState().turn_label.empty());
    // Progress after output.start is dropped.
    f.transport.TurnProgress(VoiceTurnStage::kTool, "x");
    std::this_thread::sleep_for(50ms);
    RODAK_CHECK(f.service.GetTurnProgressSnapshot().stage == VoiceTurnStage::kNone);
}

RODAK_TEST("a new accepted turn starts without the previous turn's step") {
    using rodakos::VoiceTurnStage;
    Fixture f;
    f.StartInitialized();
    f.transport.TurnAccepted();
    f.transport.TurnProgress(VoiceTurnStage::kTool, "正在查询天气");
    const bool tool = WaitUntil([&] {
        return f.service.GetTurnProgressSnapshot().stage == VoiceTurnStage::kTool;
    });
    RODAK_CHECK(tool);
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted);
    const bool speaking = WaitUntil([&] {
        return f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kSpeaking;
    });
    RODAK_CHECK(speaking);
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStopped);
    const bool listening = WaitUntil([&] {
        return f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kListening;
    });
    RODAK_CHECK(listening);
    f.transport.TurnAccepted();
    const bool waiting = WaitUntil([&] { return f.service.GetTurnProgressSnapshot().awaiting_reply; });
    RODAK_CHECK(waiting);
    const auto snapshot = f.service.GetTurnProgressSnapshot();
    RODAK_CHECK(snapshot.stage == VoiceTurnStage::kNone);
    RODAK_CHECK(snapshot.label.empty());
}

RODAK_TEST("end of reply plays the queued tail before closing and re-arming listening") {
    Fixture f;
    f.StartInitialized();
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted);
    for (uint8_t marker = 1; marker <= 3; ++marker) f.transport.SpeakingAudio(marker);
    const bool speaking = WaitUntil([&] {
        return f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kSpeaking;
    });
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStopped);
    // The output closes only after the last queued frame was written.
    const bool closed = WaitUntil([] { return CountMarker(3) == 960 * 4 && !fake_codec::open; });
    const bool listening = WaitUntil([&] {
        return f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kListening;
    });
    RODAK_CHECK(speaking);
    RODAK_CHECK(closed);
    RODAK_CHECK(listening);
    RODAK_CHECK_EQ(CountMarker(1), size_t{960 * 4});
    RODAK_CHECK_EQ(CountMarker(2), size_t{960 * 4});
}

RODAK_TEST("Stop while the speaker write is blocked waits for it before closing output") {
    Fixture f;
    f.StartInitialized();
    retirement_host::Gate write_gate;
    std::atomic<bool> hold{true};
    std::atomic<bool> closed_during_write{false};
    fake_codec::SetOnWrite([&] { if (hold.exchange(false)) write_gate.Enter(); });
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted);
    f.transport.SpeakingAudio(1);
    f.transport.SpeakingAudio(2);
    const bool writing = write_gate.Wait();
    std::atomic<bool> stopped{false};
    std::thread stopper([&] { f.service.StopInteraction(); stopped = true; });
    std::this_thread::sleep_for(40ms);
    closed_during_write = !fake_codec::open;
    const bool returned_early = stopped.load();
    write_gate.Release();
    stopper.join();
    fake_codec::SetOnWrite({});
    RODAK_CHECK(writing);
    RODAK_CHECK_FALSE(returned_early);
    RODAK_CHECK_FALSE(closed_during_write.load());
    RODAK_CHECK_EQ(CountMarker(2), size_t{0});
    RODAK_CHECK_FALSE(fake_codec::open);
    RODAK_CHECK_EQ(f.service.GetPhaseSnapshot(), rodakos::VoiceAssistantPhase::kIdle);
}

#ifndef RODAK_ASSISTANT_LEGACY_BASELINE
#include "opus_decoder.h"

RODAK_TEST("24 kHz and 48 kHz downlink frames decode to 16 kHz for shared I2S0 capture") {
    Fixture f;
    fake_codec::required_sample_rate = 16000;
    f.StartInitialized();
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted);
    f.transport.SpeakingAudio(5, 1, 24000);
    f.transport.SpeakingAudio(6, 1, 48000);
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStopped);
    const bool drained = WaitUntil([] { return CountMarker(6) == 960 * 4 && !fake_codec::open; });
    const bool listening = WaitUntil([&] {
        return f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kListening;
    });
    RODAK_CHECK(drained);
    RODAK_CHECK(listening);
    RODAK_CHECK_EQ(fake_opus_decoder::last_sample_rate, 16000);
    RODAK_CHECK_EQ(fake_codec::format.sample_rate, 16000u);
    RODAK_CHECK_EQ(CountMarker(5), size_t{960 * 4});
}

RODAK_TEST("reply captions switch when their frame reaches the speaker and clear on drain") {
    Fixture f;
    f.StartInitialized();
    retirement_host::Gate write_gate;
    std::atomic<int> writes{0};
    // A 960-sample frame is two codec writes, so write #2 starts frame 2 after frame 1 counted.
    fake_codec::SetOnWrite([&] { if (writes.fetch_add(1) == 2) write_gate.Enter(); });
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted, 5);
    // Both cues arrive before any audio is written, as they do on the wire.
    f.transport.Caption(5, 1, 2, "第一句");
    f.transport.Caption(5, 3, 4, "第二句");
    const uint32_t start_revision = f.service.GetVoiceDisplayRevision();
    for (uint8_t marker = 1; marker <= 4; ++marker) {
        f.transport.SpeakingAudio(marker, 5, 16000, marker);
    }
    const bool writing = write_gate.Wait();
    // Frame 2 is being written; frame 3, which starts the second sentence, has not been.
    const std::string while_writing = f.service.GetTurnProgressSnapshot().caption;
    const uint32_t revision_while_writing = f.service.GetVoiceDisplayRevision();
    write_gate.Release();
    RODAK_CHECK(writing);
    RODAK_CHECK_EQ(while_writing, std::string("第一句"));
    RODAK_CHECK(revision_while_writing != start_revision);
    const bool second = WaitUntil([&] {
        return f.service.GetTurnProgressSnapshot().caption == "第二句";
    });
    RODAK_CHECK(second);
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStopped, 5);
    const bool cleared = WaitUntil([&] {
        return f.service.GetTurnProgressSnapshot().caption.empty() && !fake_codec::open;
    });
    fake_codec::SetOnWrite({});
    RODAK_CHECK(cleared);
}

RODAK_TEST("output.start text captions a short reply and an interrupt clears it at once") {
    Fixture f;
    f.StartInitialized();
    retirement_host::Gate write_gate;
    std::atomic<int> writes{0};
    // Park at frame 2 (codec write #2), after frame 1 reached the speaker and was counted.
    fake_codec::SetOnWrite([&] { if (writes.fetch_add(1) == 2) write_gate.Enter(); });
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted, 6, "好的，马上打开。");
    const bool empty_before_audio = f.service.GetTurnProgressSnapshot().caption.empty();
    for (uint8_t marker = 1; marker <= 3; ++marker) f.transport.SpeakingAudio(marker, 6, 16000, marker);
    const bool writing = write_gate.Wait();
    const std::string shown = f.service.GetTurnProgressSnapshot().caption;
    const bool interrupted = f.service.InterruptSpeaking();
    // Checks run after the release so a failure cannot leave the speaker write parked.
    write_gate.Release();
    const bool cleared = WaitUntil([&] { return f.service.GetTurnProgressSnapshot().caption.empty(); });
    fake_codec::SetOnWrite({});
    RODAK_CHECK(empty_before_audio);
    RODAK_CHECK(writing);
    RODAK_CHECK_EQ(shown, std::string("好的，马上打开。"));
    RODAK_CHECK(interrupted);
    RODAK_CHECK(cleared);
}

RODAK_TEST("output stop diagnostics are allowlisted and never include server text") {
    RODAK_CHECK_EQ(std::string(rodakos::VoiceOutputStopLabel("")), std::string("completed"));
    RODAK_CHECK_EQ(std::string(rodakos::VoiceOutputStopLabel("completed")), std::string("completed"));
    RODAK_CHECK_EQ(std::string(rodakos::VoiceOutputStopLabel("interrupted")), std::string("interrupted"));
    RODAK_CHECK_EQ(std::string(rodakos::VoiceOutputStopLabel("private text\nreason=interrupted")),
                   std::string("unknown"));
}

RODAK_TEST("all output stop reasons preserve the queued tail and re-arm without a local abort") {
    for (const char* reason : {"interrupted", "completed", "unknown-future-reason"}) {
        Fixture f;
        f.StartInitialized();
        f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted, 3);
        f.transport.SpeakingAudio(9, 3);
        f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStopped, 3, reason);
        RODAK_CHECK(WaitUntil([] { return CountMarker(9) == 960 * 4 && !fake_codec::open; }));
        RODAK_CHECK(WaitUntil([&] {
            return f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kListening;
        }));
        RODAK_CHECK_EQ(f.transport.aborts.load(), 0U);
        RODAK_CHECK_EQ(f.transport.session_ends.load(), 0U);
    }
}

RODAK_TEST("epochless output.stop after tagged output.start drains and re-arms follow-up") {
    Fixture f;
    f.StartInitialized();
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted, 3);
    f.transport.SpeakingAudio(9, 3);
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStopped, 0);
    const bool drained = WaitUntil([] { return CountMarker(9) == 960 * 4 && !fake_codec::open; });
    const bool listening = WaitUntil([&] {
        return f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kListening;
    });
    RODAK_CHECK(drained);
    RODAK_CHECK(listening);
}

RODAK_TEST("barge-in during queued TTS tail after output.stop cuts speaker and starts follow-up") {
    Fixture f;
    f.StartInitialized();
    const unsigned initial_listens = f.transport.listen_starts.load();
    retirement_host::Gate write_gate;
    std::atomic<int> writes{0};
    fake_codec::SetOnWrite([&] { if (writes.fetch_add(1) == 2) write_gate.Enter(); });
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted, 2);
    for (uint8_t marker = 1; marker <= 6; ++marker) f.transport.SpeakingAudio(marker, 2);
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStopped, 2);
    const bool writing = write_gate.Wait();
    std::this_thread::sleep_for(480ms);
    uint32_t frame_ts = NowMs();
    rodakos::VoicePcmFrame quiet = SpeechFrame(0);
    quiet.vad_speech = false;
    std::fill(quiet.samples.begin(), quiet.samples.end(), 0);
    for (int i = 0; i < 4; ++i) {
        quiet.timestamp_ms = frame_ts;
        f.recorder.PushFrame(quiet);
        std::this_thread::sleep_for(60ms);
        frame_ts += 60;
    }
    for (int i = 0; i < 8 && f.transport.aborts.load() == 0; ++i) {
        f.recorder.PushFrame(SpeechFrame(frame_ts));
        std::this_thread::sleep_for(60ms);
        frame_ts += 60;
    }
    const bool aborted = WaitUntil([&] { return f.transport.aborts.load() == 1; });
    write_gate.Release();
    const bool listening = WaitUntil([&] {
        return f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kListening &&
               f.transport.listen_starts.load() > initial_listens;
    });
    fake_codec::SetOnWrite({});
    RODAK_CHECK(writing);
    RODAK_CHECK(aborted);
    RODAK_CHECK(listening);
    // Tail barge-in after output.stop must not emit unpaired pre-input.start VAD events.
    RODAK_CHECK_EQ(f.transport.vad_starts.load(), 0u);
    RODAK_CHECK_EQ(f.transport.vad_ends.load(), 0u);
    for (int16_t marker = 3; marker <= 6; ++marker) RODAK_CHECK_EQ(CountMarker(marker), size_t{0});
}

RODAK_TEST("barge-in confirming on the same cycle as queued output.stop still re-arms follow-up") {
    Fixture f;
    f.StartInitialized();
    const unsigned initial_listens = f.transport.listen_starts.load();
    retirement_host::Gate write_gate;
    std::atomic<int> writes{0};
    fake_codec::SetOnWrite([&] { if (writes.fetch_add(1) == 2) write_gate.Enter(); });
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted, 4);
    for (uint8_t marker = 1; marker <= 4; ++marker) f.transport.SpeakingAudio(marker, 4);
    RODAK_CHECK(write_gate.Wait());
    std::this_thread::sleep_for(480ms);
    uint32_t frame_ts = NowMs();
    rodakos::VoicePcmFrame quiet = SpeechFrame(0);
    quiet.vad_speech = false;
    std::fill(quiet.samples.begin(), quiet.samples.end(), 0);
    for (int i = 0; i < 4; ++i) {
        quiet.timestamp_ms = frame_ts;
        f.recorder.PushFrame(quiet);
        std::this_thread::sleep_for(60ms);
        frame_ts += 60;
    }
    for (int i = 0; i < 5; ++i) {
        f.recorder.PushFrame(SpeechFrame(frame_ts));
        std::this_thread::sleep_for(60ms);
        frame_ts += 60;
    }
    // Queue output.stop together with the 6th confirming speech frame so SendNextAudioFrame
    // can confirm interrupt_pending_ while kSpeakingStopped is still sitting in inbound_events_.
    f.recorder.PushFrame(SpeechFrame(frame_ts));
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStopped, 4);
    const bool aborted = WaitUntil([&] { return f.transport.aborts.load() == 1; });
    write_gate.Release();
    RODAK_CHECK(aborted);
    RODAK_CHECK(WaitUntil([&] {
        return f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kListening &&
               f.transport.listen_starts.load() > initial_listens;
    }));
    fake_codec::SetOnWrite({});
    RODAK_CHECK_EQ(f.transport.vad_ends.load(), 0u);
}

RODAK_TEST("server-authoritative VAD suppresses vad events without blocking next reply barge-in") {
    Fixture f;
    f.transport.suppress_vad = true;
    f.StartInitialized();
    for (uint32_t epoch : {1U, 2U}) {
        retirement_host::Gate write_gate;
        std::atomic<int> writes{0};
        fake_codec::SetOnWrite([&] { if (writes.fetch_add(1) == 2) write_gate.Enter(); });
        f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted, epoch);
        for (uint8_t marker = 1; marker <= 5; ++marker) f.transport.SpeakingAudio(marker, epoch);
        RODAK_CHECK(write_gate.Wait());
        std::this_thread::sleep_for(480ms);
        uint32_t frame_ts = NowMs();
        rodakos::VoicePcmFrame quiet = SpeechFrame(0);
        quiet.vad_speech = false;
        std::fill(quiet.samples.begin(), quiet.samples.end(), 0);
        for (int i = 0; i < 4; ++i) {
            quiet.timestamp_ms = frame_ts;
            f.recorder.PushFrame(quiet);
            std::this_thread::sleep_for(60ms);
            frame_ts += 60;
        }
        const unsigned aborts_before = f.transport.aborts.load();
        for (int i = 0; i < 8 && f.transport.aborts.load() == aborts_before; ++i) {
            f.recorder.PushFrame(SpeechFrame(frame_ts));
            std::this_thread::sleep_for(60ms);
            frame_ts += 60;
        }
        const bool aborted =
            WaitUntil([&] { return f.transport.aborts.load() == aborts_before + 1; });
        write_gate.Release();
        RODAK_CHECK(aborted);
        RODAK_CHECK(WaitUntil([&] {
            return f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kListening;
        }));
        fake_codec::SetOnWrite({});
        // Note: no 600 ms silence between epoch 1 and epoch 2; epoch 2 barge-in still succeeds!
    }
    RODAK_CHECK_EQ(f.transport.vad_starts.load(), 0u);
    RODAK_CHECK_EQ(f.transport.vad_ends.load(), 0u);
    RODAK_CHECK_EQ(f.transport.aborts.load(), 2u);
}

RODAK_TEST("device-authoritative VAD emits start and end boundaries in listening mode") {
    Fixture f;
    f.transport.device_authoritative_vad = true;
    f.StartInitialized();
    uint32_t frame_ts = NowMs();
    f.recorder.PushFrame(SpeechFrame(frame_ts));
    RODAK_CHECK(WaitUntil([&] { return f.transport.vad_starts.load() == 1u; }));
    rodakos::VoicePcmFrame quiet = SpeechFrame(0);
    // Sub-threshold VAD flicker (< -48 dBFS) must still count as silence for vad:end.
    quiet.vad_speech = true;
    for (size_t i = 0; i < quiet.samples.size(); ++i) quiet.samples[i] = i % 2 ? 20 : -20;
    for (int i = 0; i < 10; ++i) {
        std::this_thread::sleep_for(60ms);
        frame_ts += 60;
        quiet.timestamp_ms = frame_ts;
        f.recorder.PushFrame(quiet);
    }
    RODAK_CHECK(WaitUntil([&] { return f.transport.vad_ends.load() == 1u; }));
}

namespace {
// Alternating +/-amplitude: AC power amplitude^2.
rodakos::VoicePcmFrame ToneFrame(uint32_t timestamp_ms, int16_t amplitude, bool vad_speech,
                                 bool adc_headroom = false) {
    rodakos::VoicePcmFrame frame = SpeechFrame(timestamp_ms);
    for (size_t i = 0; i < frame.samples.size(); ++i) {
        frame.samples[i] = static_cast<int16_t>(i % 2 ? amplitude : -amplitude);
    }
    frame.vad_speech = vad_speech;
    frame.adc_headroom = adc_headroom;
    return frame;
}

// Pushes frames paced to their timestamps so every one passes the 300 ms freshness gate and
// keeps a 60 ms cadence, then waits for the I/O task to consume each.
void PushRealtime(Fixture& f, uint32_t& frame_ts, int count, int16_t amplitude, bool vad_speech,
                  bool adc_headroom = false, const std::function<bool()>& stop = {}) {
    for (int i = 0; i < count && !(stop && stop()); ++i) {
        const unsigned before = f.recorder.popped.load();
        f.recorder.PushFrame(ToneFrame(frame_ts, amplitude, vad_speech, adc_headroom));
        RODAK_CHECK(WaitUntil([&] { return f.recorder.popped.load() > before; }));
        frame_ts += 60;
        const int32_t ahead_ms = static_cast<int32_t>(frame_ts - NowMs());
        if (ahead_ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(ahead_ms));
    }
}

// Starts `epoch` with its second speaker frame parked like a full DMA ring, waits out the
// playback grace and arms barge-in with 240 ms of silence.
void ParkPlaybackAndArmBargeIn(Fixture& f, retirement_host::Gate& write_gate,
                               std::atomic<int>& writes, uint32_t epoch, uint32_t& frame_ts) {
    fake_codec::SetOnWrite([&] { if (writes.fetch_add(1) == 2) write_gate.Enter(); });
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted, epoch);
    for (uint8_t marker = 1; marker <= 5; ++marker) f.transport.SpeakingAudio(marker, epoch);
    RODAK_CHECK(write_gate.Wait());
    std::this_thread::sleep_for(480ms);
    frame_ts = NowMs();
    PushRealtime(f, frame_ts, 4, 0, false);
}

// Barge-in with loud speech; returns once the service listens again after the abort.
void HybridBargeIn(Fixture& f, uint32_t epoch) {
    retirement_host::Gate write_gate;
    std::atomic<int> writes{0};
    uint32_t frame_ts = 0;
    ParkPlaybackAndArmBargeIn(f, write_gate, writes, epoch, frame_ts);
    PushRealtime(f, frame_ts, 8, 1000, true, false,
                 [&] { return f.transport.aborts.load() != 0; });
    const bool aborted = WaitUntil([&] { return f.transport.aborts.load() == 1; });
    write_gate.Release();
    const bool listening = WaitUntil([&] {
        return f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kListening;
    });
    fake_codec::SetOnWrite({});
    RODAK_CHECK(aborted);
    RODAK_CHECK(listening);
}
}  // namespace

RODAK_TEST("hybrid-fallback barge-in dropped as empty ASR reopens with a paired epoch-0 VAD turn") {
    using Log = Transport::VadLog;
    Fixture f;
    f.StartInitialized();
    const unsigned initial_listens = f.transport.listen_starts.load();
    HybridBargeIn(f, 2);
    RODAK_CHECK_EQ(f.transport.listen_starts.load(), initial_listens);
    const Log starts = f.transport.VadStarts();
    RODAK_CHECK_EQ(starts.size(), size_t{1});
    const uint32_t first = starts.at(0).first;
    RODAK_CHECK_EQ(starts.at(0).second, 2u);

    // The barge-in utterance ends after 600 ms of silence; the server drops it without
    // turn.accepted, so the session stays listening with no input.start in flight.
    uint32_t frame_ts = NowMs();
    PushRealtime(f, frame_ts, 12, 0, false, false,
                 [&] { return f.transport.vad_ends.load() != 0; });
    RODAK_CHECK(WaitUntil([&] { return f.transport.vad_ends.load() == 1u; }));
    RODAK_CHECK((f.transport.VadEnds() == Log{{first, 2u}}));
    RODAK_CHECK_FALSE(f.service.GetState().awaiting_reply);

    // The user speaks again: a fresh epoch-0 pair delimits the new utterance.
    PushRealtime(f, frame_ts, 3, 1000, true);
    RODAK_CHECK((f.transport.VadStarts() == Log{{first, 2u}, {first + 1, 0u}}));
    PushRealtime(f, frame_ts, 12, 0, false, false,
                 [&] { return f.transport.vad_ends.load() != 1; });
    RODAK_CHECK(WaitUntil([&] { return f.transport.vad_ends.load() == 2u; }));
    RODAK_CHECK((f.transport.VadEnds() == Log{{first, 2u}, {first + 1, 0u}}));
    RODAK_CHECK_EQ(f.transport.listen_starts.load(), initial_listens);

    // The server answers; the regular follow-up turn re-arms with input.start and owns the
    // boundaries again, so speech there sends no device vad:start.
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStarted, 3);
    f.transport.SpeakingAudio(9, 3);
    f.transport.SpeakingEvent(VoiceInboundEventType::kSpeakingStopped, 3);
    RODAK_CHECK(WaitUntil([&] {
        return f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kListening &&
               f.transport.listen_starts.load() == initial_listens + 1;
    }));
    frame_ts = NowMs();
    PushRealtime(f, frame_ts, 4, 1000, true);
    PushRealtime(f, frame_ts, 12, 0, false);
    RODAK_CHECK_EQ(f.transport.vad_starts.load(), 2u);
    RODAK_CHECK_EQ(f.transport.vad_ends.load(), 2u);
}

RODAK_TEST("hybrid fallback rejects isolated clicks without losing the next speech onset") {
    ReplayEncoder encoder;
    Fixture f;
    f.StartInitialized();
    HybridBargeIn(f, 2);
    uint32_t frame_ts = NowMs();
    PushRealtime(f, frame_ts, 12, 0, false, false,
                 [&] { return f.transport.vad_ends.load() != 0; });
    RODAK_CHECK(WaitUntil([&] { return f.transport.vad_ends.load() == 1u; }));
    const auto initial_sends = f.transport.audio_sends.load();
    const auto initial_listens = f.transport.listen_starts.load();
    // A boundary here would preempt the pending ASR before turn.accepted.
    PushRealtime(f, frame_ts, 1, 1000, true);
    PushRealtime(f, frame_ts, 2, 0, false);
    RODAK_CHECK_EQ(f.transport.vad_starts.load(), 1u);

    // On COM6 a second start cancelled the pending ASR 27 ms later.
    // Model a burst spanning two capture frames.
    PushRealtime(f, frame_ts, 2, 1000, true);
    PushRealtime(f, frame_ts, 10, 0, false);
    RODAK_CHECK_EQ(f.transport.vad_starts.load(), 1u);
    RODAK_CHECK_EQ(f.transport.vad_ends.load(), 1u);

    PushRealtime(f, frame_ts, 1, 150, true);
    frame_ts += 120;
    std::this_thread::sleep_for(120ms);
    const uint32_t onset = frame_ts - 60;
    PushRealtime(f, frame_ts, 1, 1000, true);
    RODAK_CHECK_EQ(f.transport.vad_starts.load(), 1u);
    PushRealtime(f, frame_ts, 1, 150, true);
    RODAK_CHECK_EQ(f.transport.vad_starts.load(), 1u);
    PushRealtime(f, frame_ts, 1, 150, true);
    RODAK_CHECK(WaitUntil([&] { return f.transport.vad_starts.load() == 2u; }));
    RODAK_CHECK_EQ(f.transport.last_vad_onset.load(), onset);
    RODAK_CHECK_EQ(f.transport.VadStarts().back().second, 0U);
    RODAK_CHECK(WaitUntil([&] { return f.transport.audio_sends.load() >= initial_sends + 19; }));
    PushRealtime(f, frame_ts, 12, 0, false, false,
                 [&] { return f.transport.vad_ends.load() == 2u; });
    RODAK_CHECK(WaitUntil([&] { return f.transport.vad_ends.load() == 2u; }));
    RODAK_CHECK(f.transport.VadStarts() == f.transport.VadEnds());
    RODAK_CHECK_EQ(f.transport.listen_starts.load(), initial_listens);
}

RODAK_TEST("hybrid fallback bounds a weak prefix and waits for the first strong frame") {
    Fixture f;
    f.StartInitialized();
    HybridBargeIn(f, 2);
    uint32_t frame_ts = NowMs();
    PushRealtime(f, frame_ts, 12, 0, false, false,
                 [&] { return f.transport.vad_ends.load() != 0; });
    RODAK_CHECK(WaitUntil([&] { return f.transport.vad_ends.load() == 1u; }));

    PushRealtime(f, frame_ts, 8, 150, true);
    RODAK_CHECK_EQ(f.transport.vad_starts.load(), 1u);
    const uint32_t onset = frame_ts - 360;
    PushRealtime(f, frame_ts, 1, 1000, true);
    RODAK_CHECK(WaitUntil([&] { return f.transport.vad_starts.load() == 2u; }));
    RODAK_CHECK_EQ(f.transport.last_vad_onset.load(), onset);
    RODAK_CHECK_EQ(f.transport.VadStarts().back().second, 0u);
    PushRealtime(f, frame_ts, 12, 0, false, false,
                 [&] { return f.transport.vad_ends.load() == 2u; });
    RODAK_CHECK(WaitUntil([&] { return f.transport.vad_ends.load() == 2u; }));
    RODAK_CHECK(f.transport.VadStarts() == f.transport.VadEnds());
}

RODAK_TEST("hybrid-fallback barge-in followed by turn.accepted sends no further vad:start") {
    Fixture f;
    f.StartInitialized();
    HybridBargeIn(f, 2);
    uint32_t frame_ts = NowMs();
    PushRealtime(f, frame_ts, 12, 0, false, false,
                 [&] { return f.transport.vad_ends.load() != 0; });
    RODAK_CHECK(WaitUntil([&] { return f.transport.vad_ends.load() == 1u; }));
    PushRealtime(f, frame_ts, 2, 1000, true);
    RODAK_CHECK_EQ(f.transport.vad_starts.load(), 1u);
    f.transport.TurnAccepted();
    RODAK_CHECK(WaitUntil([&] { return f.service.GetState().awaiting_reply; }));

    // Slow ASR: neither the user's speech nor noise may flush the accepted turn's buffer.
    PushRealtime(f, frame_ts, 4, 1000, true);
    PushRealtime(f, frame_ts, 12, 0, false);
    PushRealtime(f, frame_ts, 2, 1000, true);
    RODAK_CHECK_EQ(f.transport.vad_starts.load(), 1u);
    RODAK_CHECK_EQ(f.transport.vad_ends.load(), 1u);
    RODAK_CHECK(f.service.GetState().awaiting_reply);
    RODAK_CHECK_EQ(f.service.GetPhaseSnapshot(), rodakos::VoiceAssistantPhase::kListening);
}

RODAK_TEST("hybrid-fallback without a barge-in sends no listening vad:start") {
    Fixture f;
    f.StartInitialized();
    uint32_t frame_ts = NowMs();
    PushRealtime(f, frame_ts, 4, 1000, true);
    PushRealtime(f, frame_ts, 12, 0, false);
    RODAK_CHECK_EQ(f.transport.vad_starts.load(), 0u);
    RODAK_CHECK_EQ(f.transport.vad_ends.load(), 0u);
}

RODAK_TEST("ADC headroom frames scale the service barge-in floor by -6 dB") {
    Fixture f;
    f.StartInitialized();
    retirement_host::Gate write_gate;
    std::atomic<int> writes{0};
    uint32_t frame_ts = 0;
    ParkPlaybackAndArmBargeIn(f, write_gate, writes, 2, frame_ts);
    // Power 40,000: below the 30 dB floor (65,536), above the 24 dB floor (16,384).
    constexpr int16_t kSixDbDown = 200;
    PushRealtime(f, frame_ts, 10, kSixDbDown, true, false);
    const unsigned quiet_aborts = f.transport.aborts.load();
    PushRealtime(f, frame_ts, 4, 0, false);
    PushRealtime(f, frame_ts, 10, kSixDbDown, true, true,
                 [&] { return f.transport.aborts.load() != 0; });
    const bool aborted = WaitUntil([&] { return f.transport.aborts.load() == 1; });
    write_gate.Release();
    const bool listening = WaitUntil([&] {
        return f.service.GetPhaseSnapshot() == rodakos::VoiceAssistantPhase::kListening;
    });
    fake_codec::SetOnWrite({});
    RODAK_CHECK_EQ(quiet_aborts, 0u);
    RODAK_CHECK(aborted);
    RODAK_CHECK(listening);
    RODAK_CHECK_EQ(f.transport.vad_starts.load(), 1u);
}

RODAK_TEST("headroom rumble and narrow playback ringing stay on the uplink without aborting the reply") {
    ReplayEncoder encoder;
    Fixture f;
    f.StartInitialized();
    retirement_host::Gate write_gate;
    std::atomic<int> writes{0};
    uint32_t frame_ts = 0;
    ParkPlaybackAndArmBargeIn(f, write_gate, writes, 2, frame_ts);
    const unsigned before = f.transport.audio_sends.load();
    struct PlaybackTail {
        uint32_t input;
        int hz;
        int amplitude;
        int secondary_hz;
        int secondary_amplitude;
    };
    constexpr PlaybackTail tails[] = {
        {24000, 50, 210, 0, 0},
        {2153683, 1850, 600, 0, 0},
        {2326185, 1900, 425, 450, 300},
        {3871144, 67, 1314, 750, 82},
        {100960, 433, 220, 0, 0},
        {1303968, 583, 463, 0, 0},
        {52966, 300, 200, 1200, 12},
        {318846, 470, 400, 1200, 20},
    };
    constexpr int frames_per_tail = 8;
    for (const auto& tail : tails) {
        for (int n = 0; n < frames_per_tail; ++n) {
            auto frame = SpeechFrame(frame_ts);
            frame.adc_headroom = true;
            frame.input_power = tail.input;
            for (size_t i = 0; i < frame.samples.size(); ++i) {
                const double t = 6.283185307179586 * i / 16000;
                frame.samples[i] = static_cast<int16_t>(
                    tail.amplitude * std::sin(t * tail.hz) +
                    tail.secondary_amplitude * std::sin(t * tail.secondary_hz));
            }
            f.recorder.PushFrame(std::move(frame));
            frame_ts += 60;
            const int32_t ahead = static_cast<int32_t>(frame_ts - NowMs());
            if (ahead > 0) std::this_thread::sleep_for(std::chrono::milliseconds(ahead));
        }
    }
    const bool sent = WaitUntil([&] {
        return f.transport.audio_sends.load() >= before + std::size(tails) * frames_per_tail;
    });
    const unsigned early_aborts = f.transport.aborts.load();
    PushRealtime(f, frame_ts, 4, 0, false, true);
    PushRealtime(f, frame_ts, 8, 220, true, true, [&] { return f.transport.aborts.load() != 0; });
    const bool aborted = WaitUntil([&] {
        return f.transport.aborts.load() == 1 && f.transport.vad_starts.load() == 1;
    });
    write_gate.Release();
    fake_codec::SetOnWrite({});
    RODAK_CHECK(sent);
    RODAK_CHECK_EQ(early_aborts, 0U);
    RODAK_CHECK(aborted);
    RODAK_CHECK_EQ(f.transport.aborts.load(), 1U);
}

RODAK_TEST("ADC headroom frames scale the listening speech and vad:start floors by -6 dB") {
    Fixture f;
    f.transport.device_authoritative_vad = true;
    f.StartInitialized();
    uint32_t frame_ts = NowMs();
    // Power 10,000: below the 30 dB listening floor (16,384), above the 24 dB one (4,096).
    PushRealtime(f, frame_ts, 1, 100, true, false);
    RODAK_CHECK_FALSE(f.service.GetStatusLightSnapshot().user_speech);
    PushRealtime(f, frame_ts, 1, 100, true, true);
    RODAK_CHECK(WaitUntil([&] { return f.service.GetStatusLightSnapshot().user_speech; }));
    RODAK_CHECK_EQ(f.transport.vad_starts.load(), 0u);
    // Power 40,000: below the 30 dB vad:start floor (65,536), above the 24 dB one (16,384).
    PushRealtime(f, frame_ts, 2, 200, true, false);
    RODAK_CHECK_EQ(f.transport.vad_starts.load(), 0u);
    PushRealtime(f, frame_ts, 1, 200, true, true);
    RODAK_CHECK(WaitUntil([&] { return f.transport.vad_starts.load() == 1u; }));
    PushRealtime(f, frame_ts, 12, 0, false, true,
                 [&] { return f.transport.vad_ends.load() != 0; });
    RODAK_CHECK(WaitUntil([&] { return f.transport.vad_ends.load() == 1u; }));
}

RODAK_TEST("quiet VAD noise flicker in listening mode does not light up user speech") {
    Fixture f;
    f.StartInitialized();
    rodakos::VoicePcmFrame hiss = SpeechFrame(NowMs());
    for (size_t i = 0; i < hiss.samples.size(); ++i) hiss.samples[i] = i % 2 ? 20 : -20;
    const unsigned before = f.recorder.popped.load();
    f.recorder.PushFrame(std::move(hiss));
    RODAK_CHECK(WaitUntil([&] { return f.recorder.popped.load() == before + 1; }));
    RODAK_CHECK_FALSE(f.service.GetStatusLightSnapshot().user_speech);
}
#endif

#ifndef RODAK_ASSISTANT_LEGACY_BASELINE
#include "phone_os/voice_announce_admission.h"
#include <algorithm>
#include <future>

namespace {
using Admission = rodakos::VoiceAnnounceAdmission<rodakos::VoiceAssistantService>;

// The production admission template driven against the real VoiceAssistantService. The wake
// task queue, timer and clock are deterministic stand-ins with main.cc's acceptance rules.
struct AnnounceHarness {
    explicit AnnounceHarness(Fixture& fixture) : f(fixture), admission(fixture.service) {
        admission.SetHooks({
            .now_us = [this] { return now_us.load(); },
            .music_playing = [this] { return music_playing.load(); },
            .binding_epoch = [this] { ++epoch_reads; return epoch.load(); },
            // Mirrors DeviceCloudConfigService::RunIfBindingCurrent: the cloud lock is held
            // across the binding check and the commit.
            .commit_if_binding = [this](uint32_t stamp, void (*commit)(void*), void* context) {
                std::function<void()> hook;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    hook = std::exchange(before_fence, {});
                }
                if (hook) hook();
                std::lock_guard<std::recursive_mutex> cloud_lock(cloud);
                ++fence_calls;
                if (stamp == 0 || stamp != epoch.load()) return false;
                rodakos_test::BeginAllocationProbe();
                commit(context);
                fence_allocations += rodakos_test::EndAllocationProbe().count;
                std::function<void()> after;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    after = std::exchange(after_commit, {});
                }
                if (after) after();
                return true;
            },
            .queue_immediate = [this](uint32_t ticket) {
                return Queue([this, ticket] { admission.RunImmediate(ticket); });
            },
            .queue_deferred = [this](uint32_t ticket) {
                return Queue([this, ticket] { admission.RunDeferred(ticket); });
            },
            .arm_timer = [this](uint32_t delay_ms) {
                std::lock_guard<std::mutex> lock(mutex);
                armed.push_back(delay_ms);
            },
        });
        f.service.SetDeferredAnnounceCallback([this](const rodakos::VoiceAnnounceRecord& record) {
            ++idle_callbacks;
            admission.OnAssistantIdle(record);
        });
    }
    ~AnnounceHarness() {
        f.service.StopInteraction();
        f.service.SetDeferredAnnounceCallback({});
    }
    bool Queue(std::function<void()> command) {
        std::lock_guard<std::mutex> lock(mutex);
        if (wake_busy || pending) return false;
        pending = std::move(command);
        return true;
    }
    // Runs the queued command as the wake notification task would.
    bool RunWake() {
        std::function<void()> command;
        {
            std::lock_guard<std::mutex> lock(mutex);
            command = std::move(pending);
            pending = {};
        }
        if (!command) return false;
        command();
        return true;
    }
    bool HasPending() {
        std::lock_guard<std::mutex> lock(mutex);
        return static_cast<bool>(pending);
    }
    // The wake task discards its pending command when it stops (VoiceAudioFrontend Stop).
    void DropPending() {
        std::lock_guard<std::mutex> lock(mutex);
        pending = {};
    }
    // Removes the queued command without running it, as a call dequeued but not yet run.
    std::function<void()> TakePending() {
        std::lock_guard<std::mutex> lock(mutex);
        auto command = std::move(pending);
        pending = {};
        return command;
    }
    std::vector<uint32_t> Armed() {
        std::lock_guard<std::mutex> lock(mutex);
        return armed;
    }
    void SetWakeBusy(bool busy) {
        std::lock_guard<std::mutex> lock(mutex);
        wake_busy = busy;
    }
    void AdvanceUs(int64_t delta) { now_us += delta; }
    // A binding invalidation, serialized on the cloud lock as in DeviceCloudConfigService.
    void Invalidate(uint32_t next) {
        std::lock_guard<std::recursive_mutex> cloud_lock(cloud);
        epoch = next;
    }
    // Runs once on the starting task just before the final commit fence takes the cloud lock.
    void BeforeFence(std::function<void()> hook) {
        std::lock_guard<std::mutex> lock(mutex);
        before_fence = std::move(hook);
    }
    bool Announcing(uint32_t seq) {
        const auto& opened = f.transport.opened_announces;
        return f.service.IsAnnouncing() && !opened.empty() && opened.back() == seq;
    }

    Fixture& f;
    Admission admission;
    std::atomic<int64_t> now_us{esp_timer_get_time()};
    std::atomic<bool> music_playing{false};
    std::atomic<uint32_t> epoch{4};
    std::atomic<unsigned> epoch_reads{0};
    std::atomic<unsigned> idle_callbacks{0};
    std::recursive_mutex cloud;
    std::atomic<unsigned> fence_calls{0};
    std::atomic<size_t> fence_allocations{0};
    std::function<void()> before_fence;
    // Runs once inside the fence after the commit, still holding the cloud lock.
    std::function<void()> after_commit;
    std::mutex mutex;
    std::function<void()> pending;
    bool wake_busy = false;
    std::vector<uint32_t> armed;
};

// Cleanup on another thread with a bounded wait: a callback that blocked under the service lock
// would hang here instead of passing.
void EndCurrentInteraction(Fixture& f) {
    auto stopped = std::async(std::launch::async, [&] { f.service.StopInteraction(); });
    RODAK_CHECK(stopped.wait_for(3s) == std::future_status::ready);
}

// Holds the real Assistant service lock from another thread: GetState calls the recorder's
// name() with the lock held, and this hook parks there until Release.
class AssistantLockHolder {
public:
    explicit AssistantLockHolder(Fixture& fixture) : f_(fixture) {
        // Installed before any interaction starts; only the holder thread parks in it.
        f_.recorder.on_name = [this] {
            std::unique_lock<std::mutex> lock(mutex_);
            if (std::this_thread::get_id() != holder_id_) return;
            held_ = true;
            changed_.notify_all();
            changed_.wait_for(lock, 5s, [this] { return released_; });
            held_ = false;
        };
    }
    ~AssistantLockHolder() {
        Release();
        if (thread_.joinable()) thread_.join();
        f_.recorder.on_name = {};
    }
    bool Hold() {
        thread_ = std::thread([this] {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                holder_id_ = std::this_thread::get_id();
            }
            (void)f_.service.GetState();
        });
        std::unique_lock<std::mutex> lock(mutex_);
        return changed_.wait_for(lock, 3s, [this] { return held_; });
    }
    bool held() {
        std::lock_guard<std::mutex> lock(mutex_);
        return held_;
    }
    void Release() {
        std::lock_guard<std::mutex> lock(mutex_);
        released_ = true;
        changed_.notify_all();
    }

private:
    Fixture& f_;
    std::thread thread_;
    std::thread::id holder_id_;
    std::mutex mutex_;
    std::condition_variable changed_;
    bool held_ = false;
    bool released_ = false;
};

bool WaitFor(const std::function<bool()>& predicate, std::chrono::milliseconds bound) {
    const auto deadline = std::chrono::steady_clock::now() + bound;
    while (!predicate()) {
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

// Ordinary rollback after an announce that opened but never committed.
void CheckRolledBack(Fixture& f) {
    RODAK_CHECK_FALSE(f.service.IsAnnouncing());
    RODAK_CHECK_FALSE(f.transport.IsAudioChannelOpen());
    const auto state = f.service.GetState();
    RODAK_CHECK_FALSE(state.focus_active || state.transport_active || state.stopping);
    RODAK_CHECK_EQ(state.phase, rodakos::VoiceAssistantPhase::kIdle);
}
}

RODAK_TEST("announce admission ACKs only after the wake task accepts the record and opens nothing") {
    Fixture f;
    AnnounceHarness h(f);
    RODAK_CHECK_EQ(h.admission.Admit(11, false, 4), "");
    RODAK_CHECK(h.HasPending());
    // Admission returns before any credential, focus or WebSocket work.
    RODAK_CHECK_EQ(f.transport.prepare_calls, 0u);
    RODAK_CHECK(f.transport.opened_announces.empty());
    RODAK_CHECK_EQ(h.epoch_reads.load(), 0u);
    // One wake task command at a time: a second immediate admission gets a busy ACK.
    RODAK_CHECK_EQ(h.admission.Admit(12, false, 4), "busy");
    RODAK_CHECK(h.RunWake());
    RODAK_CHECK(h.Announcing(11));
    RODAK_CHECK_EQ(f.transport.opened_announces.size(), size_t{1});
    RODAK_CHECK_FALSE(h.RunWake());
}

RODAK_TEST("announce admission rejects a busy wake task without keeping the record") {
    Fixture f;
    AnnounceHarness h(f);
    h.SetWakeBusy(true);
    RODAK_CHECK_EQ(h.admission.Admit(21, false, 4), "busy");
    h.SetWakeBusy(false);
    RODAK_CHECK_FALSE(h.HasPending());
    RODAK_CHECK_EQ(h.admission.Admit(22, false, 4), "");
    RODAK_CHECK(h.RunWake());
    RODAK_CHECK(f.transport.opened_announces == std::vector<uint32_t>{22});
}

RODAK_TEST("announce immediate record dropped by a stopping wake task never blocks the recovered task") {
    Fixture f;
    AnnounceHarness h(f);
    RODAK_CHECK_EQ(h.admission.Admit(25, false, 4), "");
    // While the call is still queued the wake task itself refuses another one, as in legacy.
    RODAK_CHECK_EQ(h.admission.Admit(26, false, 4), "busy");
    // The wake task discards its pending command when it stops; the record never runs.
    h.DropPending();
    // Once the task accepts work again the next admission succeeds well inside the 30 s TTL.
    h.AdvanceUs(1000);
    RODAK_CHECK_EQ(h.admission.Admit(27, false, 4), "");
    RODAK_CHECK(h.RunWake());
    RODAK_CHECK(f.transport.opened_announces == std::vector<uint32_t>{27});
}

RODAK_TEST("announce admission keeps the music rule normal busy and urgent admitted") {
    Fixture f;
    AnnounceHarness h(f);
    h.music_playing = true;
    RODAK_CHECK_EQ(h.admission.Admit(31, false, 4), "busy");
    RODAK_CHECK_FALSE(h.HasPending());
    RODAK_CHECK_EQ(h.admission.Admit(32, true, 4), "");
    RODAK_CHECK(h.RunWake());
    RODAK_CHECK(h.Announcing(32));
}

RODAK_TEST("announce start failure after a local ACK only logs and stays idle") {
    Fixture f;
    AnnounceHarness h(f);
    f.transport.prepare_ok = false;
    f.transport.failure = {rodakos::VoiceTransportFailureKind::kNetwork, "test_network", "", true, 0,
        rodakos::CloudDiagnosticCode::kNetworkUnavailable};
    RODAK_CHECK_EQ(h.admission.Admit(41, false, 4), "");
    RODAK_CHECK(h.RunWake());
    RODAK_CHECK_EQ(f.transport.prepare_calls, 1u);
    RODAK_CHECK(f.transport.opened_announces.empty());
    RODAK_CHECK_FALSE(f.service.IsAnnouncing());
    RODAK_CHECK_FALSE(h.HasPending());
    RODAK_CHECK(h.Armed().empty());
}

RODAK_TEST("announce deferral is one latest-wins record and both ACKs are ok") {
    Fixture f;
    AnnounceHarness h(f);
    f.StartInitialized();
    RODAK_CHECK_EQ(h.admission.Admit(51, false, 4), "");
    h.AdvanceUs(1000);
    RODAK_CHECK_EQ(h.admission.Admit(52, false, 4), "");
    RODAK_CHECK_FALSE(h.HasPending());
    EndCurrentInteraction(f);
    RODAK_CHECK_EQ(h.idle_callbacks.load(), 1u);
    RODAK_CHECK(h.Armed() == std::vector<uint32_t>{rodakos::kVoiceAnnounceHandoffDelayMs});
    h.admission.OnTimer();
    RODAK_CHECK(h.RunWake());
    RODAK_CHECK(f.transport.opened_announces == std::vector<uint32_t>{52});
    // A stale timer after the handoff finds nothing to queue.
    h.admission.OnTimer();
    RODAK_CHECK_FALSE(h.HasPending());
}

RODAK_TEST("announce deferred record keeps its first admission clock through handoff and retries") {
    for (const int64_t age_ms : {29999, 30000}) {
        Fixture f;
        AnnounceHarness h(f);
        f.StartInitialized();
        RODAK_CHECK_EQ(h.admission.Admit(61, false, 4), "");
        h.AdvanceUs(5'000'000);
        EndCurrentInteraction(f);
        // The wake task is occupied; each retry carries the same record and admission clock.
        h.SetWakeBusy(true);
        h.admission.OnTimer();
        h.admission.OnTimer();
        RODAK_CHECK_EQ(h.Armed().size(), size_t{3});
        h.SetWakeBusy(false);
        h.AdvanceUs(age_ms * 1000 - 5'000'000);
        h.admission.OnTimer();
        if (age_ms < 30000) {
            RODAK_CHECK(h.RunWake());
            RODAK_CHECK(h.Announcing(61));
        } else {
            RODAK_CHECK_FALSE(h.HasPending());
            RODAK_CHECK(f.transport.opened_announces.empty());
        }
    }
}

RODAK_TEST("announce discards at 30 s before the claim even after the wake task accepted it") {
    for (const int64_t age_ms : {29999, 30000}) {
        Fixture f;
        AnnounceHarness h(f);
        RODAK_CHECK_EQ(h.admission.Admit(71, false, 4), "");
        h.AdvanceUs(age_ms * 1000);
        RODAK_CHECK(h.RunWake());
        RODAK_CHECK_EQ(f.service.IsAnnouncing(), age_ms < 30000);
        RODAK_CHECK_EQ(f.transport.prepare_calls, age_ms < 30000 ? 1u : 0u);
    }
}

RODAK_TEST("announce claim deadline is checked by the real service and not after commit") {
    Fixture f;
    RODAK_CHECK_FALSE(f.service.StartAnnounce(81, esp_timer_get_time() - 1));
    RODAK_CHECK_EQ(f.transport.prepare_calls, 0u);
    RODAK_CHECK_FALSE(f.service.IsAnnouncing());
    // A deadline that passes after commit does not end committed playback.
    RODAK_CHECK(f.service.StartAnnounce(82, esp_timer_get_time() + 20'000));
    std::this_thread::sleep_for(40ms);
    RODAK_CHECK(f.service.IsAnnouncing());
    RODAK_CHECK(f.service.GetState().transport_active);
}

RODAK_TEST("announce bounded retry drops after 40 refusals and ignores a superseded token") {
    Fixture f;
    AnnounceHarness h(f);
    f.StartInitialized();
    RODAK_CHECK_EQ(h.admission.Admit(91, false, 4), "");
    EndCurrentInteraction(f);
    h.SetWakeBusy(true);
    for (int attempt = 1; attempt < rodakos::kVoiceAnnounceMaxQueueAttempts; ++attempt) {
        h.admission.OnTimer();
    }
    // A newer handoff during the old retries restarts the count instead of being dropped.
    rodakos::VoiceAnnounceRecord newer{92, 4, 0, h.now_us.load()};
    newer.admission = 0x7fffffff;
    h.admission.OnAssistantIdle(newer);
    h.admission.OnTimer();
    h.SetWakeBusy(false);
    h.admission.OnTimer();
    RODAK_CHECK(h.RunWake());
    RODAK_CHECK(h.Announcing(92));
    f.service.StopInteraction();

    f.StartInitialized();
    RODAK_CHECK_EQ(h.admission.Admit(93, false, 4), "");
    EndCurrentInteraction(f);
    h.SetWakeBusy(true);
    for (int attempt = 0; attempt < rodakos::kVoiceAnnounceMaxQueueAttempts; ++attempt) {
        h.admission.OnTimer();
    }
    h.SetWakeBusy(false);
    h.admission.OnTimer();
    RODAK_CHECK_FALSE(h.HasPending());
    RODAK_CHECK(f.transport.opened_announces == std::vector<uint32_t>{92});
}

RODAK_TEST("announce later immediate admission supersedes an earlier handoff waiting for its timer") {
    Fixture f;
    AnnounceHarness h(f);
    f.StartInitialized();
    RODAK_CHECK_EQ(h.admission.Admit(101, false, 4), "");
    EndCurrentInteraction(f);
    RODAK_CHECK_EQ(h.admission.Admit(102, false, 4), "");
    RODAK_CHECK(h.RunWake());
    RODAK_CHECK(h.Announcing(102));
    f.service.StopInteraction();
    h.admission.OnTimer();
    RODAK_CHECK_FALSE(h.HasPending());
    RODAK_CHECK(f.transport.opened_announces == std::vector<uint32_t>{102});
}

RODAK_TEST("announce binding fence holds at dequeue prepare and open but not across a reconnect") {
    {
        Fixture f;
        AnnounceHarness h(f);
        RODAK_CHECK_EQ(h.admission.Admit(111, false, 4), "");
        h.epoch = 5;
        RODAK_CHECK(h.RunWake());
        RODAK_CHECK_EQ(f.transport.prepare_calls, 0u);
        RODAK_CHECK_FALSE(f.service.IsAnnouncing());
    }
    {
        Fixture f;
        AnnounceHarness h(f);
        RODAK_CHECK_EQ(h.admission.Admit(112, false, 4), "");
        f.transport.on_prepare = [&] { h.epoch = 5; };
        RODAK_CHECK(h.RunWake());
        f.transport.on_prepare = {};
        RODAK_CHECK_EQ(f.transport.prepare_calls, 1u);
        RODAK_CHECK(f.transport.opened_announces.empty());
        RODAK_CHECK_FALSE(f.service.IsAnnouncing());
    }
    {
        Fixture f;
        AnnounceHarness h(f);
        RODAK_CHECK_EQ(h.admission.Admit(113, false, 4), "");
        f.transport.on_open = [&] { h.epoch = 6; };
        RODAK_CHECK(h.RunWake());
        f.transport.on_open = {};
        RODAK_CHECK_FALSE(f.service.IsAnnouncing());
        RODAK_CHECK_FALSE(f.service.GetState().transport_active);
    }
    {
        // Same binding: the record runs after the deferred handoff.
        Fixture f;
        AnnounceHarness h(f);
        f.StartInitialized();
        RODAK_CHECK_EQ(h.admission.Admit(114, false, 4), "");
        EndCurrentInteraction(f);
        h.admission.OnTimer();
        RODAK_CHECK(h.RunWake());
        RODAK_CHECK(h.Announcing(114));
    }
}

RODAK_TEST("announce idle handoff runs outside the service lock and does only bookkeeping") {
    Fixture f;
    AnnounceHarness h(f);
    f.StartInitialized();
    RODAK_CHECK_EQ(h.admission.Admit(121, false, 4), "");
    std::atomic<bool> stop{false};
    // Concurrent admissions and phase reads during cleanup finish within a bounded wait.
    auto admitter = std::async(std::launch::async, [&] {
        unsigned admitted = 0;
        while (!stop) {
            if (h.admission.Admit(122, true, 4).empty()) ++admitted;
            (void)f.service.GetPhaseSnapshot();
            std::this_thread::sleep_for(1ms);
        }
        return admitted;
    });
    std::this_thread::sleep_for(5ms);
    EndCurrentInteraction(f);
    stop = true;
    RODAK_CHECK(admitter.wait_for(3s) == std::future_status::ready);
    RODAK_CHECK(admitter.get() > 0u);
    RODAK_CHECK_EQ(h.epoch_reads.load(), 0u);
    RODAK_CHECK_EQ(f.transport.prepare_calls, 1u);
    // Exactly one admitted record runs; nothing ran inside the callback.
    h.admission.OnTimer();
    h.RunWake();
    RODAK_CHECK_EQ(f.transport.opened_announces.size(), size_t{1});
    RODAK_CHECK_FALSE(h.HasPending());
}

RODAK_TEST("announce deferred callback sees the service lock released and may reenter it") {
    Fixture f;
    AnnounceHarness h(f);
    f.StartInitialized();
    RODAK_CHECK_EQ(h.admission.Admit(131, false, 4), "");
    // A callback that took the service lock would self-deadlock here, since the host mutex is
    // not recursive; the bounded wait turns that into a failure.
    std::atomic<int> phase_seen{-1};
    f.service.SetDeferredAnnounceCallback([&](const rodakos::VoiceAnnounceRecord& record) {
        phase_seen = static_cast<int>(f.service.GetPhaseSnapshot());
        RODAK_CHECK_FALSE(f.service.GetState().stopping);
        h.admission.OnAssistantIdle(record);
    });
    EndCurrentInteraction(f);
    RODAK_CHECK_EQ(phase_seen.load(), static_cast<int>(rodakos::VoiceAssistantPhase::kIdle));
    h.admission.OnTimer();
    RODAK_CHECK(h.RunWake());
    RODAK_CHECK(h.Announcing(131));
}

RODAK_TEST("announce deferred handoff allocates no slot and no callable state") {
    Fixture f;
    AnnounceHarness h(f);
    rodakos::VoiceAnnounceRecord record{141, 4, 1, h.now_us.load()};
    {
        // The firmware timer hook allocates nothing; keep the harness's record of it from doing so.
        std::lock_guard<std::mutex> lock(h.mutex);
        h.armed.reserve(16);
    }
    rodakos_test::BeginAllocationProbe();
    h.admission.OnAssistantIdle(record);
    const auto handoff = rodakos_test::EndAllocationProbe();
    RODAK_CHECK_EQ(handoff.count, 0u);
    // The queued call captures only the ticket; the harness queue's own copy is the only
    // allocation the firmware path does not have.
    h.admission.OnTimer();
    RODAK_CHECK(h.HasPending());
}

RODAK_TEST("announce expiring between prepare and open never opens and rolls back") {
    Fixture f;
    AnnounceHarness h(f);
    // The real clock drives the service's claim checks: admit just inside the window.
    h.now_us = esp_timer_get_time() - rodakos::kVoiceAnnounceLocalTtlUs + 30'000;
    RODAK_CHECK_EQ(h.admission.Admit(151, false, 4), "");
    // The real transport reports a failed guard as a cancellation.
    f.transport.failure = {rodakos::VoiceTransportFailureKind::kCancelled, "prepare_cancelled", "",
        false, 0, rodakos::CloudDiagnosticCode::kCancelled};
    f.transport.on_prepare = [] { std::this_thread::sleep_for(60ms); };
    RODAK_CHECK(h.RunWake());
    f.transport.on_prepare = {};
    RODAK_CHECK_EQ(f.transport.prepare_calls, 1u);
    RODAK_CHECK(f.transport.opened_announces.empty());
    RODAK_CHECK_FALSE(f.transport.IsAudioChannelOpen());
    const auto state = f.service.GetState();
    RODAK_CHECK_FALSE(state.focus_active || state.transport_active || state.stopping);
    RODAK_CHECK_EQ(state.phase, rodakos::VoiceAssistantPhase::kIdle);
    // Ordinary rollback leaves the service ready for the next interaction.
    RODAK_CHECK(f.Start());
}

RODAK_TEST("announce crossing the deadline after the open guard does not commit stale work") {
    Fixture f;
    AnnounceHarness h(f);
    h.now_us = esp_timer_get_time() - rodakos::kVoiceAnnounceLocalTtlUs + 30'000;
    RODAK_CHECK_EQ(h.admission.Admit(161, false, 4), "");
    f.transport.after_open = [] { std::this_thread::sleep_for(60ms); };
    RODAK_CHECK(h.RunWake());
    f.transport.after_open = {};
    RODAK_CHECK(f.transport.opened_announces == std::vector<uint32_t>{161});
    RODAK_CHECK_FALSE(f.service.IsAnnouncing());
    const auto state = f.service.GetState();
    RODAK_CHECK_FALSE(state.focus_active || state.transport_active || state.stopping);
    RODAK_CHECK_FALSE(f.transport.IsAudioChannelOpen());
}

RODAK_TEST("announce binding change after the open guard is rejected at the final local claim") {
    Fixture f;
    AnnounceHarness h(f);
    RODAK_CHECK_EQ(h.admission.Admit(171, false, 4), "");
    f.transport.after_open = [&] { h.epoch = 9; };
    RODAK_CHECK(h.RunWake());
    f.transport.after_open = {};
    RODAK_CHECK(f.transport.opened_announces == std::vector<uint32_t>{171});
    RODAK_CHECK_FALSE(f.service.IsAnnouncing());
    RODAK_CHECK_FALSE(f.service.GetState().transport_active);
    RODAK_CHECK_FALSE(f.transport.IsAudioChannelOpen());
}

RODAK_TEST("announce zero binding stamp never claims a session") {
    Fixture f;
    AnnounceHarness h(f);
    h.epoch = 0;
    RODAK_CHECK_EQ(h.admission.Admit(181, false, 0), "");
    RODAK_CHECK(h.RunWake());
    RODAK_CHECK_EQ(f.transport.prepare_calls, 0u);
    RODAK_CHECK_FALSE(f.service.IsAnnouncing());
}

RODAK_TEST("announce stale wake call cannot consume a replacement immediate record") {
    Fixture f;
    AnnounceHarness h(f);
    RODAK_CHECK_EQ(h.admission.Admit(191, false, 4), "");
    // The wake task dequeued call A but has not run it, then stopped and recovered.
    auto stale = h.TakePending();
    RODAK_CHECK(static_cast<bool>(stale));
    RODAK_CHECK_EQ(h.admission.Admit(192, false, 4), "");
    // A runs late: it owns only its own record, which the newer admission superseded, so it
    // starts nothing and leaves 192 to the call that owns it.
    stale();
    RODAK_CHECK(f.transport.opened_announces.empty());
    RODAK_CHECK_FALSE(f.service.IsAnnouncing());
    RODAK_CHECK(h.RunWake());
    RODAK_CHECK(h.Announcing(192));
    RODAK_CHECK(f.transport.opened_announces == std::vector<uint32_t>{192});
}

RODAK_TEST("announce stale deferred call cannot consume a newer busy-slot replacement") {
    Fixture f;
    AnnounceHarness h(f);
    f.StartInitialized();
    RODAK_CHECK_EQ(h.admission.Admit(201, false, 4), "");
    EndCurrentInteraction(f);
    h.admission.OnTimer();
    auto stale = h.TakePending();
    RODAK_CHECK(static_cast<bool>(stale));
    // A later busy period replaces the single slot before the stale call runs.
    f.StartInitialized();
    h.AdvanceUs(1000);
    RODAK_CHECK_EQ(h.admission.Admit(202, false, 4), "");
    EndCurrentInteraction(f);
    stale();
    RODAK_CHECK(f.transport.opened_announces.empty());
    h.admission.OnTimer();
    RODAK_CHECK(h.RunWake());
    RODAK_CHECK(h.Announcing(202));
}

RODAK_TEST("announce out-of-order cleanup handoffs keep the newest record") {
    Fixture f;
    AnnounceHarness h(f);
    rodakos::VoiceAnnounceRecord older{211, 4, 10, h.now_us.load()};
    rodakos::VoiceAnnounceRecord newer{212, 4, 11, h.now_us.load()};
    h.admission.OnAssistantIdle(newer);
    h.admission.OnAssistantIdle(older);
    RODAK_CHECK_EQ(h.Armed().size(), size_t{1});
    h.admission.OnTimer();
    RODAK_CHECK(h.RunWake());
    RODAK_CHECK(h.Announcing(212));
}

RODAK_TEST("announce concurrent admissions handoffs and wake calls keep one owner per record") {
    Fixture f;
    AnnounceHarness h(f);
    std::atomic<bool> stop{false};
    std::atomic<unsigned> runs{0};
    // Wake task stand-in: runs queued calls and sometimes drops them as a stopping task would.
    auto wake = std::async(std::launch::async, [&] {
        unsigned turn = 0;
        while (!stop) {
            if (++turn % 5 == 0) h.DropPending();
            else if (h.RunWake()) ++runs;
            f.service.StopInteraction();
            std::this_thread::sleep_for(200us);
        }
    });
    auto handoffs = std::async(std::launch::async, [&] {
        uint32_t seq = 10'000;
        while (!stop) {
            ++seq;
            h.admission.OnAssistantIdle({seq, 4, seq, h.now_us.load()});
            h.admission.OnTimer();
            std::this_thread::sleep_for(150us);
        }
    });
    unsigned ok = 0;
    for (uint32_t seq = 400; seq < 600; ++seq) {
        if (h.admission.Admit(seq, true, 4).empty()) ++ok;
        std::this_thread::sleep_for(100us);
    }
    stop = true;
    RODAK_CHECK(wake.wait_for(5s) == std::future_status::ready);
    RODAK_CHECK(handoffs.wait_for(5s) == std::future_status::ready);
    f.service.StopInteraction();
    RODAK_CHECK(ok > 0u);
    RODAK_CHECK(runs.load() > 0u);
    // Every opened session belongs to a distinct record; nothing ran twice.
    auto opened = f.transport.opened_announces;
    std::sort(opened.begin(), opened.end());
    RODAK_CHECK(std::adjacent_find(opened.begin(), opened.end()) == opened.end());
}

RODAK_TEST("announce commit fence retries Assistant lock contention without holding the cloud lock") {
    Fixture f;
    AnnounceHarness h(f);
    AssistantLockHolder holder(f);
    RODAK_CHECK_EQ(h.admission.Admit(301, false, 4), "");
    h.BeforeFence([&] { RODAK_CHECK(holder.Hold()); });
    auto run = std::async(std::launch::async, [&] { return h.RunWake(); });
    // The starting task keeps retrying the fence while the Assistant lock is held elsewhere.
    RODAK_CHECK(WaitFor([&] { return h.fence_calls.load() >= 3; }, 2000ms));
    // Between attempts it holds neither lock: a binding writer can take the cloud lock.
    bool cloud_free = false;
    for (int i = 0; i < 200 && !cloud_free; ++i) {
        if (h.cloud.try_lock()) {
            cloud_free = true;
            h.cloud.unlock();
        } else {
            std::this_thread::sleep_for(1ms);
        }
    }
    RODAK_CHECK(cloud_free);
    // Transient contention is neither a failure nor a commit.
    RODAK_CHECK(run.wait_for(0ms) != std::future_status::ready);
    RODAK_CHECK(holder.held());
    holder.Release();
    RODAK_CHECK(run.wait_for(3s) == std::future_status::ready);
    RODAK_CHECK(run.get());
    const auto state = f.service.GetState();
    RODAK_CHECK(state.transport_active);
    RODAK_CHECK_EQ(state.phase, rodakos::VoiceAssistantPhase::kSpeaking);
    RODAK_CHECK(h.Announcing(301));
    RODAK_CHECK_EQ(h.fence_allocations.load(), size_t{0});
}

RODAK_TEST("announce binding change while the Assistant lock is held never commits and rolls back") {
    Fixture f;
    AnnounceHarness h(f);
    AssistantLockHolder holder(f);
    RODAK_CHECK_EQ(h.admission.Admit(311, false, 4), "");
    h.BeforeFence([&] { RODAK_CHECK(holder.Hold()); });
    auto run = std::async(std::launch::async, [&] { return h.RunWake(); });
    RODAK_CHECK(WaitFor([&] { return h.fence_calls.load() >= 2; }, 2000ms));
    // The invalidation serializes on the cloud lock between two fence attempts.
    h.Invalidate(12);
    holder.Release();
    RODAK_CHECK(run.wait_for(3s) == std::future_status::ready);
    RODAK_CHECK(f.transport.opened_announces == std::vector<uint32_t>{311});
    CheckRolledBack(f);
    // Ordinary cleanup leaves the service ready for the next interaction.
    RODAK_CHECK(f.Start());
}

RODAK_TEST("announce deadline crossed while the Assistant lock is held never commits") {
    Fixture f;
    AnnounceHarness h(f);
    AssistantLockHolder holder(f);
    // The real clock drives the claim deadline: admit 80 ms before the window closes.
    h.now_us = esp_timer_get_time() - rodakos::kVoiceAnnounceLocalTtlUs + 80'000;
    RODAK_CHECK_EQ(h.admission.Admit(321, false, 4), "");
    const int64_t deadline = h.now_us.load() + rodakos::kVoiceAnnounceLocalTtlUs;
    h.BeforeFence([&] { RODAK_CHECK(holder.Hold()); });
    auto run = std::async(std::launch::async, [&] { return h.RunWake(); });
    RODAK_CHECK(WaitFor([&] { return esp_timer_get_time() > deadline + 20'000; }, 2000ms));
    holder.Release();
    RODAK_CHECK(run.wait_for(3s) == std::future_status::ready);
    RODAK_CHECK(f.transport.opened_announces == std::vector<uint32_t>{321});
    CheckRolledBack(f);
}

RODAK_TEST("announce deadline crossed while waiting for the cloud lock is sampled under both locks") {
    Fixture f;
    AnnounceHarness h(f);
    h.now_us = esp_timer_get_time() - rodakos::kVoiceAnnounceLocalTtlUs + 80'000;
    RODAK_CHECK_EQ(h.admission.Admit(331, false, 4), "");
    const int64_t deadline = h.now_us.load() + rodakos::kVoiceAnnounceLocalTtlUs;
    // Another cloud writer holds the binding lock across the deadline; the fence's first and
    // only attempt finds the Assistant lock free but must still see the expired clock.
    std::promise<void> locked;
    std::promise<void> release;
    auto writer = std::async(std::launch::async, [&] {
        std::lock_guard<std::recursive_mutex> cloud_lock(h.cloud);
        locked.set_value();
        release.get_future().wait();
    });
    locked.get_future().wait();
    auto run = std::async(std::launch::async, [&] { return h.RunWake(); });
    RODAK_CHECK(WaitFor([&] { return esp_timer_get_time() > deadline + 20'000; }, 2000ms));
    RODAK_CHECK_EQ(h.fence_calls.load(), 0u);
    release.set_value();
    RODAK_CHECK(writer.wait_for(3s) == std::future_status::ready);
    RODAK_CHECK(run.wait_for(3s) == std::future_status::ready);
    RODAK_CHECK_EQ(h.fence_calls.load(), 1u);
    RODAK_CHECK(f.transport.opened_announces == std::vector<uint32_t>{331});
    CheckRolledBack(f);
}

RODAK_TEST("announce committed in the fence is not expired or stopped by later time or rebinds") {
    Fixture f;
    AnnounceHarness h(f);
    h.now_us = esp_timer_get_time() - rodakos::kVoiceAnnounceLocalTtlUs + 200'000;
    RODAK_CHECK_EQ(h.admission.Admit(341, false, 4), "");
    const int64_t deadline = h.now_us.load() + rodakos::kVoiceAnnounceLocalTtlUs;
    // A binding invalidation waiting on the cloud lock lands only after Speaking is published.
    std::future<rodakos::VoiceAssistantState> seen_by_invalidation;
    {
        std::lock_guard<std::mutex> lock(h.mutex);
        h.after_commit = [&] {
            seen_by_invalidation = std::async(std::launch::async, [&] {
                h.Invalidate(13);
                return f.service.GetState();
            });
        };
    }
    // after_commit also fires on a contended try-lock. Keep the two audio workers
    // off the Assistant lock until this single-attempt commit has published Speaking.
    retirement_host::SetAutoStart(false);
    auto wake = std::async(std::launch::async, [&] { return h.RunWake(); });
    const auto committed = wake.wait_for(1s);
    // A failed start joins its workers, so release them even on timeout.
    retirement_host::SetAutoStart(true);
    retirement_host::RunTasks();
    RODAK_CHECK(committed == std::future_status::ready);
    RODAK_CHECK(wake.get());
    RODAK_CHECK(seen_by_invalidation.wait_for(3s) == std::future_status::ready);
    const auto at_invalidation = seen_by_invalidation.get();
    RODAK_CHECK(at_invalidation.transport_active);
    RODAK_CHECK_EQ(at_invalidation.phase, rodakos::VoiceAssistantPhase::kSpeaking);
    RODAK_CHECK(WaitFor([&] { return esp_timer_get_time() > deadline + 20'000; }, 2000ms));
    const auto later = f.service.GetState();
    RODAK_CHECK(later.transport_active);
    RODAK_CHECK_EQ(later.phase, rodakos::VoiceAssistantPhase::kSpeaking);
    RODAK_CHECK(f.transport.IsAudioChannelOpen());
    RODAK_CHECK(h.Announcing(341));
    RODAK_CHECK_EQ(h.fence_calls.load(), 1u);
    RODAK_CHECK_EQ(h.fence_allocations.load(), size_t{0});
}
#endif

#ifndef RODAK_ASSISTANT_LEGACY_BASELINE
// Pure value collaborators the service keeps under its one mutex_.
namespace {
using rodakos::VoiceAssistantPhase;
using rodakos::VoiceInboundEventQueue;
using rodakos::VoiceStatusLightSnapshot;
using rodakos::VoiceStatusLightTracker;

VoiceInboundEvent Sized(VoiceInboundEventType type, size_t bytes, uint32_t tag = 0) {
    VoiceInboundEvent event;
    event.type = type;
    event.audio_sequence = tag;
    event.payload.assign(bytes, 'x');
    return event;
}

size_t SumBytes(const VoiceInboundEventQueue& queue) {
    size_t total = 0;
    queue.Any([&](const VoiceInboundEvent& event) {
        total += VoiceInboundEventQueue::EventBytes(event);
        return false;
    });
    return total;
}

std::vector<uint32_t> Tags(const VoiceInboundEventQueue& queue) {
    std::vector<uint32_t> tags;
    queue.Any([&](const VoiceInboundEvent& event) {
        tags.push_back(event.audio_sequence);
        return false;
    });
    return tags;
}

// The service owns one queue in place; a moved-from deque would keep the old byte ledger.
static_assert(std::is_default_constructible_v<VoiceInboundEventQueue>);
static_assert(!std::is_copy_constructible_v<VoiceInboundEventQueue>);
static_assert(!std::is_copy_assignable_v<VoiceInboundEventQueue>);
static_assert(!std::is_move_constructible_v<VoiceInboundEventQueue>);
static_assert(!std::is_move_assignable_v<VoiceInboundEventQueue>);
}  // namespace

RODAK_TEST("Only buffered audio with headroom and no terminal event can defer decoding") {
    VoiceInboundEventQueue queue;
    RODAK_CHECK_FALSE(queue.CanDeferAudio());
    RODAK_CHECK(queue.Admit(Sized(VoiceInboundEventType::kSpeakingStarted, 0)));
    RODAK_CHECK(queue.Admit(Sized(VoiceInboundEventType::kAudio, 32)));
    RODAK_CHECK_FALSE(queue.CanDeferAudio());
    VoiceInboundEvent event;
    RODAK_CHECK(queue.Pop(event));
    RODAK_CHECK(queue.CanDeferAudio());
    RODAK_CHECK(queue.Admit(Sized(VoiceInboundEventType::kError, 0)));
    RODAK_CHECK_FALSE(queue.CanDeferAudio());
    queue.Clear();
    RODAK_CHECK(queue.Admit(Sized(VoiceInboundEventType::kAudio, VoiceInboundEventQueue::kMaxBytes)));
    RODAK_CHECK_FALSE(queue.CanDeferAudio());
    queue.Clear();
    for (size_t i = 0; i < VoiceInboundEventQueue::kMaxEvents; ++i) {
        RODAK_CHECK(queue.Admit(Sized(VoiceInboundEventType::kAudio, 1)));
    }
    RODAK_CHECK_FALSE(queue.CanDeferAudio());
}

RODAK_TEST("inbound queue counts every payload field in its byte ledger") {
    VoiceInboundEvent event;
    event.type = VoiceInboundEventType::kError;
    event.audio.payload.assign(3, 1);
    event.payload = "abcd";
    event.failure.code = "e1";
    event.failure.message = "boom!";
    RODAK_CHECK_EQ(VoiceInboundEventQueue::EventBytes(event), size_t{14});
    VoiceInboundEventQueue queue;
    RODAK_CHECK(queue.Admit(std::move(event)));
    RODAK_CHECK_EQ(queue.bytes(), size_t{14});
    VoiceInboundEvent popped;
    RODAK_CHECK(queue.Pop(popped));
    RODAK_CHECK_EQ(queue.bytes(), size_t{0});
    RODAK_CHECK(queue.empty());
    RODAK_CHECK_FALSE(queue.Pop(popped));
}

RODAK_TEST("inbound queue event limit evicts the oldest droppable event first") {
    VoiceInboundEventQueue queue;
    RODAK_CHECK(queue.Admit(Sized(VoiceInboundEventType::kSpeakingStarted, 1, 1000)));
    for (uint32_t i = 1; i < VoiceInboundEventQueue::kMaxEvents; ++i) {
        RODAK_CHECK(queue.Admit(Sized(VoiceInboundEventType::kAudio, 1, i)));
    }
    RODAK_CHECK_EQ(queue.size(), VoiceInboundEventQueue::kMaxEvents);
    RODAK_CHECK(queue.Admit(Sized(VoiceInboundEventType::kCaption, 1, 2000)));
    RODAK_CHECK_EQ(queue.size(), VoiceInboundEventQueue::kMaxEvents);
    const auto tags = Tags(queue);
    RODAK_CHECK_EQ(tags.front(), 1000u);
    RODAK_CHECK_EQ(tags[1], 2u);
    RODAK_CHECK_EQ(tags.back(), 2000u);
    RODAK_CHECK_EQ(queue.bytes(), SumBytes(queue));
}

RODAK_TEST("inbound queue full of control events drops new audio and evicts oldest for control") {
    VoiceInboundEventQueue queue;
    for (uint32_t i = 0; i < VoiceInboundEventQueue::kMaxEvents; ++i) {
        RODAK_CHECK(queue.Admit(Sized(VoiceInboundEventType::kCaption, 2, i)));
    }
    RODAK_CHECK_FALSE(queue.Admit(Sized(VoiceInboundEventType::kAudio, 1, 500)));
    RODAK_CHECK_FALSE(queue.Admit(Sized(VoiceInboundEventType::kMcp, 1, 501)));
    RODAK_CHECK_EQ(queue.size(), VoiceInboundEventQueue::kMaxEvents);
    RODAK_CHECK_EQ(Tags(queue).front(), 0u);
    RODAK_CHECK(queue.Admit(Sized(VoiceInboundEventType::kSessionFinished, 2, 600)));
    const auto tags = Tags(queue);
    RODAK_CHECK_EQ(tags.size(), VoiceInboundEventQueue::kMaxEvents);
    RODAK_CHECK_EQ(tags.front(), 1u);
    RODAK_CHECK_EQ(tags.back(), 600u);
    RODAK_CHECK(queue.HasTerminal());
    RODAK_CHECK_EQ(queue.bytes(), SumBytes(queue));
}

RODAK_TEST("inbound queue byte limit is inclusive and oversized audio never enters") {
    constexpr size_t kMax = VoiceInboundEventQueue::kMaxBytes;
    VoiceInboundEventQueue queue;
    RODAK_CHECK_FALSE(queue.Admit(Sized(VoiceInboundEventType::kAudio, kMax + 1)));
    RODAK_CHECK(queue.empty());
    RODAK_CHECK(queue.Admit(Sized(VoiceInboundEventType::kAudio, kMax - 10, 1)));
    RODAK_CHECK(queue.Admit(Sized(VoiceInboundEventType::kCaption, 10, 2)));
    RODAK_CHECK_EQ(queue.bytes(), kMax);
    RODAK_CHECK_EQ(queue.size(), size_t{2});
    // One byte over the budget evicts the droppable audio, not the caption.
    RODAK_CHECK(queue.Admit(Sized(VoiceInboundEventType::kCaption, 1, 3)));
    RODAK_CHECK_EQ(Tags(queue), (std::vector<uint32_t>{2, 3}));
    RODAK_CHECK_EQ(queue.bytes(), size_t{11});
    // An oversized control event is still delivered after evicting everything older.
    RODAK_CHECK(queue.Admit(Sized(VoiceInboundEventType::kError, kMax + 1, 4)));
    RODAK_CHECK_EQ(Tags(queue), (std::vector<uint32_t>{4}));
    RODAK_CHECK_EQ(queue.bytes(), kMax + 1);
    RODAK_CHECK_EQ(queue.bytes(), SumBytes(queue));
}

RODAK_TEST("inbound queue allocation failure leaves ledger equal to contents") {
    VoiceInboundEventQueue queue;
    // std::deque allocates a new block once its current one fills; probe every insertion.
    size_t failures = 0;
    for (uint32_t i = 0; i < VoiceInboundEventQueue::kMaxEvents - 1; ++i) {
        VoiceInboundEvent event = Sized(VoiceInboundEventType::kCaption, 3, i);
        const size_t before_size = queue.size();
        const size_t before_bytes = queue.bytes();
        bool threw = false;
        rodakos_test::ArmAllocationFailure();
        try {
            queue.Admit(std::move(event));
        } catch (const std::bad_alloc&) {
            threw = true;
        }
        const bool thrown = rodakos_test::DisarmAllocationFailure();
        RODAK_CHECK_EQ(threw, thrown);
        if (threw) {
            ++failures;
            RODAK_CHECK_EQ(queue.size(), before_size);
            RODAK_CHECK_EQ(queue.bytes(), before_bytes);
            RODAK_CHECK(queue.Admit(Sized(VoiceInboundEventType::kCaption, 3, i)));
        }
        RODAK_CHECK_EQ(queue.bytes(), SumBytes(queue));
    }
    RODAK_CHECK(failures > 0u);
    RODAK_CHECK_EQ(queue.size(), VoiceInboundEventQueue::kMaxEvents - 1);
    queue.Clear();
    RODAK_CHECK(queue.empty());
    RODAK_CHECK_EQ(queue.bytes(), size_t{0});
    RODAK_CHECK_FALSE(queue.HasTerminal());
}

RODAK_TEST("status light tracker expires speech and playback marks at their hold boundary") {
    VoiceStatusLightTracker tracker;
    VoiceStatusLightSnapshot snapshot;
    tracker.Fill(snapshot, VoiceAssistantPhase::kListening, 1'000'000);
    RODAK_CHECK_FALSE(snapshot.user_speech);
    RODAK_CHECK_EQ(snapshot.playback_level, uint8_t{0});

    constexpr int64_t kAt = 5'000'000;
    tracker.OnUserSpeech(kAt);
    tracker.OnPlaybackFrame(200, kAt);
    snapshot = {};
    tracker.Fill(snapshot, VoiceAssistantPhase::kListening,
                 kAt + VoiceStatusLightTracker::kSpeechHoldUs - 1);
    RODAK_CHECK(snapshot.user_speech);
    RODAK_CHECK_EQ(snapshot.playback_level, uint8_t{0});
    snapshot = {};
    tracker.Fill(snapshot, VoiceAssistantPhase::kListening,
                 kAt + VoiceStatusLightTracker::kSpeechHoldUs);
    RODAK_CHECK_FALSE(snapshot.user_speech);

    snapshot = {};
    tracker.Fill(snapshot, VoiceAssistantPhase::kSpeaking,
                 kAt + VoiceStatusLightTracker::kPlaybackHoldUs - 1);
    RODAK_CHECK_EQ(snapshot.playback_level, uint8_t{200});
    RODAK_CHECK_FALSE(snapshot.user_speech);
    snapshot = {};
    tracker.Fill(snapshot, VoiceAssistantPhase::kSpeaking,
                 kAt + VoiceStatusLightTracker::kPlaybackHoldUs);
    RODAK_CHECK_EQ(snapshot.playback_level, uint8_t{0});
}

RODAK_TEST("status light tracker treats a zero timestamp as no mark and counts monotonically") {
    VoiceStatusLightTracker tracker;
    tracker.OnUserSpeech(0);
    tracker.OnPlaybackFrame(90, 0);
    VoiceStatusLightSnapshot snapshot;
    tracker.Fill(snapshot, VoiceAssistantPhase::kListening, 1);
    RODAK_CHECK_FALSE(snapshot.user_speech);
    tracker.Fill(snapshot, VoiceAssistantPhase::kSpeaking, 1);
    RODAK_CHECK_EQ(snapshot.playback_level, uint8_t{0});

    tracker.OnInteractionStarted();
    tracker.OnInteractionStarted();
    tracker.OnBargeIn();
    snapshot = {};
    snapshot.phase = VoiceAssistantPhase::kError;
    snapshot.follow_up_remaining_ms = 77;
    tracker.Fill(snapshot, VoiceAssistantPhase::kIdle, 10);
    RODAK_CHECK_EQ(snapshot.interaction_starts, 2u);
    RODAK_CHECK_EQ(snapshot.barge_ins, 1u);
    // Fields the service owns are left as the caller set them.
    RODAK_CHECK_EQ(snapshot.phase, VoiceAssistantPhase::kError);
    RODAK_CHECK_EQ(snapshot.follow_up_remaining_ms, int64_t{77});

    rodakos_test::BeginAllocationProbe();
    tracker.OnUserSpeech(20);
    tracker.OnPlaybackFrame(1, 20);
    tracker.Fill(snapshot, VoiceAssistantPhase::kSpeaking, 21);
    RODAK_CHECK_EQ(rodakos_test::EndAllocationProbe().count, size_t{0});
}

RODAK_TEST("status light tracker clears playback level in a reused snapshot") {
    constexpr int64_t kAt = 7'000'000;
    constexpr int64_t kHold = VoiceStatusLightTracker::kPlaybackHoldUs;
    VoiceStatusLightTracker tracker;
    tracker.OnInteractionStarted();
    tracker.OnBargeIn();
    tracker.OnPlaybackFrame(70, kAt);
    VoiceStatusLightSnapshot snapshot;
    snapshot.phase = VoiceAssistantPhase::kSpeaking;
    snapshot.reconnecting = true;
    snapshot.awaiting_reply = true;
    snapshot.follow_up_remaining_ms = 33;
    const auto owned_by_caller_unchanged = [&]() {
        return snapshot.phase == VoiceAssistantPhase::kSpeaking && snapshot.reconnecting &&
               snapshot.awaiting_reply && snapshot.follow_up_remaining_ms == 33 &&
               !snapshot.user_speech && snapshot.interaction_starts == 1u &&
               snapshot.barge_ins == 1u;
    };

    tracker.Fill(snapshot, VoiceAssistantPhase::kSpeaking, kAt + kHold - 1);
    RODAK_CHECK_EQ(snapshot.playback_level, uint8_t{70});
    tracker.Fill(snapshot, VoiceAssistantPhase::kSpeaking, kAt + kHold);
    RODAK_CHECK_EQ(snapshot.playback_level, uint8_t{0});
    RODAK_CHECK(owned_by_caller_unchanged());

    // Inside the hold, but the reply has just stopped speaking.
    tracker.Fill(snapshot, VoiceAssistantPhase::kSpeaking, kAt + 1);
    RODAK_CHECK_EQ(snapshot.playback_level, uint8_t{70});
    tracker.Fill(snapshot, VoiceAssistantPhase::kListening, kAt + 1);
    RODAK_CHECK_EQ(snapshot.playback_level, uint8_t{0});
    RODAK_CHECK(owned_by_caller_unchanged());
}

RODAK_TEST("inbound handler allocation failure releases the assistant lock for Stop") {
    Fixture f;
    f.StartInitialized();
    // The I/O task parks idle at its delay, so the queue holds what the handler admits.
    RODAK_CHECK(rodakos_test::PauseWorkers());
    const auto handler = f.transport.Handler();
    RODAK_CHECK(static_cast<bool>(handler));
    const uint32_t generation = f.transport.connection_generation();
    const auto progress = [&](uint32_t scope) {
        VoiceInboundEvent event;
        event.type = VoiceInboundEventType::kTurnProgress;
        event.transport_generation = scope;
        event.turn_stage = rodakos::VoiceTurnStage::kThinking;
        event.payload.assign(5, 'p');
        return event;
    };

    // The guard holds only the handle: a stale event takes and gives the lock allocation-free.
    VoiceInboundEvent stale = progress(generation + 100);
    rodakos_test::BeginAllocationProbe();
    handler(std::move(stale));
    RODAK_CHECK_EQ(rodakos_test::EndAllocationProbe().count, size_t{0});

    // std::deque grows a block every few events; arm each delivery until one block fails.
    bool threw = false;
    size_t admitted = 0;
    for (size_t i = 0; i < 16 && !threw; ++i) {
        VoiceInboundEvent event = progress(generation);
        rodakos_test::ArmAllocationFailure();
        try {
            handler(std::move(event));
        } catch (const std::bad_alloc&) {
            threw = true;
        }
        const bool fired = rodakos_test::DisarmAllocationFailure();
        RODAK_CHECK_EQ(threw, fired);
        if (!threw) ++admitted;
    }
    RODAK_CHECK(threw);

    bool other_thread_took_lock = false;
    std::thread other([&] {
        other_thread_took_lock = rodakos_test::TryTakeAssistantLock(f.service);
    });
    other.join();
    // A leaked lock is still owned here; give it back so the failure reports instead of hanging.
    if (!other_thread_took_lock) rodakos_test::ReleaseLeakedAssistantLock(f.service);
    RODAK_CHECK(other_thread_took_lock);

    const auto ledger = rodakos_test::ReadInboundLedger(f.service);
    RODAK_CHECK_EQ(ledger.events, admitted);
    RODAK_CHECK_EQ(ledger.bytes, ledger.payload_bytes);
    RODAK_CHECK_EQ(ledger.bytes, admitted * size_t{5});

    rodakos_test::ResumeWorkers();
    f.service.StopInteraction();
    const auto state = f.service.GetState();
    RODAK_CHECK_EQ(state.phase, rodakos::VoiceAssistantPhase::kIdle);
    RODAK_CHECK_FALSE(state.stopping || state.transport_active || state.focus_active);
    RODAK_CHECK_EQ(rodakos_test::ReadInboundLedger(f.service).events, size_t{0});
    f.service.Deinit();
    RODAK_CHECK_FALSE(f.service.GetState().initialized);
}
#endif

#ifndef RODAK_ASSISTANT_LEGACY_BASELINE
// Header-only collaborators split out of the assistant TU. Each is driven directly here; the
// service cases above still run them through the real I/O, playback and cleanup paths.
#include "opus_decoder.h"
#include "opus_encoder.h"
#include "phone_os/voice_assistant_audio_codec.h"
#include "phone_os/voice_display_state.h"
#include "phone_os/voice_playback_buffer.h"

namespace {
using rodakos::VoiceAssistantAudioCodec;
using rodakos::VoiceDisplayState;
using rodakos::VoicePlaybackBuffer;
using rodakos::VoicePlaybackQueue;
using rodakos::VoiceTurnStage;

// Both values stay in place under the service mutex; a copy or move would split the
// clear-generation fence from its queue or fork the display revision.
static_assert(!std::is_copy_constructible_v<VoicePlaybackBuffer>);
static_assert(!std::is_copy_assignable_v<VoicePlaybackBuffer>);
static_assert(!std::is_move_constructible_v<VoicePlaybackBuffer>);
static_assert(!std::is_move_assignable_v<VoicePlaybackBuffer>);
static_assert(!std::is_copy_constructible_v<VoiceDisplayState>);
static_assert(!std::is_copy_assignable_v<VoiceDisplayState>);
static_assert(!std::is_move_constructible_v<VoiceDisplayState>);
static_assert(!std::is_move_assignable_v<VoiceDisplayState>);

rodakos::VoiceAudioPacket Downlink(int sample_rate, int duration_ms, uint8_t marker) {
    rodakos::VoiceAudioPacket packet;
    packet.sample_rate = sample_rate;
    packet.frame_duration_ms = duration_ms;
    packet.payload = {marker};
    return packet;
}

rodakos::VoicePcmFrame Uplink(int sample_rate, int channels, int duration_ms, size_t samples) {
    rodakos::VoicePcmFrame frame;
    frame.config.sample_rate = sample_rate;
    frame.config.channels = channels;
    frame.config.frame_duration_ms = duration_ms;
    frame.timestamp_ms = 1234;
    frame.samples.assign(samples, 1);
    return frame;
}

VoicePlaybackQueue::Frame PlaybackFrame(uint32_t seq, int duration_ms = 60) {
    VoicePlaybackQueue::Frame frame;
    frame.sample_rate = 16000;
    frame.frame_duration_ms = duration_ms;
    frame.playback_epoch = 1;
    frame.audio_seq = seq;
    frame.pcm.assign(4, static_cast<int16_t>(seq));
    return frame;
}
}  // namespace

RODAK_TEST("audio codec decodes every negotiated rate at 16 kHz with a 60 ms buffer floor") {
    VoiceAssistantAudioCodec codec;
    fake_opus_decoder::constructions = 0;
    std::vector<int16_t> pcm;
    RODAK_CHECK(codec.Decode(Downlink(24000, 20, 7), pcm));
    RODAK_CHECK_EQ(fake_opus_decoder::constructions, 1);
    RODAK_CHECK_EQ(fake_opus_decoder::last_sample_rate, VoiceAssistantAudioCodec::kPlaybackSampleRate);
    RODAK_CHECK_EQ(fake_opus_decoder::last_duration_ms, VoiceAssistantAudioCodec::kMinDecodeBufferMs);
    RODAK_CHECK_EQ(pcm.size(), size_t{960});
    // A shorter frame at another source rate fits the existing 16 kHz buffer.
    RODAK_CHECK(codec.Decode(Downlink(48000, 60, 8), pcm));
    RODAK_CHECK(codec.Decode(Downlink(8000, 40, 9), pcm));
    RODAK_CHECK_EQ(fake_opus_decoder::constructions, 1);
    // Only a longer frame than the buffer holds rebuilds it, at that longer duration.
    RODAK_CHECK(codec.Decode(Downlink(48000, 120, 10), pcm));
    RODAK_CHECK_EQ(fake_opus_decoder::constructions, 2);
    RODAK_CHECK_EQ(fake_opus_decoder::last_duration_ms, 120);
    RODAK_CHECK_EQ(fake_opus_decoder::last_sample_rate, 16000);
    RODAK_CHECK(codec.Decode(Downlink(24000, 60, 11), pcm));
    RODAK_CHECK_EQ(fake_opus_decoder::constructions, 2);
}

RODAK_TEST("audio codec rejects invalid downlink metadata without building a decoder") {
    VoiceAssistantAudioCodec codec;
    fake_opus_decoder::constructions = 0;
    std::vector<int16_t> pcm;
    RODAK_CHECK_FALSE(codec.Decode(Downlink(0, 60, 1), pcm));
    RODAK_CHECK_FALSE(codec.Decode(Downlink(16000, 0, 1), pcm));
    RODAK_CHECK_FALSE(codec.Decode(Downlink(-16000, 60, 1), pcm));
    RODAK_CHECK_EQ(fake_opus_decoder::constructions, 0);
    rodakos::VoiceAudioPacket empty = Downlink(16000, 60, 1);
    empty.payload.clear();
    RODAK_CHECK_FALSE(codec.Decode(std::move(empty), pcm));
    RODAK_CHECK_EQ(fake_opus_decoder::constructions, 1);
}

RODAK_TEST("audio codec rebuilds the encoder lazily on any capture format change") {
    VoiceAssistantAudioCodec codec;
    fake_opus_encoder::constructions = 0;
    fake_opus_encoder::last_complexity = -1;
    fake_opus_encoder::emit_payload = true;
    rodakos::VoiceAudioPacket packet;
    RODAK_CHECK(codec.Encode(Uplink(16000, 1, 20, 320), packet));
    RODAK_CHECK_EQ(fake_opus_encoder::constructions, 1);
    RODAK_CHECK_EQ(fake_opus_encoder::last_complexity, 0);
    RODAK_CHECK_EQ(packet.sample_rate, 16000);
    RODAK_CHECK_EQ(packet.frame_duration_ms, 20);
    RODAK_CHECK_EQ(packet.timestamp_ms, 1234u);
    RODAK_CHECK_EQ(packet.payload, (std::vector<uint8_t>{64}));
    RODAK_CHECK(codec.Encode(Uplink(16000, 1, 20, 320), packet));
    RODAK_CHECK_EQ(fake_opus_encoder::constructions, 1);
    RODAK_CHECK(codec.Encode(Uplink(24000, 1, 20, 480), packet));
    RODAK_CHECK(codec.Encode(Uplink(24000, 2, 20, 480), packet));
    RODAK_CHECK(codec.Encode(Uplink(24000, 2, 60, 480), packet));
    RODAK_CHECK_EQ(fake_opus_encoder::constructions, 4);
    RODAK_CHECK_EQ(fake_opus_encoder::last_sample_rate, 24000);
    RODAK_CHECK_EQ(fake_opus_encoder::last_channels, 2);
    RODAK_CHECK_EQ(fake_opus_encoder::last_duration_ms, 60);
    // An encoder that produced nothing reports no packet to send.
    fake_opus_encoder::emit_payload = false;
    rodakos::VoiceAudioPacket silent;
    RODAK_CHECK_FALSE(codec.Encode(Uplink(24000, 2, 60, 480), silent));
    RODAK_CHECK(silent.payload.empty());
}

RODAK_TEST("audio codec Reset drops both directions and ResetDecoder keeps the encoder") {
    VoiceAssistantAudioCodec codec;
    fake_opus_encoder::constructions = 0;
    fake_opus_decoder::constructions = 0;
    fake_opus_encoder::emit_payload = true;
    rodakos::VoiceAudioPacket packet;
    std::vector<int16_t> pcm;
    RODAK_CHECK(codec.Encode(Uplink(16000, 1, 20, 320), packet));
    RODAK_CHECK(codec.Decode(Downlink(24000, 120, 1), pcm));
    codec.ResetDecoder();
    RODAK_CHECK(codec.Encode(Uplink(16000, 1, 20, 320), packet));
    RODAK_CHECK_EQ(fake_opus_encoder::constructions, 1);
    // The next reply starts over at the 60 ms floor, not the previous reply's 120 ms.
    RODAK_CHECK(codec.Decode(Downlink(24000, 20, 2), pcm));
    RODAK_CHECK_EQ(fake_opus_decoder::constructions, 2);
    RODAK_CHECK_EQ(fake_opus_decoder::last_duration_ms, 60);
    codec.Reset();
    RODAK_CHECK(codec.Encode(Uplink(16000, 1, 20, 320), packet));
    RODAK_CHECK(codec.Decode(Downlink(24000, 20, 3), pcm));
    RODAK_CHECK_EQ(fake_opus_encoder::constructions, 2);
    RODAK_CHECK_EQ(fake_opus_decoder::constructions, 3);
    fake_opus_encoder::emit_payload = false;
}

RODAK_TEST("playback buffer counts a full queue as a write failure and keeps queued audio") {
    VoicePlaybackBuffer buffer(2);
    buffer.set_running(true);
    RODAK_CHECK(buffer.Enqueue(PlaybackFrame(1)));
    RODAK_CHECK(buffer.Enqueue(PlaybackFrame(2)));
    RODAK_CHECK_FALSE(buffer.Enqueue(PlaybackFrame(3)));
    RODAK_CHECK_EQ(buffer.stats.write_failures, 1u);
    RODAK_CHECK_EQ(buffer.queued_frames(), size_t{2});
    VoicePlaybackQueue::Frame frame;
    const auto claim = buffer.ClaimNext(frame);
    RODAK_CHECK(claim.has_frame);
    RODAK_CHECK_EQ(frame.audio_seq, 1u);
    RODAK_CHECK(buffer.writing());
    RODAK_CHECK_FALSE(buffer.Idle());
    RODAK_CHECK(buffer.FinishWrite(true, claim.clear_generation));
    // A new reply resets the per-reply stats, including the failure count.
    buffer.MarkEndPending();
    buffer.BeginReply();
    RODAK_CHECK_EQ(buffer.stats.write_failures, 0u);
    RODAK_CHECK_FALSE(buffer.end_pending());
}

RODAK_TEST("playback buffer stops counting a frame written across a clear") {
    VoicePlaybackBuffer buffer(4);
    buffer.set_running(true);
    RODAK_CHECK(buffer.Enqueue(PlaybackFrame(1)));
    RODAK_CHECK(buffer.Enqueue(PlaybackFrame(2)));
    buffer.MarkEndPending();
    VoicePlaybackQueue::Frame frame;
    const auto claim = buffer.ClaimNext(frame);
    RODAK_CHECK(claim.has_frame);
    RODAK_CHECK(claim.end_pending);
    // A barge-in clears while the frame is in the codec write, outside the lock.
    buffer.Clear();
    RODAK_CHECK(buffer.queue_empty());
    RODAK_CHECK_FALSE(buffer.end_pending());
    RODAK_CHECK_EQ(buffer.clear_generation(), claim.clear_generation + 1);
    RODAK_CHECK_FALSE(buffer.Idle());
    RODAK_CHECK_FALSE(buffer.FinishWrite(true, claim.clear_generation));
    RODAK_CHECK(buffer.Idle());
    RODAK_CHECK_FALSE(buffer.failed());
    RODAK_CHECK_EQ(buffer.stats.write_failures, 0u);
    RODAK_CHECK_EQ(buffer.deadline_us(), int64_t{0});
}

RODAK_TEST("playback buffer flags a failed write for the I/O task exactly once") {
    VoicePlaybackBuffer buffer(4);
    buffer.set_running(true);
    RODAK_CHECK(buffer.Enqueue(PlaybackFrame(1)));
    VoicePlaybackQueue::Frame frame;
    const auto claim = buffer.ClaimNext(frame);
    RODAK_CHECK_FALSE(buffer.FinishWrite(false, claim.clear_generation));
    RODAK_CHECK_EQ(buffer.stats.write_failures, 1u);
    RODAK_CHECK(buffer.failed());
    RODAK_CHECK(buffer.TakeFailure());
    RODAK_CHECK_FALSE(buffer.TakeFailure());
    RODAK_CHECK_FALSE(buffer.FinishWrite(false, claim.clear_generation));
    buffer.ClearFailure();
    RODAK_CHECK_FALSE(buffer.failed());

    buffer.Clear();
    buffer.BeginReply();
    RODAK_CHECK_FALSE(buffer.FinishWrite(false, claim.clear_generation));
    RODAK_CHECK_FALSE(buffer.failed());
    RODAK_CHECK_EQ(buffer.stats.write_failures, 0U);
}

RODAK_TEST("playback buffer drain time keeps the margin and clamps both ends") {
    constexpr int64_t kNow = 10'000'000;
    constexpr int64_t kMargin = VoicePlaybackBuffer::kDrainMarginUs;
    constexpr int64_t kMax = VoicePlaybackBuffer::kMaxDrainUs;
    RODAK_CHECK_EQ(VoicePlaybackBuffer::RemainingDrainUs(kNow + 60'000, kNow), 60'000 + kMargin);
    RODAK_CHECK_EQ(VoicePlaybackBuffer::RemainingDrainUs(kNow, kNow), kMargin);
    RODAK_CHECK_EQ(VoicePlaybackBuffer::RemainingDrainUs(kNow - kMargin + 1, kNow), int64_t{1});
    RODAK_CHECK_EQ(VoicePlaybackBuffer::RemainingDrainUs(kNow - kMargin, kNow), int64_t{0});
    RODAK_CHECK_EQ(VoicePlaybackBuffer::RemainingDrainUs(0, kNow), int64_t{0});
    RODAK_CHECK_EQ(VoicePlaybackBuffer::RemainingDrainUs(kNow + kMax - kMargin, kNow), kMax);
    RODAK_CHECK_EQ(VoicePlaybackBuffer::RemainingDrainUs(kNow + kMax, kNow), kMax);
    RODAK_CHECK_EQ(VoicePlaybackBuffer::RemainingDrainUs(INT64_MAX / 2, kNow), kMax);
}

RODAK_TEST("playback buffer deadline extends from the later of now and the last frame") {
    VoicePlaybackBuffer buffer(4);
    buffer.ExtendDeadline(60, 1'000'000);
    RODAK_CHECK_EQ(buffer.deadline_us(), int64_t{1'060'000});
    // A burst written faster than real time queues back to back in DMA.
    buffer.ExtendDeadline(60, 1'010'000);
    RODAK_CHECK_EQ(buffer.deadline_us(), int64_t{1'120'000});
    // After a gap, the next frame starts from now.
    buffer.ExtendDeadline(20, 2'000'000);
    RODAK_CHECK_EQ(buffer.deadline_us(), int64_t{2'020'000});
    RODAK_CHECK(buffer.TailActive(2'019'999));
    RODAK_CHECK_FALSE(buffer.TailActive(2'020'000));
    RODAK_CHECK_EQ(buffer.TakeDeadline(), int64_t{2'020'000});
    RODAK_CHECK_EQ(buffer.deadline_us(), int64_t{0});
    RODAK_CHECK_EQ(buffer.TakeDeadline(), int64_t{0});
}

RODAK_TEST("playback buffer completes a drain only when idle and no interrupt waits") {
    VoicePlaybackBuffer buffer(4);
    RODAK_CHECK(buffer.Idle());
    buffer.MarkEndPending();
    // A stopped worker never completes a drain.
    RODAK_CHECK_FALSE(buffer.CompleteDrain(false));
    buffer.set_running(true);
    buffer.ExtendDeadline(60, 1'000'000);
    // A barge-in waiting for the I/O task owns the clear; the playback task yields to it.
    RODAK_CHECK_FALSE(buffer.CompleteDrain(true));
    RODAK_CHECK(buffer.end_pending());
    RODAK_CHECK(buffer.Enqueue(PlaybackFrame(7)));
    RODAK_CHECK_FALSE(buffer.CompleteDrain(false));
    RODAK_CHECK(buffer.TailActive(0));
    VoicePlaybackQueue::Frame frame;
    const auto claim = buffer.ClaimNext(frame);
    RODAK_CHECK(buffer.FinishWrite(true, claim.clear_generation));
    RODAK_CHECK(buffer.CompleteDrain(false));
    RODAK_CHECK_FALSE(buffer.end_pending());
    RODAK_CHECK_EQ(buffer.deadline_us(), int64_t{0});
    RODAK_CHECK_FALSE(buffer.CompleteDrain(false));
    // A stopping worker reports nothing in flight and lets waiters return.
    RODAK_CHECK(buffer.Enqueue(PlaybackFrame(8)));
    const auto last = buffer.ClaimNext(frame);
    RODAK_CHECK(last.has_frame);
    buffer.set_running(false);
    RODAK_CHECK(buffer.Idle());
    VoicePlaybackQueue::Frame none;
    RODAK_CHECK_FALSE(buffer.ClaimNext(none).running);
    buffer.ReleaseWriter();
    RODAK_CHECK_FALSE(buffer.writing());
}

RODAK_TEST("display state revision is monotonic and follows awaiting-reply on poll") {
    VoiceDisplayState display;
    RODAK_CHECK_EQ(display.revision(), 0u);
    RODAK_CHECK_EQ(display.PollRevision(false), 0u);
    RODAK_CHECK_EQ(display.PollRevision(true), 1u);
    RODAK_CHECK_EQ(display.PollRevision(true), 1u);
    RODAK_CHECK_EQ(display.PollRevision(false), 2u);
    display.AcceptTurn();
    display.SetTurnProgress(VoiceTurnStage::kTool, "查天气");
    RODAK_CHECK_EQ(display.revision(), 4u);
    display.OnPhaseChanged(rodakos::VoiceAssistantPhase::kListening);
    RODAK_CHECK_EQ(display.revision(), 5u);
    // Nothing to clear moves nothing.
    display.ClearCaption();
    display.EndReply();
    RODAK_CHECK_EQ(display.revision(), 5u);
}

RODAK_TEST("display state reports stage and label only while a reply is awaited") {
    VoiceDisplayState display;
    display.SetTurnProgress(VoiceTurnStage::kThinking, "思考中");
    rodakos::VoiceTurnProgressSnapshot awaiting;
    display.Fill(awaiting, true, false);
    RODAK_CHECK(awaiting.awaiting_reply);
    RODAK_CHECK_EQ(awaiting.stage, VoiceTurnStage::kThinking);
    RODAK_CHECK_EQ(awaiting.label, std::string("思考中"));
    RODAK_CHECK_EQ(awaiting.revision, display.revision());
    rodakos::VoiceTurnProgressSnapshot ended;
    display.Fill(ended, false, false);
    RODAK_CHECK_FALSE(ended.awaiting_reply);
    RODAK_CHECK_EQ(ended.stage, VoiceTurnStage::kNone);
    RODAK_CHECK(ended.label.empty());
    rodakos::VoiceAssistantState state;
    display.FillTurn(state, false);
    RODAK_CHECK(state.turn_label.empty());
    display.FillTurn(state, true);
    RODAK_CHECK_EQ(state.turn_stage, VoiceTurnStage::kThinking);
    RODAK_CHECK_EQ(state.turn_label, std::string("思考中"));
    // turn.accepted of the next turn forgets the old progress.
    display.AcceptTurn();
    rodakos::VoiceTurnProgressSnapshot next;
    display.Fill(next, true, false);
    RODAK_CHECK_EQ(next.stage, VoiceTurnStage::kNone);
    RODAK_CHECK(next.label.empty());
}

RODAK_TEST("display state switches captions with written frames and clears them") {
    VoiceDisplayState display;
    display.BeginReply(5, {});
    const uint32_t begun = display.revision();
    RODAK_CHECK(display.AddCaption(5, 1, 2, "第一句"));
    RODAK_CHECK(display.AddCaption(5, 3, 4, "第二句"));
    RODAK_CHECK_FALSE(display.AddCaption(4, 5, 6, "旧回复"));
    RODAK_CHECK_EQ(display.revision(), begun);
    RODAK_CHECK_FALSE(display.OnFrameWritten(4, 1));
    RODAK_CHECK(display.OnFrameWritten(5, 1));
    RODAK_CHECK_EQ(display.caption_text(), std::string("第一句"));
    RODAK_CHECK_EQ(display.revision(), begun + 1);
    RODAK_CHECK_FALSE(display.OnFrameWritten(5, 2));
    RODAK_CHECK(display.OnFrameWritten(5, 3));
    RODAK_CHECK_EQ(display.caption_text(), std::string("第二句"));
    rodakos::VoiceTurnProgressSnapshot hidden;
    display.Fill(hidden, false, false);
    RODAK_CHECK(hidden.caption.empty());
    rodakos::VoiceTurnProgressSnapshot shown;
    display.Fill(shown, false, true);
    RODAK_CHECK_EQ(shown.caption, std::string("第二句"));
    // Draining the tail ends the reply and its caption.
    const uint32_t before_end = display.revision();
    display.EndReply();
    RODAK_CHECK_FALSE(display.caption_active());
    RODAK_CHECK(display.caption_text().empty());
    RODAK_CHECK_EQ(display.revision(), before_end + 1);
    display.EndReply();
    RODAK_CHECK_EQ(display.revision(), before_end + 1);
}

RODAK_TEST("display state clears an interrupted caption and leaves speaking captions alone") {
    VoiceDisplayState display;
    display.BeginReply(9, "整段回复");
    RODAK_CHECK(display.OnFrameWritten(9, 1));
    RODAK_CHECK_EQ(display.caption_text(), std::string("整段回复"));
    // Re-entering speaking keeps the caption; any other phase drops it.
    const uint32_t speaking = display.revision();
    display.OnPhaseChanged(rodakos::VoiceAssistantPhase::kSpeaking);
    RODAK_CHECK_EQ(display.caption_text(), std::string("整段回复"));
    RODAK_CHECK_EQ(display.revision(), speaking + 1);
    const uint32_t before_clear = display.revision();
    display.ClearCaption();
    RODAK_CHECK(display.caption_text().empty());
    RODAK_CHECK_FALSE(display.caption_active());
    RODAK_CHECK_EQ(display.revision(), before_clear + 1);
    display.ClearCaption();
    RODAK_CHECK_EQ(display.revision(), before_clear + 1);
    display.BeginReply(10, {});
    display.OnPhaseChanged(rodakos::VoiceAssistantPhase::kListening);
    RODAK_CHECK_FALSE(display.caption_active());
    RODAK_CHECK_FALSE(display.OnFrameWritten(10, 1));
}
#endif
