#include "host_runtime.h"
#include "afe_fetch_control.h"
#include "observation_control.h"

#include "esp_afe_config.h"
#include "esp_afe_sr_iface.h"
#include "esp_mn_models.h"
#include "esp_mn_speech_commands.h"
#include "freertos/task.h"
#include "task_retirement_host.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {
std::mutex state_mutex;
size_t supplied_audio_reads = 0;
size_t afe_feed_count = 0;
std::condition_variable input_changed;
size_t audio_read_calls = 0;
size_t block_audio_read = 0;
bool audio_read_blocked = false;
size_t audio_read_release_through = 0;
bool audio_reads_released = false;
int16_t audio_sample_value = 250;
int16_t audio_reference_amplitude = 0;
std::vector<rodakos_test::voice_frontend::InputOpenRecord> input_opens;
// Per task: the first callback must run only after the task reserved its lwIP semaphore.
std::vector<std::thread::id> netconn_thread_inits;
std::vector<std::string> audio_input_events;


}

namespace rodakos_test {
void NoteNetconnThreadInit() {
    std::lock_guard<std::mutex> lock(state_mutex);
    netconn_thread_inits.push_back(std::this_thread::get_id());
}
}  // namespace rodakos_test

namespace rodakos_test::voice_frontend {
void Reset() {
    retirement_host::Reset();
    retirement_host::SetDynamicTasksAllowed(true);
    ResetAllocationObserver();
    ResetMultiNet();
    afe_fetch::ResetToDefault();
    afe_observation::Reset();
    std::lock_guard<std::mutex> lock(state_mutex);
    supplied_audio_reads = afe_feed_count = 0;
    audio_read_calls = block_audio_read = 0;
    audio_read_blocked = audio_reads_released = false;
    audio_read_release_through = 0;
    audio_sample_value = 250;
    audio_reference_amplitude = 0;
    input_opens.clear();
    netconn_thread_inits.clear();
    audio_input_events.clear();
}

bool NetconnThreadInitialized() {
    std::lock_guard<std::mutex> lock(state_mutex);
    return std::find(netconn_thread_inits.begin(), netconn_thread_inits.end(),
                     std::this_thread::get_id()) != netconn_thread_inits.end();
}
size_t NetconnThreadInitCount() {
    std::lock_guard<std::mutex> lock(state_mutex);
    return netconn_thread_inits.size();
}
std::vector<std::string> AudioInputEvents() {
    std::lock_guard<std::mutex> lock(state_mutex);
    return audio_input_events;
}

void SupplyAudioReads(size_t count) {
    std::lock_guard<std::mutex> lock(state_mutex);
    supplied_audio_reads = count;
}
size_t AfeFeedCount() {
    std::lock_guard<std::mutex> lock(state_mutex);
    return afe_feed_count;
}
void BlockAudioReadAt(size_t call) {
    std::lock_guard<std::mutex> lock(state_mutex);
    block_audio_read = call;
    audio_read_blocked = false;
}
bool WaitAudioReadBlocked() {
    std::unique_lock<std::mutex> lock(state_mutex);
    return input_changed.wait_for(lock, std::chrono::seconds(3), [] { return audio_read_blocked; });
}
void ReleaseAudioRead() {
    std::lock_guard<std::mutex> lock(state_mutex);
    audio_read_release_through = audio_read_calls;
    input_changed.notify_all();
}
void ReleaseAllAudioReads() {
    std::lock_guard<std::mutex> lock(state_mutex);
    audio_reads_released = true;
    input_changed.notify_all();
}
void SetAudioSampleValue(int16_t value) {
    std::lock_guard<std::mutex> lock(state_mutex);
    audio_sample_value = value;
}
void SetAudioReferenceAmplitude(int16_t amplitude) {
    std::lock_guard<std::mutex> lock(state_mutex);
    audio_reference_amplitude = amplitude;
}
std::vector<InputOpenRecord> InputOpens() {
    std::lock_guard<std::mutex> lock(state_mutex);
    return input_opens;
}
}

