#pragma once

#include "phone_os/battery_monitor.h"
#include "phone_os/mqtt_light_effect.h"
#include "phone_os/mqtt_volume_effect.h"

#include <array>
#include <cstddef>
#include <string>
#include <utility>

struct cJSON;

namespace rodakos {

class AudioOutputService;
class LightService;
class MqttOtaAppearanceHandler;
class VoiceWakeService;
struct VoiceWakeState;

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

    MqttShadowEffectsHandler(AudioOutputService* audio_output, BatteryStateProvider* battery_provider,
                             LightService* light_service);
    MqttShadowEffectsHandler(const MqttShadowEffectsHandler&) = delete;
    MqttShadowEffectsHandler& operator=(const MqttShadowEffectsHandler&) = delete;

    // Set before Start(); the worker reads the pointer without a lock.
    void SetVoiceWake(VoiceWakeService* voice_wake) { voice_wake_ = voice_wake; }
    VoiceWakeService* voice_wake() const { return voice_wake_; }
    void SetSensorProvider(MqttSensorStateProvider* sensor_provider) {
        sensor_provider_ = sensor_provider;
    }
    MqttSensorStateProvider* sensor_provider() const { return sensor_provider_; }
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
                                  const VoiceWakeState* voice_state, std::string& identity_report);
    // Called only after the report reached the outbox, so a failed publish is retried by the
    // next change check.
    void RecordIdentityReport(std::string identity_report) {
        last_identity_report_ = std::move(identity_report);
    }
    void ForgetIdentityReport() { last_identity_report_.clear(); }
    // Returns whether the current identity differs from the last published one, with the state
    // read for that check.
    bool ReadChangedIdentity(VoiceWakeState& state);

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

    void AddBattery(cJSON* root);
    void AddCapabilities(cJSON* root) const;
    void AddShadowSensors(cJSON* root);
    void AddTelemetrySensors(cJSON* root);

    AudioOutputService* audio_output_ = nullptr;
    BatteryStateProvider* battery_provider_ = nullptr;
    LightService* light_service_ = nullptr;
    VoiceWakeService* voice_wake_ = nullptr;
    MqttSensorStateProvider* sensor_provider_ = nullptr;
    bool battery_enabled_ = true;
    StoredCapabilities capabilities_;
    MqttVolumeEffect volume_effect_;
    MqttLightEffect light_effect_;
    BatteryMonitor fallback_battery_monitor_;
    std::string last_identity_report_;
};

}  // namespace rodakos
