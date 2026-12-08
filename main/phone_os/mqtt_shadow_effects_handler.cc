#include "phone_os/mqtt_shadow_effects_handler.h"

#if !(defined(RODAKOS_HEADLESS) && RODAKOS_HEADLESS)
#include "phone_os/audio_output_service.h"
#endif
#include "phone_os/light_service.h"
#include "phone_os/mqtt_ota_appearance_handler.h"
#include "phone_os/realtime_voice_contract.h"
#if !(defined(RODAKOS_HEADLESS) && RODAKOS_HEADLESS)
#include "phone_os/voice_wake_service.h"
#endif

#include <cJSON.h>
#include <esp_app_desc.h>
#include <esp_log.h>

#include <cmath>
#include <cstring>
#include <utility>

namespace rodakos {
namespace {
// Keeps the service tag so shadow diagnostics read the same as before the split.
constexpr const char* TAG = "UnifiedMqtt";
constexpr double kMinWireTemperatureC = -40.0;
constexpr double kMaxWireTemperatureC = 125.0;
constexpr double kMinWireHumidityRh = 0.0;
constexpr double kMaxWireHumidityRh = 100.0;

void CopyBoundedCString(char* dest, size_t capacity, const char* source) {
    if (dest == nullptr || capacity == 0) {
        return;
    }
    dest[0] = '\0';
    if (source == nullptr) {
        return;
    }
    const size_t len = std::strlen(source);
    const size_t copy_len = len < (capacity - 1) ? len : (capacity - 1);
    std::memcpy(dest, source, copy_len);
    dest[copy_len] = '\0';
}

double RoundWireSensorTenths(double value) {
    const double rounded = std::round(value * 10.0) / 10.0;
    return rounded == 0.0 ? 0.0 : rounded;
}

bool HasValidTempHumidityNumbers(const MqttTempHumidityReport& report) {
    return report.present && report.valid &&
           std::isfinite(report.temperature_c) &&
           std::isfinite(report.humidity_rh) &&
           report.temperature_c >= kMinWireTemperatureC &&
           report.temperature_c <= kMaxWireTemperatureC &&
           report.humidity_rh >= kMinWireHumidityRh &&
           report.humidity_rh <= kMaxWireHumidityRh;
}

const char* NormalizeSensorWireStatus(const MqttTempHumidityReport& report, bool valid_numbers) {
    if (valid_numbers) {
        return "ok";
    }
    if (report.status != nullptr && std::strcmp(report.status, "error") == 0) {
        return "error";
    }
    return "offline";
}

std::string EncodeJson(cJSON* root) {
    char* text = cJSON_PrintUnformatted(root);
    if (text == nullptr) {
        return "{}";
    }
    std::string result(text);
    cJSON_free(text);
    return result;
}

#if !(defined(RODAKOS_HEADLESS) && RODAKOS_HEADLESS)
bool ParseVoiceIdentityDesired(const cJSON* source, VoiceIdentityConfig& config,
                                std::string& error) {
    if (!HasUniqueMqttJsonKeys(source)) {
        error = "voice identity must be an object with unique fields";
        return false;
    }
    config = DefaultVoiceIdentityConfig();
    for (const auto& field : {std::pair<const char*, std::string*>{"name", &config.name},
            {"wakeWord", &config.wake_word}, {"wakeCommand", &config.wake_command}}) {
        const auto* value = cJSON_GetObjectItemCaseSensitive(source, field.first);
        if (value == nullptr) continue;
        if (!cJSON_IsString(value)) {
            error = "voice identity text fields must be strings";
            return false;
        }
        *field.second = value->valuestring;
    }
    const auto* mode = cJSON_GetObjectItemCaseSensitive(source, "mode");
    if (mode != nullptr) {
        if (!cJSON_IsString(mode) || (std::strcmp(mode->valuestring, "persistent") != 0 &&
                                      std::strcmp(mode->valuestring, "temporary") != 0)) {
            error = "voice identity mode is invalid";
            return false;
        }
        if (std::strcmp(mode->valuestring, "temporary") == 0)
            config.mode = VoiceIdentityApplyMode::kTemporary;
    }
    const auto* revision = cJSON_GetObjectItemCaseSensitive(source, "revision");
    if (revision != nullptr) {
        if (!cJSON_IsNumber(revision) || !std::isfinite(revision->valuedouble) ||
            revision->valuedouble < 1 || revision->valuedouble > 4294967295.0 ||
            std::floor(revision->valuedouble) != revision->valuedouble) {
            error = "voice identity revision must be a positive uint32 integer";
            return false;
        }
        config.revision = static_cast<uint32_t>(revision->valuedouble);
    }
    const auto* expiry = cJSON_GetObjectItemCaseSensitive(source, "expiresAtMs");
    if (expiry != nullptr) {
        if (!cJSON_IsNumber(expiry) || !std::isfinite(expiry->valuedouble) ||
            expiry->valuedouble < 0 || expiry->valuedouble > 9007199254740991.0 ||
            std::floor(expiry->valuedouble) != expiry->valuedouble) {
            error = "voice identity expiry must be a safe Unix millisecond integer";
            return false;
        }
        config.expires_at_ms = static_cast<int64_t>(expiry->valuedouble);
    }
    VoiceIdentityConfig normalized;
    if (!NormalizeVoiceIdentityConfig(config, normalized, error)) return false;
    config = std::move(normalized);
    return true;
}

cJSON* BuildVoiceIdentityReport(const VoiceWakeState& state) {
    const auto& identity = state.voice_identity;
    cJSON* report = cJSON_CreateObject();
    cJSON_AddStringToObject(report, "name", identity.name.c_str());
    cJSON_AddStringToObject(report, "wakeWord", identity.wake_word.c_str());
    cJSON_AddStringToObject(report, "wakeCommand", identity.wake_command.c_str());
    cJSON_AddStringToObject(report, "mode",
        identity.mode == VoiceIdentityApplyMode::kTemporary ? "temporary" : "persistent");
    cJSON_AddNumberToObject(report, "revision", identity.revision);
    if (identity.expires_at_ms > 0)
        cJSON_AddNumberToObject(report, "expiresAtMs", identity.expires_at_ms);
    cJSON_AddNumberToObject(report, "revisionWatermark", state.voice_identity_revision_watermark);
    cJSON_AddBoolToObject(report, "activeConfirmed", state.voice_identity_active_confirmed);
    cJSON_AddStringToObject(report, "status", state.voice_identity_status.c_str());
    cJSON_AddStringToObject(report, "runtime", state.runtime_name.c_str());
#if CONFIG_SR_MN_CN_MULTINET7_QUANT
    cJSON_AddStringToObject(report, "model", "multinet7_cn");
#else
    cJSON_AddStringToObject(report, "model", "multinet5q8_cn");
#endif
    if (!state.voice_identity_error.empty())
        cJSON_AddStringToObject(report, "error", state.voice_identity_error.c_str());
    return report;
}
#endif
}  // namespace

bool HasUniqueMqttJsonKeys(const cJSON* object) {
    if (!cJSON_IsObject(object)) return false;
    size_t count = 0;
    for (const cJSON* item = object->child; item != nullptr; item = item->next)
        if (++count > 256 || item->string == nullptr) return false;
    for (const cJSON* item = object->child; item != nullptr; item = item->next)
        for (const cJSON* next = item->next; next != nullptr; next = next->next)
            if (std::strcmp(item->string, next->string) == 0) return false;
    return true;
}

MqttShadowEffectsHandler::DesiredFrame::~DesiredFrame() {
    cJSON_Delete(root_);
}

MqttShadowEffectsHandler::MqttShadowEffectsHandler(AudioOutputService* audio_output,
                                                   BatteryStateProvider* battery_provider,
                                                   LightService* light_service)
    : audio_output_(audio_output),
      battery_provider_(battery_provider),
      light_service_(light_service),
      volume_effect_(audio_output),
      light_effect_(light_service) {}

void MqttShadowEffectsHandler::SetNodeCapabilities(const MqttNodeCapabilities& capabilities) {
    capabilities_ = {};
    if (capabilities.profile == nullptr || capabilities.profile[0] == '\0' ||
        capabilities.ota_mode == nullptr || capabilities.ota_mode[0] == '\0') {
        return;
    }
    CopyBoundedCString(capabilities_.profile, sizeof(capabilities_.profile), capabilities.profile);
    CopyBoundedCString(capabilities_.ota_mode, sizeof(capabilities_.ota_mode), capabilities.ota_mode);
    if (capabilities.features != nullptr) {
        for (size_t i = 0; i < capabilities.feature_count &&
                           capabilities_.feature_count < StoredCapabilities::kMaxFeatures;
             ++i) {
            const char* feature = capabilities.features[i];
            if (feature == nullptr || feature[0] == '\0') {
                continue;
            }
            CopyBoundedCString(capabilities_.features[capabilities_.feature_count].data(),
                               StoredCapabilities::kMaxTextBytes, feature);
            ++capabilities_.feature_count;
        }
    }
    capabilities_.configured = true;
}

void MqttShadowEffectsHandler::ClearNodeCapabilities() {
    capabilities_ = {};
}

bool MqttShadowEffectsHandler::ParseDesired(const std::string& payload, DesiredFrame& frame) {
    if (payload.size() > 256 * 1024 || !IsBoundedRealtimeVoiceControlJson(payload, 16)) return false;
    cJSON* root = cJSON_ParseWithLengthOpts(payload.c_str(), payload.size() + 1, nullptr, true);
    if (!HasUniqueMqttJsonKeys(root)) {
        cJSON_Delete(root);
        return false;
    }
    const cJSON* meta = cJSON_GetObjectItemCaseSensitive(root, "_meta");
    if (meta != nullptr && !HasUniqueMqttJsonKeys(meta)) {
        cJSON_Delete(root);
        return false;
    }
    const cJSON* correlation = cJSON_GetObjectItemCaseSensitive(meta, "rodak/deviceEffect");
    cJSON_Delete(frame.root_);
    frame.root_ = root;
    frame.schema_ = cJSON_GetObjectItemCaseSensitive(correlation, "schema");
    frame.correlated_ = correlation != nullptr || (meta != nullptr && !cJSON_IsObject(meta));
    return true;
}

std::string MqttShadowEffectsHandler::ApplyEffectsLocked(const DesiredFrame& frame,
                                                         const std::string& payload,
                                                         const std::string& device_key) {
    std::string receipt;
    bool volume_handled = false;
    const cJSON* schema = frame.schema_;
    if (!frame.correlated_) {
        volume_effect_.Handle(payload, device_key, volume_handled);
        light_effect_.Handle(payload, device_key);
    } else if (cJSON_IsString(schema) && schema->valuestring != nullptr) {
        if (std::strcmp(schema->valuestring, "rodak.mqtt-volume-effect.v1") == 0)
            receipt = volume_effect_.Handle(payload, device_key, volume_handled);
        else if (std::strcmp(schema->valuestring, "rodak.mqtt-light-effect.v1") == 0)
            receipt = light_effect_.Handle(payload, device_key);
    }
    return receipt;
}

void MqttShadowEffectsHandler::ResetAuthorityLocked() {
    volume_effect_.ResetAuthority();
    light_effect_.ResetAuthority();
}

bool MqttShadowEffectsHandler::ApplyDesiredDomains(const DesiredFrame& frame,
                                                   MqttOtaAppearanceHandler& appearance_handler) {
    if (frame.correlated_) return true;
    cJSON* root = frame.root_;
    cJSON* desired = cJSON_GetObjectItemCaseSensitive(root, "desired");
    if (!cJSON_IsObject(desired)) {
        cJSON* state = cJSON_GetObjectItemCaseSensitive(root, "state");
        desired = cJSON_IsObject(state)
                      ? cJSON_GetObjectItemCaseSensitive(state, "desired")
                      : nullptr;
    }
    cJSON* volume = cJSON_IsObject(desired)
                        ? cJSON_GetObjectItemCaseSensitive(desired, "volume")
                        : nullptr;
    const bool appearance = appearance_handler.ApplyDesired(desired);
    cJSON* light = cJSON_IsObject(desired)
                       ? cJSON_GetObjectItemCaseSensitive(desired, "light")
                       : nullptr;
    cJSON* voice_identity = cJSON_IsObject(desired)
                                ? cJSON_GetObjectItemCaseSensitive(desired, "voice_identity")
                                : nullptr;
#if !(defined(RODAKOS_HEADLESS) && RODAKOS_HEADLESS)
    bool voice_identity_changed = false;
    if (voice_identity != nullptr && voice_wake_ != nullptr) {
        VoiceIdentityConfig config;
        std::string error;
        if (!ParseVoiceIdentityDesired(voice_identity, config, error)) {
            voice_wake_->RejectVoiceIdentity(error);
        } else {
            voice_identity_changed = voice_wake_->ApplyVoiceIdentity(config, error);
        }
        if (!voice_identity_changed) {
            ESP_LOGW(TAG, "Rejected desired voice identity: %s", error.c_str());
        }
    }
#endif
    return cJSON_IsNumber(volume) || cJSON_IsObject(light) || voice_identity != nullptr || appearance;
}

bool MqttShadowEffectsHandler::ReadChangedIdentity(VoiceWakeState& state) {
#if !(defined(RODAKOS_HEADLESS) && RODAKOS_HEADLESS)
    if (voice_wake_ == nullptr) return false;
    state = voice_wake_->GetState();
    cJSON* report = BuildVoiceIdentityReport(state);
    const std::string encoded = EncodeJson(report);
    cJSON_Delete(report);
    return encoded != last_identity_report_;
#else
    (void)state;
    return false;
#endif
}

std::string MqttShadowEffectsHandler::BuildShadowReport(
    const MqttOtaAppearanceHandler& appearance, const VoiceWakeState* voice_state,
    std::string& identity_report) {
    const esp_app_desc_t* app = esp_app_get_description();
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "firmware", app != nullptr ? app->version : "unknown");
    appearance.AddReported(root);
#if !(defined(RODAKOS_HEADLESS) && RODAKOS_HEADLESS)
    if (audio_output_ != nullptr) {
        cJSON_AddNumberToObject(root, "volume", audio_output_->volume());
    }
#endif
    if (light_service_ != nullptr) {
        LightState light;
        if (light_service_->GetLight(0, light)) {
            cJSON* light_json = cJSON_CreateObject();
            cJSON_AddStringToObject(light_json, "id", light.id.c_str());
            cJSON_AddBoolToObject(light_json, "available", light.available);
            cJSON_AddNumberToObject(light_json, "last_error", light.last_error);
            cJSON_AddNumberToObject(light_json, "configurationRevision", light.configuration_revision);
            cJSON_AddStringToObject(light_json, "application",
                light.application == LightApplication::kDriverApplied ? "driver-applied" : "unverified");
            cJSON_AddBoolToObject(light_json, "enabled", light.enabled);
            cJSON_AddNumberToObject(light_json, "brightness", light.brightness_percent);
            cJSON* color = cJSON_CreateObject();
            cJSON_AddNumberToObject(color, "r", light.color.red);
            cJSON_AddNumberToObject(color, "g", light.color.green);
            cJSON_AddNumberToObject(color, "b", light.color.blue);
            cJSON_AddItemToObject(light_json, "color", color);
            cJSON_AddItemToObject(root, "light", light_json);
        }
    }
    AddBattery(root);
    AddCapabilities(root);
    AddShadowSensors(root);
    identity_report.clear();
#if !(defined(RODAKOS_HEADLESS) && RODAKOS_HEADLESS)
    if (voice_wake_ != nullptr) {
        const VoiceWakeState state = voice_state != nullptr ? *voice_state : voice_wake_->GetState();
        cJSON* identity_json = BuildVoiceIdentityReport(state);
        identity_report = EncodeJson(identity_json);
        cJSON_AddItemToObject(root, "voice_identity", identity_json);
    }
#else
    (void)voice_state;
#endif
    const std::string payload = EncodeJson(root);
    cJSON_Delete(root);
    return payload;
}

