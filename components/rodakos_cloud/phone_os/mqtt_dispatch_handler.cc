#include "phone_os/mqtt_dispatch_handler.h"

#include <cJSON.h>
#include <esp_app_desc.h>

#include <cstring>

namespace rodakos {

bool MqttDispatchTable::AddTopic(const MqttTopicRoute& route) {
    if (sealed_ || topic_count_ == topics_.size() || route.topic == nullptr ||
        route.device_suffix == nullptr || route.device_suffix[0] == '\0' || route.handle == nullptr) {
        return false;
    }
    for (size_t index = 0; index < topic_count_; ++index) {
        if (topics_[index].topic == route.topic) return false;
    }
    topics_[topic_count_++] = route;
    return true;
}

bool MqttDispatchTable::AddCommand(const MqttCommandRoute& route) {
    const bool has_sync = route.handle != nullptr;
    const bool has_async = route.handle_async != nullptr;
    if (sealed_ || command_count_ == commands_.size() || route.command == nullptr ||
        route.command[0] == '\0' || has_sync == has_async) {
        return false;
    }
    for (size_t index = 0; index < command_count_; ++index) {
        if (std::strcmp(commands_[index].command, route.command) == 0) return false;
    }
    commands_[command_count_++] = route;
    return true;
}

bool MqttDispatchTable::AddConnected(const MqttConnectedHook& hook) {
    if (sealed_ || connected_count_ == connected_.size() || hook.handle == nullptr) return false;
    connected_[connected_count_++] = hook;
    return true;
}

bool MqttDispatchTable::AddDisconnected(const MqttDisconnectedHook& hook) {
    if (sealed_ || disconnected_count_ == disconnected_.size() || hook.handle == nullptr) {
        return false;
    }
    disconnected_[disconnected_count_++] = hook;
    return true;
}

const MqttCommandRoute* MqttDispatchTable::FindCommand(const std::string& command) const {
    for (size_t index = 0; index < command_count_; ++index) {
        if (command == commands_[index].command) return &commands_[index];
    }
    return nullptr;
}

std::string MqttDispatchTable::SubscriptionTopic(const DeviceCloudConfig& config,
                                                 const MqttTopicRoute& route) {
    const std::string expected = "devices/" + config.mqtt_device_key + route.device_suffix;
    return !config.mqtt_device_key.empty() && config.*route.topic == expected ? expected
                                                                              : std::string();
}

MqttCommandRoute PingCommandRoute() {
    return {
        .command = "ping",
        .handle = [](void*, const MqttCommandRequest&, cJSON* result, std::string&) {
            cJSON_AddBoolToObject(result, "pong", true);
            const esp_app_desc_t* app = esp_app_get_description();
            cJSON_AddStringToObject(result, "firmware", app != nullptr ? app->version : "unknown");
            return true;
        },
    };
}

MqttCommandRoute MqttVoiceAnnounceCommand::Route() {
    return {
        .command = "voice.announce",
        .binding_scoped_replay = true,
        .handle = Handle,
        .context = this,
    };
}

bool MqttVoiceAnnounceCommand::Handle(void* context, const MqttCommandRequest& request, cJSON*,
                                      std::string& error_code) {
    auto* self = static_cast<MqttVoiceAnnounceCommand*>(context);
    const cJSON* seq_json = cJSON_GetObjectItemCaseSensitive(request.json, "announceSeq");
    const cJSON* priority_json = cJSON_GetObjectItemCaseSensitive(request.json, "priority");
    const bool urgent = cJSON_IsString(priority_json) && priority_json->valuestring != nullptr &&
                        std::strcmp(priority_json->valuestring, "urgent") == 0;
    if (!cJSON_IsNumber(seq_json) || seq_json->valuedouble < 1 ||
        seq_json->valuedouble > 4294967295.0 ||
        seq_json->valuedouble != static_cast<double>(static_cast<uint32_t>(seq_json->valuedouble))) {
        error_code = "invalid_payload";
    } else if (!self->handler_) {
        error_code = "voice_unavailable";
    } else {
        error_code = self->handler_(static_cast<uint32_t>(seq_json->valuedouble), urgent,
                                    request.binding_epoch);
    }
    return error_code.empty();
}

}  // namespace rodakos
