#include "phone_os/audio_output_service.h"

#include <algorithm>
#include <limits>

#include <esp_log.h>

namespace rodakos {
namespace {
constexpr const char* TAG = "AudioOutputService";
}

AudioOutputService::AudioOutputService() {
    mutex_ = xSemaphoreCreateMutex();
}

AudioOutputService::~AudioOutputService() {
    Deinit();
    if (mutex_ != nullptr) {
        vSemaphoreDelete(mutex_);
        mutex_ = nullptr;
    }
}

bool AudioOutputService::Init() {
    bool initialized_now = false;
    if (mutex_ != nullptr) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
    }
    if (!initialized_) {
        initialized_ = output_.Init();
        initialized_now = initialized_;
    }
    const bool initialized = initialized_;
    if (mutex_ != nullptr) {
        xSemaphoreGive(mutex_);
    }
    if (initialized_now) {
        ESP_LOGI(TAG, "Audio output initialized");
    }
    return initialized;
}

void AudioOutputService::Deinit() {
    if (mutex_ != nullptr) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
    }
    CloseLocked();
    if (initialized_) {
        output_.Deinit();
        initialized_ = false;
        ESP_LOGI(TAG, "Audio output deinitialized");
    }
    if (mutex_ != nullptr) {
        xSemaphoreGive(mutex_);
    }
}

bool AudioOutputService::ReserveOwner(const char* owner, bool temporary) {
    if (owner == nullptr || owner[0] == '\0' || mutex_ == nullptr) {
        return false;
    }

    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool available = owner_.empty() || owner_ == owner;
    const std::string active_owner = owner_;
    if (available) {
        if (owner_ != owner) {
            owner_ceiling_ = 100;
            applied_effective_volume_ = -1;
        }
        owner_ = owner;
        if (temporary) {
            deinit_on_close_ = !initialized_;
            release_buffer_on_close_ = !output_.HasFrameBuffer();
        }
    }
    xSemaphoreGive(mutex_);
    if (!available) {
        ESP_LOGW(TAG, "Audio output busy: owner=%s requested_by=%s",
                 active_owner.c_str(), owner);
    }
    return available;
}

bool AudioOutputService::OpenForOwner(const char* owner,
                                      uint32_t sample_rate,
                                      uint16_t channels,
                                      uint16_t bits_per_sample) {
    if (owner == nullptr || owner[0] == '\0') {
        return false;
    }
    if (!Init()) {
        return false;
    }

    bool ok = false;
    if (mutex_ != nullptr) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
    }
    if (owner_.empty() || owner_ == owner) {
        if (owner_ != owner) {
            owner_ceiling_ = 100;
            applied_effective_volume_ = -1;
        }
        const int effective =
            std::min(owner_ceiling_, volume_.load(std::memory_order_relaxed));
        ok = output_.Open(sample_rate, channels, bits_per_sample, effective);
        if (ok) {
            owner_ = owner;
            applied_effective_volume_ = effective;
        } else if (!output_.IsOpen()) {
            CloseLocked();
        }
    }
    if (mutex_ != nullptr) {
        xSemaphoreGive(mutex_);
    }
    return ok;
}

void AudioOutputService::CloseForOwner(const char* owner) {
    if (owner == nullptr || owner[0] == '\0') {
        return;
    }
    if (mutex_ != nullptr) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
    }
    if (owner_ == owner) {
        CloseLocked();
    }
    if (mutex_ != nullptr) {
        xSemaphoreGive(mutex_);
    }
}

bool AudioOutputService::WriteForOwner(const char* owner, const void* data, int bytes) {
    if (owner == nullptr || owner[0] == '\0' || data == nullptr || bytes <= 0) {
        return false;
    }

    if (mutex_ != nullptr) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
    }
    const bool ok = owner_ == owner && output_.Write(data, bytes);
    if (mutex_ != nullptr) {
        xSemaphoreGive(mutex_);
    }
    return ok;
}

bool AudioOutputService::LimitVolumeForOwner(const char* owner, int ceiling) {
    if (owner == nullptr || owner[0] == '\0' || mutex_ == nullptr ||
        ceiling < 0 || ceiling > 100) {
        return false;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    bool ok = false;
    if (owner_ == owner && output_.IsOpen()) {
        const int effective =
            std::min(ceiling, volume_.load(std::memory_order_relaxed));
        if (effective == applied_effective_volume_) {
            owner_ceiling_ = ceiling;
            ok = true;
        } else if (output_.SetVolume(effective)) {
            owner_ceiling_ = ceiling;
            applied_effective_volume_ = effective;
            ok = true;
        }
    }
    xSemaphoreGive(mutex_);
    return ok;
}

bool AudioOutputService::SetVolume(int volume) {
    return ApplyVolume(AudioVolumeOperation::kSet, std::clamp(volume, 0, 100)).accepted;
}

AudioVolumeResult AudioOutputService::ApplyVolume(AudioVolumeOperation operation, int value) {
    AudioVolumeResult result;
    if (mutex_ == nullptr) {
        return result;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const int current_volume = volume_.load(std::memory_order_relaxed);
    result.previous_volume = current_volume;
    result.volume = current_volume;
    result.configuration_revision = configuration_revision_;

    int requested = current_volume;
    bool valid = false;
    switch (operation) {
        case AudioVolumeOperation::kSet:
            valid = value >= 0 && value <= 100;
            requested = value;
            break;
        case AudioVolumeOperation::kUp:
            valid = value >= 1 && value <= 100;
            if (valid) requested = std::min(100, current_volume + value);
            break;
        case AudioVolumeOperation::kDown:
            valid = value >= 1 && value <= 100;
            if (valid) requested = std::max(0, current_volume - value);
            break;
    }

    if (valid && configuration_revision_ != std::numeric_limits<uint32_t>::max()) {
        const bool open = output_.IsOpen();
        const int effective = std::min(owner_ceiling_, requested);
        const bool skip_capped_write =
            open && owner_ceiling_ < 100 && effective == applied_effective_volume_;
        if (!open || skip_capped_write || output_.SetVolume(effective)) {
            if (open) {
                applied_effective_volume_ = effective;
            }
            // 同一锁区生成回执；不能在另一次查询时推断本次写入是否经过 codec。
            volume_.store(requested, std::memory_order_release);
            ++configuration_revision_;
            result.accepted = true;
            result.volume = requested;
            result.configuration_revision = configuration_revision_;
            result.application =
                (open && effective == requested) ? AudioVolumeApplication::kCodecApplied
                                                 : AudioVolumeApplication::kDeferred;
        }
    }
    xSemaphoreGive(mutex_);
    return result;
}

int AudioOutputService::volume() const {
    return volume_.load(std::memory_order_acquire);
}

bool AudioOutputService::IsOpen() {
    if (mutex_ == nullptr) {
        return false;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool open = output_.IsOpen();
    xSemaphoreGive(mutex_);
    return open;
}

bool AudioOutputService::IsOpenForOwner(const char* owner) {
    if (owner == nullptr || owner[0] == '\0' || mutex_ == nullptr) {
        return false;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool open = owner_ == owner && output_.IsOpen();
    xSemaphoreGive(mutex_);
    return open;
}

void AudioOutputService::CloseLocked() {
    output_.Close();
    if (deinit_on_close_) {
        output_.Deinit();
        initialized_ = false;
    } else if (release_buffer_on_close_) {
        output_.ReleaseIdleFrameBuffer();
    }
    deinit_on_close_ = false;
    release_buffer_on_close_ = false;
    owner_.clear();
    owner_ceiling_ = 100;
    applied_effective_volume_ = -1;
}

}  // namespace rodakos