void MqttShadowEffectsHandler::AddTelemetry(cJSON* root) {
#if !(defined(RODAKOS_HEADLESS) && RODAKOS_HEADLESS)
    if (audio_output_ != nullptr) {
        cJSON_AddNumberToObject(root, "volume", audio_output_->volume());
    }
#endif
    AddBattery(root);
    AddTelemetrySensors(root);
}

void MqttShadowEffectsHandler::AddBattery(cJSON* root) {
    if (!battery_enabled_) {
        return;
    }
    if (battery_provider_ == nullptr && capabilities_.configured &&
        std::strcmp(capabilities_.profile, "headless-aiot") == 0) {
        return;
    }
    const BatterySnapshot battery = battery_provider_ != nullptr
                                        ? battery_provider_->Read()
                                        : fallback_battery_monitor_.Read();
    if (battery.level_percent >= 0) {
        cJSON_AddNumberToObject(root, "battery", battery.level_percent);
    }
    if (battery.charging_valid) {
        cJSON_AddBoolToObject(root, "charging", battery.charging);
    }
}

void MqttShadowEffectsHandler::AddCapabilities(cJSON* root) const {
    if (!capabilities_.configured) {
        return;
    }
    cJSON* capabilities_json = cJSON_CreateObject();
    cJSON_AddStringToObject(capabilities_json, "profile", capabilities_.profile);
    cJSON_AddStringToObject(capabilities_json, "ota_mode", capabilities_.ota_mode);
    cJSON* features_json = cJSON_CreateArray();
    for (size_t i = 0; i < capabilities_.feature_count; ++i) {
        cJSON_AddItemToArray(features_json,
                             cJSON_CreateString(capabilities_.features[i].data()));
    }
    cJSON_AddItemToObject(capabilities_json, "features", features_json);
    cJSON_AddItemToObject(root, "capabilities", capabilities_json);
}

