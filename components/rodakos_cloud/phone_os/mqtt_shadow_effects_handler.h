#pragma once

#include "phone_os/battery_monitor.h"
#include "phone_os/mqtt_light_effect.h"
#include "phone_os/mqtt_volume_effect.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

struct cJSON;

namespace rodakos {

class LightService;
class MqttOtaAppearanceHandler;

enum class MqttVoiceIdentityMode {
    kPersistent,
    kTemporary,
};

struct MqttVoiceIdentityDesired {
    std::string name = "罗达克";
    std::string wake_word = "你好达克";
    std::string wake_command = "ni hao da ke";
    MqttVoiceIdentityMode mode = MqttVoiceIdentityMode::kPersistent;
    uint32_t revision = 1;
    int64_t expires_at_ms = 0;
};

struct MqttVoiceIdentityReport {
    std::string name;
    std::string wake_word;
    std::string wake_command;
    MqttVoiceIdentityMode mode = MqttVoiceIdentityMode::kPersistent;
    uint32_t revision = 1;
    int64_t expires_at_ms = 0;
    uint32_t revision_watermark = 0;
    bool active_confirmed = false;
    std::string status;
    std::string runtime_name;
    const char* model_name = "multinet5q8_cn";
    std::string error;
    bool assistant_active = false;
};

struct MqttVoiceIdentityOps {
    MqttVoiceIdentityReport (*read_state)(void* context) = nullptr;
    bool (*apply_desired)(void* context, const MqttVoiceIdentityDesired& desired,
                          std::string& error) = nullptr;
    void (*reject_desired)(void* context, const std::string& error) = nullptr;
};

struct MqttVoiceIdentityBinding {
    void* context = nullptr;
    const MqttVoiceIdentityOps* ops = nullptr;

    constexpr MqttVoiceIdentityBinding() = default;
    constexpr MqttVoiceIdentityBinding(std::nullptr_t) {}
    constexpr MqttVoiceIdentityBinding(void* ctx, const MqttVoiceIdentityOps* table)
        : context(ctx), ops(table) {}

    template <typename Service,
              typename = std::enable_if_t<!std::is_same_v<std::decay_t<Service>, void> &&
                                          !std::is_same_v<std::decay_t<Service>,
                                                          MqttVoiceIdentityBinding>>>
    MqttVoiceIdentityBinding(Service* service) : MqttVoiceIdentityBinding(Bind(service)) {}

    explicit constexpr operator bool() const { return context != nullptr && ops != nullptr; }

    MqttVoiceIdentityReport ReadState() const {
        if (context != nullptr && ops != nullptr && ops->read_state != nullptr) {
            return ops->read_state(context);
        }
        return {};
    }

    bool IsAssistantActive() const {
        return static_cast<bool>(*this) && ReadState().assistant_active;
    }

    bool ApplyDesired(const MqttVoiceIdentityDesired& desired, std::string& error) const {
        if (context != nullptr && ops != nullptr && ops->apply_desired != nullptr) {
            return ops->apply_desired(context, desired, error);
        }
        return false;
    }

    void RejectDesired(const std::string& error) const {
        if (context != nullptr && ops != nullptr && ops->reject_desired != nullptr) {
            ops->reject_desired(context, error);
        }
    }

