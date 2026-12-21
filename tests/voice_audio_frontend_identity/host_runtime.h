#pragma once

#include "esp_mn_iface.h"
#include "rodakos_adapters/audio_codec_input.h"

#include <cstddef>
#include <string>
#include <vector>

namespace rodakos_test::voice_frontend {
struct InputOpenRecord {
    std::string owner;
    int gain = 0;
    rodakos::AudioCodecInput::InputGainProfile profile =
        rodakos::AudioCodecInput::InputGainProfile::kUniform;
};
struct CommandRegistryStats {
    size_t allocations = 0;
    size_t reallocations = 0;
    size_t frees = 0;
    size_t free_without_registry = 0;
};
void Reset();
void ResetMultiNet();
void SetCommandUpdateResult(bool succeeds);
void SetCommandClearResult(bool succeeds);
void SetCommandAddResult(bool succeeds);
void SetModelCreateResult(bool succeeds);
void SetModelChunkSamples(int samples);
void SetSelectedModel(const char* name);
CommandRegistryStats RegistryStats();
bool RegistryMatchesModel();
bool RegistryPresent();
void SetDetection(bool detected);
void SetWakeCompetition(float target, float alternative, int alternative_id);
int RegisteredCommandCount();
bool LastDetectionRan();
size_t ModelCreateCount();
size_t ModelDestroyCount();
const std::string& RegisteredCommand();
void SetDetectionState(esp_mn_state_t state);
void SetDetectionProbability(float value);
float DetectionThreshold();
size_t CleanCount();
std::vector<int16_t> LastDetectSamples();
void SupplyAudioReads(size_t count);
void BlockAudioReadAt(size_t call);
bool WaitAudioReadBlocked();
void ReleaseAudioRead();
void ReleaseAllAudioReads();
void SetAudioSampleValue(int16_t value);
// Nonzero fills TDM slot 1 (speaker reference) with a +/- square wave of this amplitude.
void SetAudioReferenceAmplitude(int16_t amplitude);
std::vector<InputOpenRecord> InputOpens();
size_t AfeFeedCount();
void* LastAfeFeedBuffer();
bool AfeFeedBufferReleased();
void ObserveAfeFeedBuffer(void* pointer);
void ObserveDelete(void* pointer);
void ResetAllocationObserver();
bool NetconnThreadInitialized();
size_t NetconnThreadInitCount();
std::vector<std::string> AudioInputEvents();
}  // namespace rodakos_test::voice_frontend