void MqttShadowEffectsHandler::AddShadowSensors(cJSON* root) {
    if (sensor_provider_ == nullptr) {
        return;
    }
    const MqttTempHumidityReport report = sensor_provider_->ReadTempHumidity();
    if (!report.present) {
        return;
    }
    const bool valid_numbers = HasValidTempHumidityNumbers(report);
    cJSON* sensors_json = cJSON_CreateObject();
    cJSON* temp_humidity_json = cJSON_CreateObject();
    cJSON_AddStringToObject(temp_humidity_json, "status",
                            NormalizeSensorWireStatus(report, valid_numbers));
    if (report.model != nullptr && report.model[0] != '\0') {
        cJSON_AddStringToObject(temp_humidity_json, "model", report.model);
    }
    if (report.address != nullptr && report.address[0] != '\0') {
        cJSON_AddStringToObject(temp_humidity_json, "address", report.address);
    }
    if (valid_numbers) {
        const double temp = RoundWireSensorTenths(report.temperature_c);
        const double hum = RoundWireSensorTenths(report.humidity_rh);
        cJSON_AddNumberToObject(sensors_json, "temperature_c", temp);
        cJSON_AddNumberToObject(sensors_json, "humidity_rh", hum);
        cJSON_AddNumberToObject(temp_humidity_json, "temperature_c", temp);
        cJSON_AddNumberToObject(temp_humidity_json, "humidity_rh", hum);
    }
    cJSON_AddItemToObject(sensors_json, "temp_humidity", temp_humidity_json);
    cJSON_AddItemToObject(root, "sensors", sensors_json);
}

