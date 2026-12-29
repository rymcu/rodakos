#include "sim_board.h"
#include "phone_os/audio_focus_service.h"
#include "phone_os/audio_output_service.h"
#include "phone_os/music_player_service.h"
#include "phone_os/phone_services.h"
#include "phone_os/recording_service.h"
#include "rodakos_adapters/audio_codec_input.h"
#include "rodakos_adapters/file_service.h"

#include <lvgl.h>
#include <algorithm>
#include <ctime>
#include <map>

namespace {
uint32_t play_start = 0;
uint32_t record_start = 0;
unsigned take = 0;
// Like the card's files, their simulated recording metadata survives a reboot.
std::map<std::string, uint32_t> durations;
std::vector<rodakos::RecordingEntry> library;
rodakos::MusicPlayerService* player = nullptr;
}  // namespace

namespace rodakos {
AudioCodecOutput::~AudioCodecOutput() = default;
AudioCodecInput::AudioCodecInput() = default;
AudioCodecInput::~AudioCodecInput() = default;
AudioOutputService::AudioOutputService() = default;
AudioOutputService::~AudioOutputService() = default;
bool AudioOutputService::SetVolume(int value) { volume_ = std::clamp(value, 0, 100); return true; }
int AudioOutputService::volume() const { return volume_; }
bool AudioOutputService::IsOpen() { return !owner_.empty(); }
bool AudioOutputService::ReserveOwner(const char* owner, bool) {
    if (!owner_.empty() && owner_ != owner) return false;
    owner_ = owner;
    return true;
}
bool AudioOutputService::OpenForOwner(const char* owner, uint32_t, uint16_t, uint16_t) {
    return ReserveOwner(owner);
}
void AudioOutputService::CloseForOwner(const char* owner) { if (owner_ == owner) owner_.clear(); }
bool AudioOutputService::WriteForOwner(const char* owner, const void*, int) { return owner_ == owner; }

AudioService::AudioService(AudioOutputService& output) : output_(output) {}
AudioService::~AudioService() = default;
bool AudioService::Init() { initialized_ = true; return true; }
bool AudioService::IsSupportedAudioFile(const std::string& name) { return name.ends_with(".wav"); }
bool AudioService::PlayFile(const std::string& path, const std::string& title) {
    state_ = {};
    state_.status = AudioPlaybackStatus::kPlaying;
    state_.file_path = path;
    state_.title = title;
    state_.duration_ms = durations.contains(path) ? durations[path] : 45000;
    state_.channels = 1;
    state_.sample_rate = 16000;
    state_.bits_per_sample = 16;
    state_.data_bytes = state_.duration_ms * 32;
    play_start = lv_tick_get();
    return true;
}
void AudioService::Stop() { state_.status = AudioPlaybackStatus::kStopped; }
void AudioService::Pause() {
    if (GetState().status == AudioPlaybackStatus::kPlaying) state_.status = AudioPlaybackStatus::kPaused;
}
void AudioService::Resume() {
    if (state_.status != AudioPlaybackStatus::kPaused) return;
    play_start = lv_tick_get() - state_.position_ms;
    state_.status = AudioPlaybackStatus::kPlaying;
}
bool AudioService::SuspendPlaybackHardware() { Pause(); return true; }
bool AudioService::ReleasePlaybackHardware() { Stop(); return true; }
bool AudioService::SetVolume(int value) { return output_.SetVolume(value); }
int AudioService::volume() const { return output_.volume(); }
AudioPlaybackState AudioService::GetState() {
    if (state_.status == AudioPlaybackStatus::kPlaying) {
        state_.position_ms = std::min(state_.duration_ms, lv_tick_get() - play_start);
        state_.progress_percent = static_cast<int>(100ULL * state_.position_ms / state_.duration_ms);
        state_.bytes_played = state_.position_ms * 32;
        if (state_.position_ms == state_.duration_ms) state_.status = AudioPlaybackStatus::kCompleted;
    }
    state_.volume = volume();
    return state_;
}

RecordingService::RecordingService(AudioCodecInput& input, FileService* files, AudioFocusService* focus)
    : input_(input), file_service_(files), audio_focus_(focus) {}
RecordingService::~RecordingService() = default;
bool RecordingService::Start(const RecordingConfig& config) {
    if (state_.status == RecordingStatus::kRecording) return false;
    if (!audio_focus_->RequestFocus({.owner = "recorder", .gain = AudioFocusGain::kExclusive},
                                   audio_focus_token_)) return false;
    record_start = lv_tick_get();
    state_ = {};
    state_.title = "REC_" + std::to_string(1000 + ++take) + ".wav";
    state_.path = "/Recordings/" + state_.title;
    state_.full_path = "/sdcard" + state_.path;
    state_.sample_rate = config.sample_rate;
    state_.channels = config.channels;
    state_.bits_per_sample = config.bits_per_sample;
    state_.status = RecordingStatus::kRecording;
    return true;
}
RecordingState RecordingService::GetState() {
    if (state_.status == RecordingStatus::kRecording) {
        state_.duration_ms = lv_tick_get() - record_start;
        state_.bytes_written = state_.duration_ms * 32;
        state_.input_level = static_cast<uint8_t>(12 + (state_.duration_ms / 80 * 29) % 68);
    }
    return state_;
}
void RecordingService::Stop() {
    if (GetState().status != RecordingStatus::kRecording) return;
    audio_focus_->ReleaseFocus(audio_focus_token_);
    state_.duration_ms = std::max<uint32_t>(state_.duration_ms, 1);
    state_.status = RecordingStatus::kCompleted;
    state_.input_level = 0;
    state_.file_size = state_.bytes_written + 44;
    // The library stores timing metadata only. No microphone or audio file is opened.
    if (!file_service_->WriteNewFile(state_.path, {})) {
        state_.status = RecordingStatus::kError;
        return;
    }
    durations[state_.full_path] = state_.duration_ms;
    library.insert(library.begin(), {state_.title, state_.path, state_.full_path,
        state_.file_size, state_.duration_ms, static_cast<uint64_t>(std::time(nullptr))});
}
bool RecordingService::RefreshRecordings() {
    std::erase_if(library, [&](const auto& item) { return !file_service_->Exists(item.path); });
    return true;
}
std::vector<RecordingEntry> RecordingService::GetRecordings() { return library; }
bool RecordingService::DeleteRecording(const std::string& path) {
    const auto found = std::find_if(library.begin(), library.end(),
        [&](const auto& item) { return item.path == path || item.full_path == path; });
    if (found == library.end() || !file_service_->DeleteFile(found->path)) return false;
    durations.erase(found->full_path);
    library.erase(found);
    return true;
}
}  // namespace rodakos

namespace simulator {
void MountMedia(Devices& devices) {
    using namespace rodakos;
    auto& services = devices.services;
    auto& output = devices.Make<AudioOutputService>();
    auto& audio = devices.Make<AudioService>(output);
    auto& music = devices.Make<MusicPlayerService>(audio, services.file_service());
    auto& focus = devices.Make<AudioFocusService>(music, output);
    auto& input = devices.Make<AudioCodecInput>();
    auto& recording = devices.Make<RecordingService>(input, services.file_service(), &focus);
    player = &music;
    services.SetAudio(&audio);
    services.SetAudioOutput(&output);
    services.SetAudioFocus(&focus);
    services.SetMusicPlayer(&music);
    services.SetRecording(&recording);
}

void ResetMedia() { player = nullptr; }

void PollMedia() {
    if (player && lv_tick_get() % 200 == 0) player->Refresh();
}
}  // namespace simulator
