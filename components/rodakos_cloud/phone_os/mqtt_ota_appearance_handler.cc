#include "phone_os/mqtt_ota_appearance_handler.h"

#include "phone_os/ota_update_service.h"

#include <cJSON.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

#if defined(RODAKOS_CLOUD_HAS_APPEARANCE)
#define RODAKOS_CLOUD_ENABLE_APPEARANCE (RODAKOS_CLOUD_HAS_APPEARANCE != 0)
#elif defined(ESP_PLATFORM)
#define RODAKOS_CLOUD_ENABLE_APPEARANCE 0
#else
#define RODAKOS_CLOUD_ENABLE_APPEARANCE 1
#endif

namespace rodakos {

void MqttOtaAppearanceHandler::BindProgressPublisher(ProgressPublisher publisher) {
    ota_.SetProgressPublisher(std::move(publisher));
}

void MqttOtaAppearanceHandler::UnbindProgressPublisher() {
    ota_.SetProgressPublisher({});
}

void MqttOtaAppearanceHandler::SetAppearance(MqttAppearanceBinding appearance) {
#if RODAKOS_CLOUD_ENABLE_APPEARANCE
    if (appearance_) appearance_.SetStatePublisher({});
    appearance_ = appearance;
    if (appearance_) appearance_.SetStatePublisher([this]() { report_pending_.store(true); });
#else
    (void)appearance;
#endif
}

void MqttOtaAppearanceHandler::HandleOtaNotification(const std::string& payload) {
#if RODAKOS_CLOUD_ENABLE_APPEARANCE
    if (appearance_ && appearance_.IsBusy()) {
        std::lock_guard<std::mutex> lock(slot_mutex_);
        deferred_ota_payload_ = payload;
        return;
    }
#endif
    ota_.HandleNotification(payload);
}

void MqttOtaAppearanceHandler::RunDeferredOta() {
#if RODAKOS_CLOUD_ENABLE_APPEARANCE
    if (appearance_ && appearance_.IsBusy()) return;
    std::string deferred;
    { std::lock_guard<std::mutex> lock(slot_mutex_); deferred.swap(deferred_ota_payload_); }
    if (!deferred.empty()) ota_.HandleNotification(deferred);
#endif
}

void MqttOtaAppearanceHandler::OnConnected() {
    ota_.OnNetworkReady();
#if RODAKOS_CLOUD_ENABLE_APPEARANCE
    if (appearance_) appearance_.OnNetworkReady();
#endif
}

void MqttOtaAppearanceHandler::OnTelemetryPublished() {
#if RODAKOS_CLOUD_ENABLE_APPEARANCE
    if (appearance_) appearance_.OnNetworkReady();
#endif
}

bool MqttOtaAppearanceHandler::ApplyDesired(const cJSON* desired) {
#if RODAKOS_CLOUD_ENABLE_APPEARANCE
    const cJSON* appearance = cJSON_IsObject(desired)
                                  ? cJSON_GetObjectItemCaseSensitive(desired, "appearance") : nullptr;
    if (cJSON_IsObject(appearance) && appearance_) {
        char encoded_appearance[384] = {};
        if (ProjectDesired(appearance, encoded_appearance, sizeof(encoded_appearance))) {
            appearance_.ApplyDesiredJson(encoded_appearance);
        }
    }
    return cJSON_IsObject(appearance);
#else
    (void)desired;
    return false;
#endif
}

void MqttOtaAppearanceHandler::AddReported(cJSON* report) const {
#if RODAKOS_CLOUD_ENABLE_APPEARANCE
    if (!appearance_) return;
    cJSON* appearance = cJSON_Parse(appearance_.ReportedJson().c_str());
    if (cJSON_IsObject(appearance)) cJSON_AddItemToObject(report, "appearance", appearance);
    else cJSON_Delete(appearance);
#else
    (void)report;
#endif
}

bool MqttOtaAppearanceHandler::ProjectDesired(const cJSON* appearance, char* buffer, size_t capacity) {
#if RODAKOS_CLOUD_ENABLE_APPEARANCE
    const auto text = [&](const char* name) -> const char* {
        const cJSON* item = cJSON_GetObjectItemCaseSensitive(appearance, name);
        return cJSON_IsString(item) && item->valuestring != nullptr ? item->valuestring : nullptr;
    };
    const auto identifier = [](const char* value, bool allow_empty) {
        if (value == nullptr) return false;
        const size_t length = std::strlen(value);
        if (length > 64 || (!allow_empty && length == 0)) return false;
        for (size_t i = 0; i < length; ++i) {
            const unsigned char ch = value[i];
            if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                  (ch >= '0' && ch <= '9') || ch == '_' || ch == '-')) return false;
        }
        return true;
    };
    const char* deployment = text("deploymentId");
    const char* release = text("releaseId");
    const char* key = text("keyId");
    const char* mode = text("mode");
    const cJSON* revision = cJSON_GetObjectItemCaseSensitive(appearance, "revision");
    if (!identifier(deployment, false) || !identifier(release, true) || !identifier(key, false) ||
        mode == nullptr || (std::strcmp(mode, "custom") != 0 && std::strcmp(mode, "builtin") != 0) ||
        !cJSON_IsNumber(revision) || !std::isfinite(revision->valuedouble) ||
        std::floor(revision->valuedouble) != revision->valuedouble ||
        revision->valuedouble < 1 || revision->valuedouble > 0xffffffffu) return false;
    const int length = std::snprintf(buffer, capacity,
        "{\"deploymentId\":\"%s\",\"releaseId\":\"%s\",\"keyId\":\"%s\",\"mode\":\"%s\",\"revision\":%u}",
        deployment, release, key, mode, static_cast<unsigned>(revision->valuedouble));
    return length > 0 && static_cast<size_t>(length) < capacity;
#else
    (void)appearance;
    (void)buffer;
    (void)capacity;
    return false;
#endif
}

}  // namespace rodakos