void MqttShadowEffectsHandler::AddTelemetrySensors(cJSON* root) {
    if (sensor_provider_ == nullptr) {
        return;
    }
    const MqttTempHumidityReport report = sensor_provider_->ReadTempHumidity();
    if (!HasValidTempHumidityNumbers(report)) {
        return;
    }
    const double temp = RoundWireSensorTenths(report.temperature_c);
    const double hum = RoundWireSensorTenths(report.humidity_rh);
    cJSON* sensors_json = cJSON_CreateObject();
    cJSON_AddNumberToObject(sensors_json, "temperature_c", temp);
    cJSON_AddNumberToObject(sensors_json, "humidity_rh", hum);
    cJSON* temp_humidity_json = cJSON_CreateObject();
    cJSON_AddStringToObject(temp_humidity_json, "status", "ok");
    if (report.model != nullptr && report.model[0] != '\0') {
        cJSON_AddStringToObject(temp_humidity_json, "model", report.model);
    }
    if (report.address != nullptr && report.address[0] != '\0') {
        cJSON_AddStringToObject(temp_humidity_json, "address", report.address);
    }
    cJSON_AddNumberToObject(temp_humidity_json, "temperature_c", temp);
    cJSON_AddNumberToObject(temp_humidity_json, "humidity_rh", hum);
    cJSON_AddItemToObject(sensors_json, "temp_humidity", temp_humidity_json);
    cJSON_AddItemToObject(root, "sensors", sensors_json);
}

}  // namespace rodakos