    template <typename Service>
    static MqttVoiceIdentityBinding Bind(Service* service) {
        if (service == nullptr) return {};
        static const MqttVoiceIdentityOps kOps{
            [](void* ctx) {
                auto* svc = static_cast<Service*>(ctx);
                auto state = svc->GetState();
                using Status = decltype(state.status);
                using Mode = decltype(state.voice_identity.mode);
                MqttVoiceIdentityReport report;
                report.name = state.voice_identity.name;
                report.wake_word = state.voice_identity.wake_word;
                report.wake_command = state.voice_identity.wake_command;
                report.mode = state.voice_identity.mode == Mode::kTemporary
                                  ? MqttVoiceIdentityMode::kTemporary
                                  : MqttVoiceIdentityMode::kPersistent;
                report.revision = state.voice_identity.revision;
                report.expires_at_ms = state.voice_identity.expires_at_ms;
                report.revision_watermark = state.voice_identity_revision_watermark;
                report.active_confirmed = state.voice_identity_active_confirmed;
                report.status = state.voice_identity_status;
                report.runtime_name = state.runtime_name;
#if defined(CONFIG_SR_MN_CN_MULTINET7_QUANT) && CONFIG_SR_MN_CN_MULTINET7_QUANT
                report.model_name = "multinet7_cn";
#else
                report.model_name = "multinet5q8_cn";
#endif
                report.error = state.voice_identity_error;
                report.assistant_active = (state.status == Status::kAssistantActive);
                return report;
            },
            [](void* ctx, const MqttVoiceIdentityDesired& desired, std::string& error) {
                auto* svc = static_cast<Service*>(ctx);
                using State = decltype(svc->GetState());
                using Config = decltype(std::declval<State&>().voice_identity);
                using Mode = decltype(std::declval<Config&>().mode);
                Config raw{};
                raw.name = desired.name;
                raw.wake_word = desired.wake_word;
                raw.wake_command = desired.wake_command;
                raw.mode = desired.mode == MqttVoiceIdentityMode::kTemporary ? Mode::kTemporary
                                                                             : Mode::kPersistent;
                raw.revision = desired.revision;
                raw.expires_at_ms = desired.expires_at_ms;
                Config normalized{};
                if (!NormalizeVoiceIdentityConfig(raw, normalized, error)) {
                    svc->RejectVoiceIdentity(error);
                    return false;
                }
                return svc->ApplyVoiceIdentity(normalized, error);
            },
            [](void* ctx, const std::string& error) {
                static_cast<Service*>(ctx)->RejectVoiceIdentity(error);
            },
        };
        return {service, &kOps};
    }
};

struct MqttNodeCapabilities {
    const char* profile = nullptr;
    const char* ota_mode = nullptr;
    const char* const* features = nullptr;
    size_t feature_count = 0;
};

struct MqttTempHumidityReport {
    bool present = false;
    bool valid = false;
    const char* status = "offline";
    const char* model = nullptr;
    const char* address = nullptr;
    double temperature_c = 0.0;
    double humidity_rh = 0.0;
};

class MqttSensorStateProvider {
public:
    virtual ~MqttSensorStateProvider() = default;
    virtual MqttTempHumidityReport ReadTempHumidity() = 0;
};

// Strict object check shared by desired shadow and command parsing: at most 256 named fields,
// none repeated.
bool HasUniqueMqttJsonKeys(const cJSON* object);

struct MqttUserShadowContributor {
    void* context = nullptr;
    // Invoked on the MQTT worker with the inner "desired" JSON object for non-correlated frames.
    // Return true when an immediate shadow report should be published by the worker; async actor
    // bridges enqueue the delta to app_main, return false, and call RequestShadowReport() after
    // applying on app_main.
    bool (*apply_desired)(void* context, const cJSON* desired_object) = nullptr;
    void (*add_reported)(void* context, cJSON* reported_root) = nullptr;
};

struct MqttUserTelemetryContributor {
    void* context = nullptr;
    void (*add_telemetry)(void* context, cJSON* telemetry_root) = nullptr;
};

// The device shadow and correlated effect side of the MQTT service: desired volume, light and
// voice identity, the volume and light effect ledgers, and the reported and telemetry device
// state. The transport still matches generation, epoch and effect authority, holds the MQTT
// state lock across the effect apply, queues receipts and publishes.
class MqttShadowEffectsHandler {
public:
    // A parsed desired frame. It owns the parsed tree, so the domain step after the locked
    // effect step reads the same document the effect step was scoped by.
    class DesiredFrame {
    public:
        DesiredFrame() = default;
        ~DesiredFrame();
        DesiredFrame(const DesiredFrame&) = delete;
        DesiredFrame& operator=(const DesiredFrame&) = delete;

    private:
        friend class MqttShadowEffectsHandler;
        cJSON* root_ = nullptr;
        const cJSON* schema_ = nullptr;
        bool correlated_ = false;
    };

    MqttShadowEffectsHandler(MqttVolumeOutputBinding audio_output,
                             BatteryStateProvider* battery_provider,
                             LightService* light_service);
    MqttShadowEffectsHandler(const MqttShadowEffectsHandler&) = delete;
    MqttShadowEffectsHandler& operator=(const MqttShadowEffectsHandler&) = delete;

