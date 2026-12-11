#pragma once

#include <cstdint>

namespace rodakos {

enum class AudioVolumeOperation { kSet, kUp, kDown };

enum class AudioVolumeApplication { kDeferred, kCodecApplied, kUnverified };

struct AudioVolumeResult {
    bool accepted = false;
    int previous_volume = 60;
    int volume = 60;
    uint32_t configuration_revision = 0;
    AudioVolumeApplication application = AudioVolumeApplication::kUnverified;
};

}  // namespace rodakos