namespace rodakos {
AudioCodecInput::AudioCodecInput() = default;
AudioCodecInput::~AudioCodecInput() = default;
bool AudioCodecInput::Init() { return true; }
void AudioCodecInput::Deinit() {}
bool AudioCodecInput::Open(uint32_t, uint16_t, uint16_t, int, uint16_t) { return true; }
void AudioCodecInput::Close() {}
bool AudioCodecInput::Read(void*, int) { return false; }
bool AudioCodecInput::SetGain(int) { return true; }
bool AudioCodecInput::OpenForOwner(const char* owner, int, uint32_t, uint16_t, uint16_t, int gain,
                                   uint16_t, InputGainProfile profile) {
    std::lock_guard<std::mutex> lock(state_mutex);
    if (owner != nullptr) {
        audio_input_events.push_back(std::string("open:") + owner);
        input_opens.push_back({owner, gain, profile});
    }
    return true;
}
void AudioCodecInput::CloseForOwner(const char* owner) {
    std::lock_guard<std::mutex> lock(state_mutex);
    if (owner != nullptr) audio_input_events.push_back(std::string("close:") + owner);
}
bool AudioCodecInput::ReadForOwner(const char*, void* output, int bytes) {
    std::unique_lock<std::mutex> lock(state_mutex);
    if (supplied_audio_reads == 0) return false;
    --supplied_audio_reads;
    const auto sample_value = audio_sample_value;
    const auto reference_amplitude = audio_reference_amplitude;
    const auto read_call = ++audio_read_calls;
    if (read_call == block_audio_read) {
        audio_read_blocked = true;
        input_changed.notify_all();
        input_changed.wait(lock, [read_call] {
            return audio_reads_released || audio_read_release_through >= read_call;
        });
    }
    auto* samples = static_cast<int16_t*>(output);
    const size_t count = static_cast<size_t>(bytes) / sizeof(int16_t);
    if (fill_tdm) {
        fill_tdm(samples, count / 4, read_call);
        return true;
    }
    std::fill_n(samples, count, sample_value);
    if (reference_amplitude != 0) {
        for (size_t frame = 0; frame * 4 + 1 < count; ++frame) {
            samples[frame * 4 + 1] = frame % 2 == 0 ? reference_amplitude
                                                    : static_cast<int16_t>(-reference_amplitude);
        }
    }
    return true;
}
bool AudioCodecInput::IsOpen() const { return false; }
}

extern "C" const uint8_t rodakos_voice_models_start[]
    asm("_binary_rodakos_voice_models_start") = {1};

afe_config_t* afe_config_init(const char*, void*, int, int) { return new afe_config_t; }
void afe_config_free(afe_config_t* config) { delete config; }
const esp_afe_sr_iface_t* esp_afe_handle_from_config(afe_config_t*) {
    static esp_afe_sr_iface_t afe{
        [](afe_config_t*) { return new esp_afe_sr_data_t; },
        [](esp_afe_sr_data_t*) { return rodakos_test::afe_fetch::FeedChunkSamples(); },
        [](esp_afe_sr_data_t*) { return 2; },
        [](esp_afe_sr_data_t* data) {
            rodakos_test::afe_fetch::OnDestroy();
            delete data;
        },
        [](esp_afe_sr_data_t*, int16_t* buffer) {
            rodakos_test::voice_frontend::ObserveAfeFeedBuffer(buffer);
            {
                std::lock_guard<std::mutex> lock(state_mutex);
                ++afe_feed_count;
            }
            return rodakos_test::afe_fetch::OnFeed(buffer);
        },
        [](esp_afe_sr_data_t*, TickType_t timeout) -> afe_fetch_result_t* {
            return rodakos_test::afe_fetch::OnFetch(timeout);
        },
        [](esp_afe_sr_data_t*) { return rodakos_test::afe_fetch::FetchChunkSamples(); },
        [](esp_afe_sr_data_t*) { return rodakos_test::afe_fetch::ResetBuffer(); },
        [](esp_afe_sr_data_t*) { return rodakos_test::afe_fetch::ResetVad(); },
        [](esp_afe_sr_data_t*) { return rodakos_test::afe_fetch::FetchChannels(); },
        [](esp_afe_sr_data_t*) { return rodakos_test::afe_fetch::SampleRate(); }};
    return &afe;
}
