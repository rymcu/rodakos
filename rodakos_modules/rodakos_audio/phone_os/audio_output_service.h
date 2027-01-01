#pragma once

#include <atomic>
#include <cstdint>
#include <optional>
#include <string>

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include "phone_os/audio_volume_types.h"
#include "rodakos_adapters/audio_codec_output.h"

namespace rodakos {

class AudioOutputService {
public:
    AudioOutputService();
    ~AudioOutputService();

    bool Init();
    void Deinit();

    // Temporary reservations survive a failed open until CloseForOwner restores
    // the DAC and staging buffer to their state at the first reservation.
    bool ReserveOwner(const char* owner, bool temporary = false);
    bool OpenForOwner(const char* owner,
                      uint32_t sample_rate,
                      uint16_t channels,
                      uint16_t bits_per_sample);
    void CloseForOwner(const char* owner);
    // A true attenuation result requires a changed PCM frame accepted by the DAC.
    bool WriteForOwner(const char* owner, const void* data, int bytes,
                       PlaybackDuck duck = PlaybackDuck::kOff, bool* attenuated = nullptr,
                       std::optional<uint32_t> duck_volume_epoch = std::nullopt);

    // Bounds the active owner's effective output volume without altering the
    // user's configured volume or revision. Cleared automatically on close or
    // owner transition; skips redundant codec I2C writes when effective gain
    // does not change.
    bool LimitVolumeForOwner(const char* owner, int ceiling);
    bool SetVolume(int volume);
    AudioVolumeResult ApplyVolume(AudioVolumeOperation operation, int value);
    int volume() const;
    int effective_volume() const;
    uint32_t duck_ineligible_epoch() const;

    bool IsReady() const;
    bool IsOpen();
    bool IsOpenForOwner(const char* owner);

private:
    enum class RestoreState : uint8_t { kNone, kCold, kReady, kBuffered };

    void CloseLocked(bool release_owner = true);
    void UpdateEffectiveVolumeLocked(int effective);

    SemaphoreHandle_t mutex_ = nullptr;
    RestoreState restore_ = RestoreState::kNone;
    std::atomic<int> volume_{60};
    std::atomic<int> effective_volume_{60};
    std::atomic<uint32_t> duck_ineligible_epoch_{0};
    int owner_ceiling_ = 100;
    int applied_effective_volume_ = -1;
    uint32_t configuration_revision_ = 0;
    std::string owner_;
    AudioCodecOutput output_;
};

}  // namespace rodakos