    // Set before Start(); the worker reads the binding without a lock.
    void SetVoiceWake(MqttVoiceIdentityBinding voice_wake) { voice_wake_ = voice_wake; }
    const MqttVoiceIdentityBinding& voice_wake() const { return voice_wake_; }
    void SetSensorProvider(MqttSensorStateProvider* sensor_provider) {
        sensor_provider_ = sensor_provider;
    }
    MqttSensorStateProvider* sensor_provider() const { return sensor_provider_; }
    void SetUserShadowContributor(const MqttUserShadowContributor& contributor) {
        user_shadow_ = contributor;
    }
    const MqttUserShadowContributor& user_shadow_contributor() const { return user_shadow_; }
    void SetUserTelemetryContributor(const MqttUserTelemetryContributor& contributor) {
        user_telemetry_ = contributor;
    }
    const MqttUserTelemetryContributor& user_telemetry_contributor() const {
        return user_telemetry_;
    }
    void SetNodeCapabilities(const MqttNodeCapabilities& capabilities);
    void ClearNodeCapabilities();
    void SetBatteryEnabled(bool enabled) { battery_enabled_ = enabled; }
    bool battery_enabled() const { return battery_enabled_; }

    // Rejects oversized, deep, non-object, duplicate-field or duplicate-metadata frames.
    static bool ParseDesired(const std::string& payload, DesiredFrame& frame);

    // Runs only while the caller holds the MQTT state lock and has matched the frame to the
    // current client generation, connection epoch and active effect authority, so no reset or
    // reconnect can fall between the scope check and the ledger write. A correlated frame grants
    // only its named effect; ordinary desired fields cannot fall through into another domain,
    // even when the metadata is malformed. Returns the receipt to queue, if any.
    std::string ApplyEffectsLocked(const DesiredFrame& frame, const std::string& payload,
                                   const std::string& device_key);
    // Clears both effect ledgers; the caller holds the MQTT state lock.
    void ResetAuthorityLocked();

    // Applies the ordinary desired domains after the effect step and returns whether a shadow
    // report is due. A correlated frame never reaches them and always asks for a report.
    bool ApplyDesiredDomains(const DesiredFrame& frame, MqttOtaAppearanceHandler& appearance);

    // Worker-only. voice_state replaces a fresh voice read when the caller already holds one.
    std::string BuildShadowReport(const MqttOtaAppearanceHandler& appearance,
                                  const MqttVoiceIdentityReport* voice_state,
                                  std::string& identity_report);
    // Called only after the report reached the outbox, so a failed publish is retried by the
    // next change check.
    void RecordIdentityReport(std::string identity_report) {
        last_identity_report_ = std::move(identity_report);
    }
    void ForgetIdentityReport() { last_identity_report_.clear(); }
    // Returns whether the current identity differs from the last published one, with the state
    // read for that check.
    bool ReadChangedIdentity(MqttVoiceIdentityReport& state);

    void AddTelemetry(cJSON* root);

private:
    struct StoredCapabilities {
        static constexpr size_t kMaxFeatures = 12;
        static constexpr size_t kMaxTextBytes = 40;
        bool configured = false;
        char profile[kMaxTextBytes] = {};
        char ota_mode[kMaxTextBytes] = {};
        std::array<std::array<char, kMaxTextBytes>, kMaxFeatures> features{};
        size_t feature_count = 0;
    };

    // An injected provider is only borrowed. Without one the handler owns a single in-place
    // BatteryMonitor; each monitor holds a mutex, so the two never coexist.
    using BatteryStorage = std::variant<BatteryStateProvider*, BatteryMonitor>;
    static BatteryStorage MakeBatteryStorage(BatteryStateProvider* battery_provider);

    void AddBattery(cJSON* root);
    void AddCapabilities(cJSON* root) const;
    void AddShadowSensors(cJSON* root);
    void AddTelemetrySensors(cJSON* root);

    MqttVolumeOutputBinding audio_output_;
    LightService* light_service_ = nullptr;
    MqttVoiceIdentityBinding voice_wake_;
    MqttSensorStateProvider* sensor_provider_ = nullptr;
    MqttUserShadowContributor user_shadow_{};
    MqttUserTelemetryContributor user_telemetry_{};
    bool battery_enabled_ = true;
    StoredCapabilities capabilities_;
    MqttVolumeEffect volume_effect_;
    MqttLightEffect light_effect_;
    BatteryStorage battery_;
    std::string last_identity_report_;
};

}  // namespace rodakos
