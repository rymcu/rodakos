#pragma once

#include "phone_os/audio_volume_types.h"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <type_traits>
#include <vector>

namespace rodakos {

struct MqttVolumeOutputOps {
    void (*set_volume)(void* context, int volume) = nullptr;
    AudioVolumeResult (*apply_volume)(void* context, AudioVolumeOperation operation,
                                      int value) = nullptr;
    int (*get_volume)(const void* context) = nullptr;
};

struct MqttVolumeOutputBinding {
    void* context = nullptr;
    const MqttVolumeOutputOps* ops = nullptr;

    constexpr MqttVolumeOutputBinding() = default;
    constexpr MqttVolumeOutputBinding(std::nullptr_t) {}
    constexpr MqttVolumeOutputBinding(void* ctx, const MqttVolumeOutputOps* table)
        : context(ctx), ops(table) {}

    template <typename Service,
              typename = std::enable_if_t<!std::is_same_v<std::decay_t<Service>, void> &&
                                          !std::is_same_v<std::decay_t<Service>,
                                                          MqttVolumeOutputBinding>>>
    MqttVolumeOutputBinding(Service* service) : MqttVolumeOutputBinding(Bind(service)) {}

    explicit constexpr operator bool() const { return context != nullptr && ops != nullptr; }

    void SetVolume(int volume) const {
        if (context != nullptr && ops != nullptr && ops->set_volume != nullptr) {
            ops->set_volume(context, volume);
        }
    }

    AudioVolumeResult ApplyVolume(AudioVolumeOperation operation, int value) const {
        if (context != nullptr && ops != nullptr && ops->apply_volume != nullptr) {
            return ops->apply_volume(context, operation, value);
        }
        return {};
    }

    int Volume() const {
        if (context != nullptr && ops != nullptr && ops->get_volume != nullptr) {
            return ops->get_volume(context);
        }
        return 60;
    }

    template <typename Service>
    static MqttVolumeOutputBinding Bind(Service* service) {
        if (service == nullptr) return {};
        static const MqttVolumeOutputOps kOps{
            [](void* ctx, int volume) { (void)static_cast<Service*>(ctx)->SetVolume(volume); },
            [](void* ctx, AudioVolumeOperation operation, int value) {
                return static_cast<Service*>(ctx)->ApplyVolume(operation, value);
            },
            [](const void* ctx) { return static_cast<const Service*>(ctx)->volume(); },
        };
        return {service, &kOps};
    }
};

// The caller guards the authenticated MQTT epoch through the whole Handle call.
class MqttVolumeEffect {
public:
    explicit MqttVolumeEffect(MqttVolumeOutputBinding output);
    void ResetAuthority();
    std::string Handle(const std::string& payload, const std::string& device_key,
                       bool& volume_handled);

private:
    struct Entry {
        std::string effect_id;
        std::string request;
        std::string response;
    };
    MqttVolumeOutputBinding output_;
    std::mutex mutex_;
    uint64_t volume_shadow_version_ = 0;
    std::vector<Entry> ledger_;
};

}  // namespace rodakos
