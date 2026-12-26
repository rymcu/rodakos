#include "phone_os/resource_failure_injection.h"
#include "phone_os/unified_mqtt_service.h"

#include "phone_os/realtime_voice_contract.h"
#include "rodakos_adapters/wifi_adapter.h"

#include <cJSON.h>
#include <esp_app_desc.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_ota_ops.h>
#include <esp_netif.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <inttypes.h>
#include <limits>
#include <memory>
#include <new>
#include <string>
#include <utility>

namespace rodakos {
namespace {
constexpr const char* TAG = "UnifiedMqtt";
constexpr int kTelemetryIntervalMs = 30 * 1000;
constexpr int kCredentialRefreshDelayMs = 2 * 1000;
constexpr int kBackgroundTaskPollMs = 50;
constexpr int kReliablePublishTimeoutMs = 10 * 1000;
constexpr int kReliablePublishRetryMs = 50;
constexpr size_t kMaxCommandPublications = MqttOutboundQueueLimits::kMaxPublications;
constexpr size_t kMaxCommandPublicationPayloadBytes = 64 * 1024;
constexpr size_t kMaxCommandPublicationBytes = MqttOutboundQueueLimits::kMaxPublicationBytes;
static_assert(kMaxCommandPublicationPayloadBytes <= kMaxCommandPublicationBytes);
constexpr size_t kMaxCommandPublicationTopicBytes = 512;

cJSON* ParseCommandJson(const std::string& payload) {
    const char* end = nullptr;
    cJSON* result = cJSON_ParseWithLengthOpts(payload.c_str(), payload.size() + 1, &end, true);
    if (end != payload.c_str() + payload.size()) {
        cJSON_Delete(result);
        return nullptr;
    }
    return result;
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

std::string BuildClientId(const std::string& device_key) {
    std::string suffix;
    suffix.reserve(device_key.size());
    for (const unsigned char ch : device_key) {
        if (std::isalnum(ch)) {
            suffix.push_back(static_cast<char>(std::tolower(ch)));
        }
    }
    if (suffix.size() > 20) {
        suffix = suffix.substr(suffix.size() - 20);
    }
    return "rodakos_" + suffix;
}

esp_mqtt_client_config_t BuildMqttClientConfig(const DeviceCloudConfig& config,
                                                const std::string& broker_uri,
                                                const std::string& client_id,
                                                const ServerTrust& tls_trust) {
    esp_mqtt_client_config_t mqtt_config = {};
    mqtt_config.broker.address.uri = broker_uri.c_str();
    mqtt_config.credentials.client_id = client_id.c_str();
    mqtt_config.credentials.username = config.mqtt_username.c_str();
    mqtt_config.credentials.authentication.password = config.mqtt_password.c_str();
    mqtt_config.session.keepalive = config.mqtt_keepalive;
    mqtt_config.network.reconnect_timeout_ms = 2000;
    mqtt_config.network.timeout_ms = 10 * 1000;
    if (!tls_trust.empty()) {
        mqtt_config.broker.verification.certificate = tls_trust.ca_pem.c_str();
        mqtt_config.broker.verification.certificate_len = tls_trust.ca_pem.size() + 1;
        mqtt_config.broker.verification.common_name = tls_trust.tls_name.c_str();
    }
    // The default 6 KiB stack can fail alongside the local wake model. Plain
    // MQTT has stayed within 4 KiB while leaving headroom for bootstrap work.
    mqtt_config.task.stack_size = tls_trust.empty() ? 4096 : 6144;
    return mqtt_config;
}

bool HasSameMqttSessionIdentity(const DeviceCloudConfig& current,
                                const DeviceCloudConfig& refreshed,
                                bool require_same_route = true) {
    return current.server_trust.server_id == refreshed.server_trust.server_id &&
           (!require_same_route ||
            current.server_connect_address == refreshed.server_connect_address) &&
           current.server_trust.ca_pem == refreshed.server_trust.ca_pem &&
           current.server_trust.tls_name == refreshed.server_trust.tls_name &&
           current.mqtt_protocol_version == refreshed.mqtt_protocol_version &&
           current.mqtt_broker_address == refreshed.mqtt_broker_address &&
           current.mqtt_broker_port == refreshed.mqtt_broker_port &&
           current.mqtt_username == refreshed.mqtt_username &&
           current.mqtt_device_key == refreshed.mqtt_device_key &&
           current.mqtt_home_enabled == refreshed.mqtt_home_enabled &&
           current.mqtt_http_base_url == refreshed.mqtt_http_base_url &&
           current.mqtt_topic_telemetry == refreshed.mqtt_topic_telemetry &&
           current.mqtt_topic_shadow_report == refreshed.mqtt_topic_shadow_report &&
           current.mqtt_topic_shadow_desired == refreshed.mqtt_topic_shadow_desired &&
           current.mqtt_topic_ota_notify == refreshed.mqtt_topic_ota_notify &&
           current.mqtt_topic_ota_progress == refreshed.mqtt_topic_ota_progress &&
           current.mqtt_topic_commands == refreshed.mqtt_topic_commands &&
           current.mqtt_topic_pc_status == refreshed.mqtt_topic_pc_status &&
           current.mqtt_topic_home_prefix == refreshed.mqtt_topic_home_prefix;
}

bool NeedsV2Refresh(const DeviceCloudConfig& config) {
    return config.mqtt_protocol_version < 2 || config.mqtt_http_base_url.empty() ||
           config.mqtt_topic_ota_notify.empty() || config.mqtt_topic_ota_progress.empty() ||
           config.mqtt_topic_commands.empty() || config.mqtt_topic_pc_status.empty();
}

bool ExtractCommandNo(const std::string& topic, const std::string& wildcard,
                      std::string& command_no) {
    if (wildcard.empty() || wildcard.back() != '+') {
        return false;
    }
    const std::string prefix = wildcard.substr(0, wildcard.size() - 1);
    if (topic.rfind(prefix, 0) != 0) {
        return false;
    }
    command_no = topic.substr(prefix.size());
    return !command_no.empty() && command_no.find('/') == std::string::npos;
}

bool IsPingCommand(const std::string& payload) {
    cJSON* root = ParseCommandJson(payload);
    if (root == nullptr) {
        return payload == "ping";
    }
    const cJSON* command = nullptr;
    if (cJSON_IsString(root)) {
        command = root;
    } else if (cJSON_IsObject(root)) {
        command = cJSON_GetObjectItemCaseSensitive(root, "command");
        if (!cJSON_IsString(command)) {
            command = cJSON_GetObjectItemCaseSensitive(root, "type");
        }
    }
    const bool is_ping = cJSON_IsString(command) && command->valuestring != nullptr &&
                         std::string(command->valuestring) == "ping";
    cJSON_Delete(root);
    return is_ping;
}

bool HasSameEffectAuthority(const DeviceCloudConfig& current,
                            const DeviceCloudConfig& next,
                            bool require_same_route = true) {
    // 数值路由例外只能由完整的 pinned authority 校验开启。
    return HasSameMqttSessionIdentity(current, next, require_same_route) &&
           current.provisioning_url == next.provisioning_url &&
           current.aiot_device_secret == next.aiot_device_secret &&
           current.aiot_registered == next.aiot_registered &&
           current.aiot_activated == next.aiot_activated &&
           current.unbind_pending == next.unbind_pending;
}

bool HasSamePinnedAuthority(const DeviceCloudConfig& current,
                            const DeviceCloudConfig& next) {
    const auto numeric_route = [](const std::string& address) {
        return address.empty() || NormalizeServerRouteAddress(address) == address;
    };
    return !current.server_trust.empty() && !current.server_trust.ca_pem.empty() &&
           !current.server_trust.tls_name.empty() &&
           current.server_trust.version == next.server_trust.version &&
           numeric_route(current.server_connect_address) &&
           numeric_route(next.server_connect_address) &&
           HasSameEffectAuthority(current, next, false);
}

bool HasUsableMqttConfig(const DeviceCloudConfig& config) {
    return config.has_mqtt_config && !config.unbind_pending && !config.server_trust_error &&
           !config.server_trust_pending &&
           (config.server_trust.empty() ||
            config.mqtt_broker_address == config.server_trust.tls_name);
}

void DelayWhileStarted(const std::atomic<bool>& started, int delay_ms) {
    int remaining_ms = delay_ms;
    while (started.load() && remaining_ms > 0) {
        const int step_ms = std::min(remaining_ms, kBackgroundTaskPollMs);
        vTaskDelay(pdMS_TO_TICKS(step_ms));
        remaining_ms -= step_ms;
    }
}

void TimerDeleteBarrier(void* semaphore, uint32_t value) {
    (void)value;
    xSemaphoreGive(static_cast<SemaphoreHandle_t>(semaphore));
}

void DeleteTimerAndWait(TimerHandle_t timer) {
    StaticSemaphore_t semaphore_storage;
    SemaphoreHandle_t completed = xSemaphoreCreateBinaryStatic(&semaphore_storage);
    xTimerStop(timer, portMAX_DELAY);
    if (xTimerDelete(timer, portMAX_DELAY) == pdPASS && completed != nullptr &&
        xTimerPendFunctionCall(TimerDeleteBarrier, completed, 0, portMAX_DELAY) == pdPASS) {
        xSemaphoreTake(completed, portMAX_DELAY);
    }
    if (completed != nullptr) {
        vSemaphoreDelete(completed);
    }
}
}  // namespace

UnifiedMqttService::UnifiedMqttService(DeviceCloudConfigService& config_service,
                                       OtaUpdateService& ota_update,
                                       MqttVolumeOutputBinding audio_output,
                                       BatteryStateProvider* battery_provider,
                                       LightService* light_service)
    : config_service_(config_service),
      shadow_effects_(audio_output, battery_provider, light_service),
      ota_appearance_(ota_update, mqtt_mutex_),
      stream_(*this, mqtt_mutex_) {
    publish_ack_semaphore_ = xSemaphoreCreateBinaryStatic(&publish_ack_semaphore_storage_);
    dispatch_.AddCommand(PingCommandRoute());
    dispatch_.AddCommand(voice_announce_command_.Route());
}

bool UnifiedMqttService::RegisterTopicRoute(const MqttTopicRoute& route) {
    std::lock_guard<std::recursive_mutex> lifecycle_lock(lifecycle_mutex_);
    return dispatch_.AddTopic(route);
}

bool UnifiedMqttService::RegisterCommandRoute(const MqttCommandRoute& route) {
    std::lock_guard<std::recursive_mutex> lifecycle_lock(lifecycle_mutex_);
    return dispatch_.AddCommand(route);
}

bool UnifiedMqttService::RegisterConnectedHook(const MqttConnectedHook& hook) {
    std::lock_guard<std::recursive_mutex> lifecycle_lock(lifecycle_mutex_);
    return dispatch_.AddConnected(hook);
}

bool UnifiedMqttService::RegisterDisconnectedHook(const MqttDisconnectedHook& hook) {
    std::lock_guard<std::recursive_mutex> lifecycle_lock(lifecycle_mutex_);
    return dispatch_.AddDisconnected(hook);
}

bool UnifiedMqttService::SetWiFiTrialObserver(WiFiAdapter* wifi) {
    std::lock_guard<std::recursive_mutex> lifecycle_lock(lifecycle_mutex_);
    if (dispatch_.sealed()) return false;
    wifi_trial_observer_ = wifi;
    return true;
}

bool UnifiedMqttService::SetUserCommandDispatcher(
    const MqttUserCommandDispatcher& dispatcher) {
    std::lock_guard<std::recursive_mutex> lifecycle_lock(lifecycle_mutex_);
    if (dispatch_.sealed()) return false;
    user_command_dispatcher_ = dispatcher;
    return true;
}

bool UnifiedMqttService::SetUserShadowContributor(
    const MqttUserShadowContributor& contributor) {
    std::lock_guard<std::recursive_mutex> lifecycle_lock(lifecycle_mutex_);
    if (dispatch_.sealed()) return false;
    shadow_effects_.SetUserShadowContributor(contributor);
    return true;
}

bool UnifiedMqttService::SetUserTelemetryContributor(
    const MqttUserTelemetryContributor& contributor) {
    std::lock_guard<std::recursive_mutex> lifecycle_lock(lifecycle_mutex_);
    if (dispatch_.sealed()) return false;
    shadow_effects_.SetUserTelemetryContributor(contributor);
    return true;
}

void UnifiedMqttService::BindOtaProgressPublisher() {
    ota_appearance_.BindProgressPublisher([this](const std::string& payload, bool wait_for_ack) {
        const std::string topic = CopyTopic(&DeviceCloudConfig::mqtt_topic_ota_progress);
        return wait_for_ack ? PublishWithAck(topic, payload) : Publish(topic, payload);
    });
}

UnifiedMqttService::~UnifiedMqttService() {
    Stop();
}

bool UnifiedMqttService::Start() {
    std::lock_guard<std::recursive_mutex> lifecycle_lock(lifecycle_mutex_);
    if (client_lifecycle_failed_.load()) return false;
    bool expected = false;
    if (!started_.compare_exchange_strong(expected, true)) {
        return true;
    }
    // The worker and SDK callbacks read the table without a lock from here on.
    dispatch_.Seal();
    message_queue_ = xQueueCreate(8, sizeof(PendingMessage*));
    worker_running_.store(true);
    if (message_queue_ == nullptr ||
        xTaskCreate(WorkerTask, "mqtt_worker", 8192, this, 4, &worker_) != pdPASS) {
        worker_running_.store(false);
        started_.store(false);
        if (message_queue_ != nullptr) {
            vQueueDelete(message_queue_);
            message_queue_ = nullptr;
        }
        ESP_LOGE(TAG, "Cannot reserve MQTT worker (stack=8192 internal_free=%u largest=%u)",
                 static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                 static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)));
        return false;
    }
    ESP_LOGI(TAG, "Reserved internal MQTT worker: stack=8192 queue=8");
    force_refresh_.store(true);
    BindOtaProgressPublisher();

    const esp_err_t err = esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, NetworkEventHandler, this, &ip_event_instance_);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to register network listener: %s", esp_err_to_name(err));
        Stop();
        return false;
    }
    ESP_LOGI(TAG, "Waiting for WiFi before starting MQTT");
    wifi_ap_record_t access_point = {};
    if (esp_wifi_sta_get_ap_info(&access_point) == ESP_OK) {
        esp_netif_t* station = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        esp_netif_ip_info_t info = {};
        if (station != nullptr && esp_netif_get_ip_info(station, &info) == ESP_OK &&
            info.ip.addr != 0) {
            std::lock_guard<std::mutex> lock(mqtt_mutex_);
            network_route_.SeedBaseline(info.ip.addr, info.netmask.addr, info.gw.addr);
        }
        StartConnectionAsync();
    }
    return true;
}

void UnifiedMqttService::Stop() {
    std::lock_guard<std::recursive_mutex> lifecycle_lock(lifecycle_mutex_);
    TimerHandle_t telemetry_timer = nullptr;
    std::unique_ptr<ClientInstance> client;
    {
        std::lock_guard<std::mutex> lock(mqtt_mutex_);
        if (!started_.exchange(false)) return;
        telemetry_timer = telemetry_timer_;
        telemetry_timer_ = nullptr;
        client = DetachClientLocked();
    }
    // Revoke command and input admission before waiting for a Start/Stop that
    // may already own the resource operation lock.
    stream_.CleanupRevokedStreams();
    ota_appearance_.UnbindProgressPublisher();
    if (telemetry_timer != nullptr) {
        DeleteTimerAndWait(telemetry_timer);
    }
    DestroyClient(std::move(client));
    if (ip_event_instance_ != nullptr) {
        esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, ip_event_instance_);
        ip_event_instance_ = nullptr;
    }
    while (worker_running_.load()) {
        vTaskDelay(pdMS_TO_TICKS(kBackgroundTaskPollMs));
    }
    PendingMessage* pending = nullptr;
    while (xQueueReceive(message_queue_, &pending, 0) == pdTRUE) {
        delete pending;
    }
    vQueueDelete(message_queue_);
    message_queue_ = nullptr;
    worker_ = nullptr;
    connecting_.store(false);
    reset_scheduled_.store(false);
    telemetry_pending_.store(false);
    shadow_report_pending_.store(false);
    shadow_effects_.ForgetIdentityReport();
    pending_connection_ = {};
    disconnected_pending_ = false;
    pending_credential_config_.reset();
    credential_refresh_.Reset();
    {
        std::lock_guard<std::mutex> lock(mqtt_mutex_);
        ClearDeferredAckHandoffsLocked();
        transport_recovery_ = {};
        transport_refresh_scheduled_ = false;
        network_route_.Reset();
        auth_refresh_generation_ = 0;
    }
    std::lock_guard<std::mutex> reliable_lock(reliable_publish_mutex_);
}

void UnifiedMqttService::RequestCredentialRefresh() {
    if (!started_.load()) {
        force_refresh_.store(true);
        return;
    }
    // Serial provisioning may race an in-flight bootstrap task before it has
    // attached a client. Restart unconditionally so that neither an old
    // cached config nor an old MQTT outbox can cross the new boundary.
    ESP_LOGI(TAG, "Provisioning changed cloud configuration; restarting device");
    {
        std::lock_guard<std::mutex> lock(mqtt_mutex_);
        effect_authority_active_ = false;
        AdvanceConnectionEpochLocked();
        ResetEffectAuthorityLocked();
    }
    std::fflush(stdout);
    // Give the shared USB console a scheduling window to deliver the marker
    // before reset disconnects the device from the host.
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_restart();
}

#ifdef RODAKOS_RELEASE_TESTS
bool UnifiedMqttService::DropTransportForTest() {
    std::lock_guard<std::mutex> lock(mqtt_mutex_);
    if (!started_.load() || client_ == nullptr || !connected_.load()) return false;
    const esp_err_t err = esp_mqtt_client_disconnect(client_);
    ESP_LOGW(TAG, "Release test: MQTT transport drop requested: %s", esp_err_to_name(err));
    return err == ESP_OK;
}
#endif

void UnifiedMqttService::NetworkEventHandler(void* arg, esp_event_base_t event_base,
                                             int32_t event_id, void* event_data) {
    (void)event_base;
    auto* service = static_cast<UnifiedMqttService*>(arg);
    if (service == nullptr || event_id != IP_EVENT_STA_GOT_IP) return;
    const auto* event = static_cast<const ip_event_got_ip_t*>(event_data);
    service->HandleNetworkAddress(event == nullptr ? 0 : event->ip_info.ip.addr,
                                  event == nullptr ? 0 : event->ip_info.netmask.addr,
                                  event == nullptr ? 0 : event->ip_info.gw.addr);
}

void UnifiedMqttService::HandleNetworkAddress(uint32_t address, uint32_t netmask,
                                              uint32_t gateway) {
    bool route_changed = false;
    bool start_connection = false;
    {
        std::lock_guard<std::mutex> lock(mqtt_mutex_);
        if (!started_.load() || client_lifecycle_failed_.load() || address == 0) return;
        const auto observation = network_route_.Observe(address, netmask, gateway);
        route_changed = observation == MqttNetworkRouteState::Observation::kChangedRoute ||
            (observation == MqttNetworkRouteState::Observation::kFirstRoute &&
             (client_ != nullptr || connecting_.load()));
        if (route_changed) {
            network_route_.ScheduleRefresh();
            bool expected = false;
            reset_scheduled_.compare_exchange_strong(expected, true);
        } else if (client_ == nullptr) {
            start_connection = true;
        }
    }
    if (route_changed) {
        ESP_LOGI(TAG, "WiFi route changed; scheduling authenticated MQTT route refresh");
        return;
    }
    if (start_connection) StartConnectionAsync();
}

void UnifiedMqttService::StartConnectionAsync() {
    if (!started_.load() || client_lifecycle_failed_.load() || HasClient()) {
        return;
    }
    bool expected = false;
    if (!connecting_.compare_exchange_strong(expected, true)) {
        return;
    }
}

void UnifiedMqttService::WorkerTask(void* arg) {
    auto* service = static_cast<UnifiedMqttService*>(arg);
    service->WorkerLoop();
    service->worker_running_.store(false);
    vTaskDelete(nullptr);
}

void UnifiedMqttService::WorkerLoop() {
    while (started_.load()) {
        if (client_lifecycle_failed_.load()) {
            vTaskDelay(pdMS_TO_TICKS(kBackgroundTaskPollMs));
            continue;
        }
        DrainDeferredAckHandoffs();
        stream_.CleanupRevokedStreams();
        MaybeScheduleTransportRecovery();
        if (reset_scheduled_.load() && !ShouldDeferCredentialRefresh()) {
            RefreshCredentials();
        }
        // 与路由迁移的 Refresh 同在本任务的内部 RAM 栈上，NVS 写入安全；语音会话中不续期，
        // 避免与会话抢网络和内部内存。
        if (!reset_scheduled_.load() && connected_.load() && !IsVoiceSessionActive()) {
            config_service_.RenewAccessTokenIfDue();
        }
        if (connecting_.load() && started_.load() && pending_credential_config_ == nullptr &&
            !credential_refresh_.restart_pending() && !client_lifecycle_failed_.load()) {
            RunConnection();
        }
        PendingConnection connection;
        bool disconnected_work = false;
        MqttStreamHandler::ControlGateTiming control_timing;
        bool log_control_timing = false;
        {
            std::lock_guard<std::mutex> lock(mqtt_mutex_);
            disconnected_work = disconnected_pending_;
            disconnected_pending_ = false;
            connection = std::exchange(pending_connection_, {});
            log_control_timing = stream_.TakeControlGateTimingLocked(control_timing);
        }
        if (log_control_timing) {
            ESP_LOGW(TAG, "control gate slow: callback=%" PRIu64 " lease=%" PRIu64
                " started_us=%" PRId64 " acquired_us=%" PRId64
                " checked_us=%" PRId64 " current=%d",
                control_timing.callback_no, control_timing.instance_nonce,
                control_timing.started_us, control_timing.acquired_us,
                control_timing.checked_us, control_timing.current);
        }
        if (disconnected_work) {
            for (const auto& hook : dispatch_.disconnected_hooks()) {
                hook.handle(hook.context);
            }
        }
        if (connection.connection_epoch != 0) {
            OnConnected(connection);
            ESP_LOGI(TAG, "MQTT worker stack minimum free=%u bytes",
                     static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
        }
        if (telemetry_pending_.exchange(false) && started_.load()) {
            PublishTelemetry();
            ota_appearance_.OnTelemetryPublished();
        }
        const bool appearance_report = ota_appearance_.TakeReportPending();
        const bool requested_report = shadow_report_pending_.exchange(false);
        if ((appearance_report || requested_report) && connected_.load()) PublishShadowReport();
        PublishChangedVoiceIdentity();
        ota_appearance_.RunDeferredOta();
        DrainDeferredAckHandoffs();
        PendingMessage* raw = nullptr;
        if (xQueueReceive(message_queue_, &raw, pdMS_TO_TICKS(kBackgroundTaskPollMs)) == pdTRUE) {
            std::unique_ptr<PendingMessage> message(raw);
            if (IsCurrentClientGeneration(message->client_generation, message->connection_epoch)) {
                HandleMessage(message->topic, message->payload,
                              message->client_generation, message->connection_epoch);
            }
        }
    }
}

void UnifiedMqttService::RunConnection() {
    MqttRetryBackoff retry;
    while (started_.load() && !client_lifecycle_failed_.load() && !HasClient()) {
        Connect();
        if (HasClient() || !started_.load()) {
            break;
        }
        ESP_LOGW(TAG, "Unified MQTT setup failed; retrying in %d ms", retry.delay_ms());
        DelayWhileStarted(started_, retry.delay_ms());
        retry.Advance();
    }
    connecting_.store(false);
}

std::unique_ptr<DeviceCloudConfig> UnifiedMqttService::LoadMqttSnapshot() {
    auto snapshot = std::unique_ptr<DeviceCloudConfig>(FailResource(ResourceFailure::kMqttConfig)
        ? nullptr : new (std::nothrow) DeviceCloudConfig);
    if (snapshot == nullptr) {
        ESP_LOGE(TAG, "Cannot allocate MQTT configuration snapshot");
        return nullptr;
    }
    // Load's bool means complete AIoT identity, not general storage success.
    // Always load into a fresh object so a partial read cannot reuse old fields.
    const bool has_aiot = config_service_.Load(*snapshot);
    if (!has_aiot && snapshot->server_requires_bound_identity) snapshot->has_mqtt_config = false;
    return snapshot;
}

void UnifiedMqttService::Connect() {
    uint64_t route_generation = 0;
    bool route_refresh = false;
    {
        std::lock_guard<std::mutex> lock(mqtt_mutex_);
        route_refresh = network_route_.CaptureRefresh(route_generation);
    }
    auto next = LoadMqttSnapshot();
    if (next == nullptr) return;
    DeviceCloudConfig& next_config = *next;
    if (force_refresh_.exchange(false) || route_refresh || !next_config.has_mqtt_config ||
        NeedsV2Refresh(next_config)) {
        ESP_LOGI(TAG, "Refreshing bootstrap to obtain unified MQTT v2 credentials");
        auto refreshed = std::unique_ptr<DeviceCloudConfig>(
            new (std::nothrow) DeviceCloudConfig(next_config));
        if (refreshed == nullptr) {
            ESP_LOGE(TAG, "Cannot allocate MQTT bootstrap refresh configuration");
            return;
        }
        if (config_service_.Refresh(*refreshed) && refreshed->has_mqtt_config) {
            next_config = std::move(*refreshed);
        }
    }
    if (!HasUsableMqttConfig(next_config)) {
        const std::string config_error = config_service_.last_error();
        ESP_LOGW(TAG, "Unified MQTT credentials are unavailable: %s",
                 config_error.c_str());
        return;
    }

    if (StartClient(next_config, route_generation) && route_refresh) FinishCredentialRefresh();
}

bool UnifiedMqttService::StartClient(DeviceCloudConfig& next_config,
                                     uint64_t route_generation) {
    auto instance = std::unique_ptr<ClientInstance>(new (std::nothrow) ClientInstance);
    if (instance == nullptr) {
        ESP_LOGE(TAG, "Cannot allocate MQTT client lifetime");
        return false;
    }
    instance->service = this;
    instance->tls_trust = next_config.server_trust;
    const std::string logical_broker_uri = (next_config.server_trust.empty() ? "mqtt://" : "mqtts://") +
        next_config.mqtt_broker_address + ":" + std::to_string(next_config.mqtt_broker_port);
    instance->broker_uri = ServerTrustConnectUrl(next_config.server_trust, logical_broker_uri,
                                                next_config.server_connect_address);
    instance->client_id = BuildClientId(next_config.mqtt_device_key);
    if (instance->broker_uri.empty() || !HasUsableMqttConfig(next_config)) return false;

    std::unique_lock<std::mutex> api_lock(client_api_mutex_);
    {
        std::lock_guard<std::mutex> lock(mqtt_mutex_);
        if (!started_.load() || client_ != nullptr || client_lifecycle_failed_.load()) return false;
        if (++client_generation_ == 0) ++client_generation_;
        instance->generation = client_generation_;
    }
    const esp_mqtt_client_config_t mqtt_config = BuildMqttClientConfig(
        next_config, instance->broker_uri, instance->client_id, instance->tls_trust);
    instance->handle = esp_mqtt_client_init(&mqtt_config);
    if (instance->handle == nullptr) {
        ESP_LOGE(TAG, "Failed to initialize MQTT client");
        return false;
    }
    const esp_err_t register_err = esp_mqtt_client_register_event(
        instance->handle, static_cast<esp_mqtt_event_id_t>(ESP_EVENT_ANY_ID),
        MqttEventHandler, instance.get());
    if (register_err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to register MQTT event handler: %s",
                 esp_err_to_name(register_err));
        esp_mqtt_client_destroy(instance->handle);
        return false;
    }

    ClientInstance* const attached_instance = instance.get();
    // API -> cloud configuration -> MQTT state. Only attachment/authority is
    // admitted here; no SDK operation or callback join holds the cloud fence.
    const bool attached = config_service_.ApplyIfMqttConfigCurrent(next_config, [&]() {
        std::lock_guard<std::mutex> lock(mqtt_mutex_);
        if (!started_.load() || client_ != nullptr || client_lifecycle_failed_.load() ||
            client_generation_ != instance->generation ||
            !network_route_.IsCurrent(route_generation)) return false;
        if (!HasSameEffectAuthority(config_, next_config) &&
            !(network_route_.refresh_scheduled() && HasSamePinnedAuthority(config_, next_config))) {
            ResetEffectAuthorityLocked();
        }
        config_ = next_config;
        effect_authority_active_ = true;
        client_ = instance->handle;
        outbound_.ResetWakeup();
        AdvanceConnectionEpochLocked();
        client_instance_ = std::move(instance);
        return true;
    });
    if (!attached) {
        esp_mqtt_client_destroy(instance->handle);
        ESP_LOGW(TAG, "MQTT candidate cancelled before attachment");
        return false;
    }

    ESP_LOGI(TAG, "MQTT generation %u attached with current credentials",
             static_cast<unsigned>(attached_instance->generation));
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (started_.load()) {
        err = esp_mqtt_client_start(attached_instance->handle);
        attached_instance->sdk_started = err == ESP_OK;
    }
    std::unique_ptr<ClientInstance> failed_start;
    bool current = false;
    {
        std::lock_guard<std::mutex> lock(mqtt_mutex_);
        current = started_.load() && client_instance_.get() == attached_instance;
        if (err != ESP_OK && client_instance_.get() == attached_instance) {
            failed_start = DetachClientLocked();
        }
    }
    api_lock.unlock();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start MQTT client: %s", esp_err_to_name(err));
        DestroyClient(std::move(failed_start));
        return false;
    }
    return current;
}

std::unique_ptr<UnifiedMqttService::ClientInstance> UnifiedMqttService::DetachClientLocked() {
    const uint32_t retired_generation = client_generation_;
    if (connected_.exchange(false) && started_.load()) {
        disconnected_pending_ = true;
    }
    effect_authority_active_ = false;
    client_ = nullptr;
    if (++client_generation_ == 0) ++client_generation_;
    AdvanceConnectionEpochLocked();
    pending_connection_ = {};
    outbound_.ResetWakeup();
    reliable_publish_.ResetOnDetach();
    if (auth_refresh_generation_ == retired_generation) {
        auth_refresh_generation_ = 0;
        ESP_LOGI(TAG, "MQTT auth request from retired generation %u coalesced",
                 static_cast<unsigned>(retired_generation));
    }
    if (publish_ack_semaphore_ != nullptr) xSemaphoreGive(publish_ack_semaphore_);
    return std::move(client_instance_);
}

bool UnifiedMqttService::DestroyClient(std::unique_ptr<ClientInstance> client) {
    if (client == nullptr) return !client_lifecycle_failed_.load();
    std::unique_lock<std::mutex> api_lock(client_api_mutex_);
    const uint32_t generation = client->generation;
    const esp_err_t stop_err = client->sdk_started ? esp_mqtt_client_stop(client->handle) : ESP_OK;
    if (stop_err != ESP_OK) {
        // ESP_FAIL also covers task startup/exit races. Neither run=false nor
        // SDK destroy proves STOPPED; retain every borrowed pointer until reboot.
        failed_client_ = std::move(client);
        client_lifecycle_failed_.store(true);
        api_lock.unlock();
        ESP_LOGE(TAG, "MQTT generation %u stop unconfirmed (%s); isolating by restart",
                 static_cast<unsigned>(generation), esp_err_to_name(stop_err));
        esp_restart();
        return false;
    }
    const esp_err_t destroy_err = esp_mqtt_client_destroy(client->handle);
    if (destroy_err != ESP_OK) {
        failed_client_ = std::move(client);
        client_lifecycle_failed_.store(true);
        api_lock.unlock();
        ESP_LOGE(TAG, "MQTT generation %u destroy failed (%s); isolating by restart",
                 static_cast<unsigned>(generation), esp_err_to_name(destroy_err));
        esp_restart();
        return false;
    }
    ESP_LOGI(TAG, "MQTT generation %u stop/destroy confirmed",
             static_cast<unsigned>(generation));
    return true;
}

bool UnifiedMqttService::RetireClientForRefresh() {
    std::unique_ptr<ClientInstance> retired;
    {
        std::lock_guard<std::mutex> api_lock(client_api_mutex_);
        std::lock_guard<std::mutex> lock(mqtt_mutex_);
        if (!started_.load() || client_lifecycle_failed_.load()) return false;
        if (client_ == nullptr) return true;
        retired = DetachClientLocked();
    }
    ESP_LOGI(TAG, "MQTT generation %u retired for credential refresh",
             static_cast<unsigned>(retired->generation));
    // External Stop also joins stream peers before taking client_api_mutex_.
    // Holding that lock here would deadlock its teardown against a peer callback.
    stream_.CleanupRevokedStreams();
    return DestroyClient(std::move(retired));
}

void UnifiedMqttService::ScheduleCredentialRefresh(uint32_t generation) {
    std::lock_guard<std::mutex> lock(mqtt_mutex_);
    if (!started_.load() || client_ == nullptr || client_generation_ != generation ||
        client_lifecycle_failed_.load()) {
        return;
    }
    // Authentication rejection takes precedence over a pending TCP recovery.
    transport_refresh_scheduled_ = false;
    auth_refresh_generation_ = generation;
    ESP_LOGI(TAG, "MQTT auth refresh requested by generation %u",
             static_cast<unsigned>(generation));
    bool expected = false;
    if (!reset_scheduled_.compare_exchange_strong(expected, true)) {
        return;
    }
    // Coalesced control work cannot be starved by a full message queue.
}

void UnifiedMqttService::FinishCredentialRefresh() {
    pending_credential_config_.reset();
    credential_refresh_.ResetReplacementRetry();
    std::lock_guard<std::mutex> lock(mqtt_mutex_);
    transport_refresh_scheduled_ = false;
    if (!started_.load()) {
        network_route_.CancelRefresh();
        reset_scheduled_.store(false);
        return;
    }
    const bool route_pending = network_route_.CompleteRefresh();
    // Only a rejection from the newly attached instance survives replacement.
    const bool pending = client_ != nullptr && auth_refresh_generation_ == client_generation_;
    reset_scheduled_.store(route_pending || pending);
    if (pending) {
        ESP_LOGI(TAG, "MQTT auth refresh retained for current generation %u",
                 static_cast<unsigned>(client_generation_));
    }
    if (route_pending) {
        ESP_LOGI(TAG, "MQTT route refresh retained for newer network generation");
    }
}

void UnifiedMqttService::RetryClientReplacement() {
    const int delay_ms =
        credential_refresh_.ScheduleReplacementRetry(esp_timer_get_time() / 1000);
    ESP_LOGW(TAG, "MQTT replacement deferred; retrying latest configuration in %d ms", delay_ms);
}

bool UnifiedMqttService::IsVoiceSessionActive() const {
    return shadow_effects_.voice_wake().IsAssistantActive();
}

// Call only while MQTT recovery is actually pending; its edges are the
// deferred/resumed logs.
bool UnifiedMqttService::ShouldDeferCredentialRefresh() {
    const bool voice_active = IsVoiceSessionActive();
    const auto edge = credential_refresh_.UpdateVoiceActive(voice_active);
    if (edge == MqttCredentialRefreshBackoff::VoiceEdge::kDeferred) {
        ESP_LOGI(TAG, "MQTT recovery deferred until the active voice session finishes");
    } else if (edge == MqttCredentialRefreshBackoff::VoiceEdge::kResumed) {
        ESP_LOGI(TAG, "Voice session finished; resuming pending MQTT recovery");
    }
    return voice_active;
}

void UnifiedMqttService::MaybeScheduleTransportRecovery() {
    const int64_t now_ms = esp_timer_get_time() / 1000;
    // A scheduled reset is the worker loop's pending recovery; it owns the edge.
    if (reset_scheduled_.load()) return;
    bool transport_recovery_due = false;
    {
        std::lock_guard<std::mutex> lock(mqtt_mutex_);
        transport_recovery_due = started_.load() && client_ != nullptr && !connected_.load() &&
            transport_recovery_.Decide(now_ms, reset_scheduled_.load(), false) ==
                MqttTransportRecoveryAction::kRefresh;
    }
    if (!transport_recovery_due) {
        // ESP-MQTT may reconnect by itself before the voice session ends; no
        // recovery resumes then, and the next session must report its own deferral.
        if (!reset_scheduled_.load() && credential_refresh_.deferred_for_voice()) {
            credential_refresh_.ClearVoiceDeferral();
        }
        return;
    }
    const bool voice_active = ShouldDeferCredentialRefresh();
    {
        std::lock_guard<std::mutex> lock(mqtt_mutex_);
        if (!started_.load() || client_ == nullptr || connected_.load() ||
            transport_recovery_.Decide(now_ms, reset_scheduled_.load(), voice_active) !=
                MqttTransportRecoveryAction::kRefresh) {
            return;
        }
        bool expected = false;
        if (!reset_scheduled_.compare_exchange_strong(expected, true)) {
            return;
        }
        transport_refresh_scheduled_ = true;
    }
    ESP_LOGW(TAG, "MQTT TCP failed at least 3 times; scheduling bootstrap recovery "
                  "(minimum refresh interval=60s)");
}

void UnifiedMqttService::RefreshCredentials() {
    if (client_lifecycle_failed_.load()) return;
    if (credential_refresh_.restart_pending()) {
        if (started_.load() && !ShouldDeferCredentialRefresh()) {
            ESP_LOGW(TAG, "Restarting to isolate refreshed MQTT session");
            esp_restart();
        }
        return;
    }
    bool route_refresh = false;
    uint64_t route_generation = 0;
    if (pending_credential_config_ == nullptr) {
        DelayWhileStarted(started_, kCredentialRefreshDelayMs);
        if (!started_.load()) {
            reset_scheduled_.store(false);
            return;
        }
        if (ShouldDeferCredentialRefresh()) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mqtt_mutex_);
            route_refresh = network_route_.CaptureRefresh(route_generation);
            if (transport_refresh_scheduled_ && !network_route_.refresh_scheduled() &&
                connected_.load()) {
                reset_scheduled_.store(false);
                transport_refresh_scheduled_ = false;
                ESP_LOGI(TAG, "MQTT reconnected before TCP recovery; refresh cancelled");
                return;
            }
            transport_recovery_.MarkRefreshStarted(esp_timer_get_time() / 1000);
            auth_refresh_generation_ = 0;
        }
        auto refreshed = LoadMqttSnapshot();
        if (refreshed == nullptr) {
            ESP_LOGE(TAG, "Cannot allocate MQTT credential refresh snapshot");
            FinishCredentialRefresh();
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mqtt_mutex_);
            if (refreshed->unbind_pending || !refreshed->has_mqtt_config ||
                (!HasSameEffectAuthority(config_, *refreshed) &&
                 !(network_route_.refresh_scheduled() && HasSamePinnedAuthority(config_, *refreshed)))) {
                effect_authority_active_ = false;
                AdvanceConnectionEpochLocked();
                ResetEffectAuthorityLocked();
            }
        }
        if (refreshed->unbind_pending) {
            FinishCredentialRefresh();
            return;
        }
        ESP_LOGI(TAG, "Refreshing bootstrap to obtain unified MQTT v2 credentials");
        if (!config_service_.Refresh(*refreshed) || !refreshed->has_mqtt_config) {
            ESP_LOGE(TAG, "MQTT credential refresh failed: %s",
                     config_service_.last_error().c_str());
            FinishCredentialRefresh();
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mqtt_mutex_);
            if (route_refresh && !network_route_.IsCurrent(route_generation)) {
                ESP_LOGI(TAG, "MQTT route changed again during bootstrap refresh; retrying latest route");
                pending_credential_config_.reset();
                return;
            }
        }
        // HTTP rotates credentials. Retain this result if voice became active
        // so the worker can keep processing events without repeating the request.
        pending_credential_config_ = std::move(refreshed);
    }
    if (!started_.load() || ShouldDeferCredentialRefresh() ||
        !credential_refresh_.ReplacementRetryDue(esp_timer_get_time() / 1000)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mqtt_mutex_);
        if (network_route_.RefreshSuperseded()) {
            pending_credential_config_.reset();
            return;
        }
        route_generation = network_route_.generation();
    }
    // Voice may have rotated credentials while HTTP, teardown or a retry was
    // deferred. SDK creation failure must not rotate them by repeating HTTP.
    auto latest = LoadMqttSnapshot();
    if (latest == nullptr) {
        RetryClientReplacement();
        return;
    }
    pending_credential_config_ = std::move(latest);
    if (!HasUsableMqttConfig(*pending_credential_config_)) {
        {
            std::lock_guard<std::mutex> lock(mqtt_mutex_);
            effect_authority_active_ = false;
            AdvanceConnectionEpochLocked();
            ResetEffectAuthorityLocked();
        }
        ESP_LOGW(TAG, "MQTT recovery cancelled: persisted configuration is unavailable");
        RetireClientForRefresh();
        connecting_.store(false);
        FinishCredentialRefresh();
        return;
    }
    MqttCredentialRefreshState state;
    state.refresh_succeeded = true;
    {
        std::lock_guard<std::mutex> lock(mqtt_mutex_);
        // config_ retains the prior authority while its replacement is offline.
        state.has_client = client_ != nullptr || config_.has_mqtt_config;
        state.same_effect_authority = HasSameEffectAuthority(config_, *pending_credential_config_) ||
            (network_route_.refresh_scheduled() &&
             HasSamePinnedAuthority(config_, *pending_credential_config_));
    }
    const auto action = DecideMqttCredentialRefreshAction(state);
    if (action == MqttCredentialRefreshAction::kRestart && started_.load()) {
        {
            std::lock_guard<std::mutex> lock(mqtt_mutex_);
            effect_authority_active_ = false;
            AdvanceConnectionEpochLocked();
            ResetEffectAuthorityLocked();
        }
        credential_refresh_.MarkRestartPending();
        if (!ShouldDeferCredentialRefresh()) {
            ESP_LOGW(TAG, "MQTT authority changed; restarting to isolate refreshed session");
            esp_restart();
        }
        return;
    }
    if (!RetireClientForRefresh() || !started_.load()) return;
    if (ShouldDeferCredentialRefresh()) return;

    // Teardown can wait for callbacks. Reload after it, then use the cloud
    // service's exact credential fence for the final attachment linearization.
    latest = LoadMqttSnapshot();
    if (latest == nullptr) {
        RetryClientReplacement();
        return;
    }
    pending_credential_config_ = std::move(latest);
    {
        std::lock_guard<std::mutex> lock(mqtt_mutex_);
        if (!HasUsableMqttConfig(*pending_credential_config_) ||
            (config_.has_mqtt_config &&
             !HasSameEffectAuthority(config_, *pending_credential_config_) &&
             !(network_route_.refresh_scheduled() &&
               HasSamePinnedAuthority(config_, *pending_credential_config_)))) {
            RetryClientReplacement();
            return;
        }
    }
    if (!StartClient(*pending_credential_config_, route_generation)) {
        if (started_.load() && !client_lifecycle_failed_.load()) RetryClientReplacement();
        return;
    }
    connecting_.store(false);
    FinishCredentialRefresh();
}

bool UnifiedMqttService::HasClient() const {
    std::lock_guard<std::mutex> lock(mqtt_mutex_);
    return client_ != nullptr;
}

bool UnifiedMqttService::IsCurrentClientGeneration(uint32_t generation,
                                                   uint64_t connection_epoch) const {
    std::lock_guard<std::mutex> lock(mqtt_mutex_);
    return started_.load() && connected_.load() && client_ != nullptr &&
           client_generation_ == generation &&
           (connection_epoch == 0 || connection_epoch_ == connection_epoch);
}

void UnifiedMqttService::AdvanceConnectionEpochLocked() {
    if (++connection_epoch_ == 0) ++connection_epoch_;
    message_assembly_ = {};
    outbound_.ClearPayloads();
    ClearDeferredAckHandoffsLocked();
    stream_.OnConnectionEpochAdvancedLocked();
}

void UnifiedMqttService::ResetEffectAuthorityLocked() {
    shadow_effects_.ResetAuthorityLocked();
    command_ledger_.ResetAuthority();
    in_flight_commands_ = {};
    stream_.ForgetClosedStreamsLocked();
}

bool UnifiedMqttService::IsCommandContextCurrentLocked(
    const CommandPublishContext& context) const {
    return started_.load() && connected_.load() && client_ != nullptr &&
           client_generation_ == context.client_generation &&
           connection_epoch_ == context.connection_epoch;
}

bool UnifiedMqttService::IsBindingReplayCurrentLocked(MqttCommandLedger::Ticket ticket,
                                                      uint32_t binding_epoch) const {
    // The ledger holds at most kCapacity entries, so every binding-scoped result it can still
    // replay is among the last kCapacity such completions recorded here.
    for (const auto& scope : binding_replay_scopes_) {
        if (scope.ticket.authority == ticket.authority && scope.ticket.sequence == ticket.sequence) {
            return binding_epoch != 0 && scope.binding_epoch == binding_epoch;
        }
    }
    return false;
}

bool UnifiedMqttService::IsStreamScopeCurrentLocked(uint32_t client_generation,
                                                    uint64_t connection_epoch) const {
    return started_.load() && connected_.load() && effect_authority_active_ &&
           client_ != nullptr && client_generation == client_generation_ &&
           connection_epoch == connection_epoch_;
}

bool UnifiedMqttService::PostPublicationEventLocked() {
    // Both producers hold client_api_mutex_ and mqtt_mutex_. The SDK overlay
    // only copies this wakeup into its independent zero-timeout custom queue;
    // it must never take the SDK API lock or run callbacks here.
    esp_mqtt_event_t event = {};
    event.event_id = MQTT_USER_EVENT;
    event.client = client_;
    return esp_mqtt_dispatch_custom_event(client_, &event) == ESP_OK;
}

void UnifiedMqttService::QueueEffectReceipt(const std::string& payload,
                                            uint32_t generation, uint64_t connection_epoch) {
    // dispatch_custom_event 只以零超时投递 SDK event queue，不获取 SDK API 锁。
    // client_api_mutex_ 保证指针在投递期间不会被 Stop/destroy 或凭据替换。
    std::lock_guard<std::mutex> api_lock(client_api_mutex_);
    std::lock_guard<std::mutex> lock(mqtt_mutex_);
    if (!started_.load() || !connected_.load() || !effect_authority_active_ || client_ == nullptr ||
        client_generation_ != generation || connection_epoch_ != connection_epoch ||
        outbound_.receipts_full()) return;
    if (!outbound_.PushReceipt({generation, connection_epoch,
            "devices/" + config_.mqtt_device_key + "/effects/receipt", payload},
            [this]() { return PostPublicationEventLocked(); })) {
        ESP_LOGW(TAG, "Device effect receipt event queue is unavailable; outcome remains cached");
    }
}

bool UnifiedMqttService::QueueCommandPublicationWithApiLock(const CommandPublishContext& context,
                                                            const std::string& payload,
                                                            const StreamLeasePtr& stream_lease,
                                                            bool terminal_stream_event,
                                                            bool display_stream) {
    std::lock_guard<std::mutex> lock(mqtt_mutex_);
    if (!IsCommandContextCurrentLocked(context) ||
        !stream_.IsStreamPublicationCurrentLocked(stream_lease, terminal_stream_event, display_stream)) {
        ESP_LOGW(TAG, "Dropping command output: original MQTT connection is no longer current");
        return false;
    }
    const auto budget = outbound_.CheckPublicationBudget(payload.size());
    const bool count_limit_reached = budget == OutboundQueue::Admission::kCountLimit;
    if (budget != OutboundQueue::Admission::kAccepted) {
        ESP_LOGW(TAG, "Dropping command output: publication queue is full reason=%s "
                     "publication_count=%u publication_bytes=%u request_bytes=%u",
                 count_limit_reached ? "count_limit" : "byte_limit",
                 static_cast<unsigned>(outbound_.publication_count()),
                 static_cast<unsigned>(outbound_.publication_bytes()),
                 static_cast<unsigned>(payload.size()));
        return false;
    }
    if (outbound_.PushPublication(
            {context, payload, stream_lease, terminal_stream_event, display_stream},
            [this]() { return PostPublicationEventLocked(); }) != OutboundQueue::Admission::kAccepted) {
        ESP_LOGW(TAG, "Dropping command output: SDK event loop is unavailable");
        return false;
    }
    return true;
}

bool UnifiedMqttService::QueueCommandPublication(const CommandPublishContext& context,
                                                const std::string& payload,
                                                const StreamLeasePtr& stream_lease,
                                                bool terminal_stream_event,
                                                bool display_stream) {
    if (context.ack_topic.empty() || context.ack_topic.size() > kMaxCommandPublicationTopicBytes ||
        payload.size() > kMaxCommandPublicationPayloadBytes) {
        ESP_LOGW(TAG, "Dropping command output: topic or payload exceeds the publication limit");
        return false;
    }
    // Only post a zero-timeout SDK event here. Taking its API lock while holding
    // mqtt_mutex_ would invert the SDK callback's existing lock order.
    std::lock_guard<std::mutex> api_lock(client_api_mutex_);
    return QueueCommandPublicationWithApiLock(context, payload, stream_lease,
                                              terminal_stream_event, display_stream);
}

void UnifiedMqttService::ClearDeferredAckHandoffsLocked() {
    for (size_t index = 0; index < deferred_ack_handoff_count_; ++index) {
        const size_t slot =
            (deferred_ack_handoff_head_ + index) % deferred_ack_handoffs_.size();
        deferred_ack_handoffs_[slot] = {};
    }
    deferred_ack_handoff_head_ = 0;
    deferred_ack_handoff_count_ = 0;
    deferred_ack_handoff_bytes_ = 0;
}

void UnifiedMqttService::DrainDeferredAckHandoffs() {
    for (size_t drained = 0; drained < deferred_ack_handoffs_.size(); ++drained) {
        DeferredAckHandoff handoff;
        {
            std::lock_guard<std::mutex> lock(mqtt_mutex_);
            if (deferred_ack_handoff_count_ == 0) {
                return;
            }
            handoff = std::move(deferred_ack_handoffs_[deferred_ack_handoff_head_]);
            deferred_ack_handoffs_[deferred_ack_handoff_head_] = {};
            deferred_ack_handoff_head_ =
                (deferred_ack_handoff_head_ + 1) % deferred_ack_handoffs_.size();
            --deferred_ack_handoff_count_;
            deferred_ack_handoff_bytes_ -= handoff.payload.size();
        }
        QueueCommandPublication(handoff.context, handoff.payload);
    }
}

void UnifiedMqttService::DrainCommandPublications(esp_mqtt_client_handle_t event_client) {
    // ESP-MQTT runs its event loop under its recursive API lock, keeping
    // event_client alive and serializing reconnect. Do not acquire client_api_mutex_
    // here: Stop may hold it while waiting for the SDK callback to finish.
    for (size_t attempt = 0; attempt < kMaxCommandPublications; ++attempt) {
        PendingCommandPublication publication;
        {
            std::lock_guard<std::mutex> lock(mqtt_mutex_);
            if (!started_.load() || !connected_.load() || client_ != event_client ||
                !outbound_.PopPublication(publication)) return;
            if (publication.context.client_generation != client_generation_ ||
                publication.context.connection_epoch != connection_epoch_ ||
                !stream_.IsStreamPublicationCurrentLocked(publication.stream_lease,
                    publication.terminal_stream_event, publication.display_stream)) continue;
        }
        // This admission may finish on the original client after Stop revokes
        // service state. QoS0 direct publish cannot leave an outbox item for a
        // later connection. A write failure can synchronously dispatch DISCONNECTED,
        // so mqtt_mutex_ must be released and no queue/event reference may survive.
        if (esp_mqtt_client_publish(event_client, publication.context.ack_topic.c_str(),
                publication.payload.data(), static_cast<int>(publication.payload.size()), 0, 0) < 0) {
            ESP_LOGW(TAG, "Command output was not sent; it will not be retried on another connection");
        }
    }
}

std::string UnifiedMqttService::CopyTopic(
    const std::string DeviceCloudConfig::*member) const {
    std::lock_guard<std::mutex> lock(mqtt_mutex_);
    return config_.*member;
}

void UnifiedMqttService::MqttEventHandler(void* arg, esp_event_base_t event_base,
                                          int32_t event_id, void* event_data) {
    (void)event_base;
    (void)event_id;
    auto* instance = static_cast<ClientInstance*>(arg);
    auto* event = static_cast<esp_mqtt_event_handle_t>(event_data);
    if (instance != nullptr && instance->service != nullptr && event != nullptr &&
        event->client == instance->handle) {
        instance->service->HandleMqttEvent(event, instance->generation);
    }
}

void UnifiedMqttService::HandleMqttEvent(esp_mqtt_event_handle_t event, uint32_t generation) {
    constexpr size_t kMaxMqttPayloadBytes = 256 * 1024;
    bool wake_publisher = false;
    bool schedule_message = false;
    bool drain_command_publications = false;
    bool report_sdk_stack = false;
    uint32_t sdk_stack_free = 0;
    const esp_mqtt_client_handle_t event_client = event->client;
    // The worker may run after Wi-Fi has already switched to a different AP.
    const uint32_t wifi_generation = event->event_id == MQTT_EVENT_CONNECTED && wifi_trial_observer_
        ? wifi_trial_observer_->CloudLinkGeneration() : 0;
    uint32_t event_generation = 0;
    uint64_t event_epoch = 0;
    std::string completed_topic;
    std::string completed_payload;
    {
        std::lock_guard<std::mutex> lock(mqtt_mutex_);
        if (!started_.load() || event->client != client_ || client_generation_ != generation ||
            client_lifecycle_failed_.load()) {
            return;
        }
        event_generation = generation;
        sdk_stack_free = static_cast<uint32_t>(uxTaskGetStackHighWaterMark(nullptr));
        if (sdk_stack_free < mqtt_sdk_stack_min_free_) {
            mqtt_sdk_stack_min_free_ = sdk_stack_free;
            report_sdk_stack = true;
        }
        if (event->event_id == MQTT_EVENT_CONNECTED) {
            AdvanceConnectionEpochLocked();
            connected_.store(true);
            transport_recovery_.MarkConnected();
            pending_connection_ = {client_generation_, wifi_generation, connection_epoch_};
        } else if (event->event_id == MQTT_EVENT_DISCONNECTED) {
            if (connected_.exchange(false)) {
                disconnected_pending_ = true;
            }
            AdvanceConnectionEpochLocked();
        } else if (event->event_id == MQTT_USER_EVENT) {
            // The SDK has consumed the shared wakeup. A producer arriving
            // during the bounded drain may now reserve the next one.
            outbound_.OnWakeupConsumed();
            drain_command_publications = true;
            // ESP-MQTT 在持 SDK 递归 API 锁时运行此回调；同线程 enqueue 不反转锁序。
            PendingEffectReceipt receipt;
            while (outbound_.PopReceipt(receipt)) {
                if (connected_.load() && effect_authority_active_ &&
                    receipt.client_generation == client_generation_ &&
                    receipt.connection_epoch == connection_epoch_) {
                    if (esp_mqtt_client_enqueue(client_, receipt.topic.c_str(),
                            receipt.payload.data(), receipt.payload.size(), 0, 0, true) < 0)
                        ESP_LOGW(TAG, "Device effect receipt could not enter the current MQTT outbox");
                }
            }
        } else if (event->event_id == MQTT_EVENT_ERROR && event->error_handle != nullptr &&
                   event->error_handle->error_type == MQTT_ERROR_TYPE_TCP_TRANSPORT) {
            transport_recovery_.RecordTransportFailure();
        } else if (event->event_id == MQTT_EVENT_PUBLISHED) {
            wake_publisher = reliable_publish_.OnPublished(client_generation_, event->msg_id);
        } else if (event->event_id == MQTT_EVENT_DELETED) {
            wake_publisher = reliable_publish_.OnDeleted(client_generation_, event->msg_id);
        } else if (event->event_id == MQTT_EVENT_DATA && connected_.load()) {
            const bool valid_lengths = event->current_data_offset >= 0 &&
                                       event->data_len >= 0 && event->total_data_len >= 0 &&
                                       static_cast<size_t>(event->total_data_len) <=
                                           kMaxMqttPayloadBytes &&
                                       event->current_data_offset <= event->total_data_len &&
                                       event->data_len <=
                                           event->total_data_len - event->current_data_offset;
            const bool starts_message = event->current_data_offset == 0;
            if (starts_message) {
                message_assembly_ = {};
                if (valid_lengths) {
                    message_assembly_.active = true;
                    message_assembly_.client_generation = client_generation_;
                    message_assembly_.connection_epoch = connection_epoch_;
                    message_assembly_.total_length =
                        static_cast<size_t>(event->total_data_len);
                    if (event->topic != nullptr && event->topic_len > 0) {
                        message_assembly_.topic.assign(event->topic,
                                                       static_cast<size_t>(event->topic_len));
                    }
                    message_assembly_.payload.reserve(message_assembly_.total_length);
                    if (event->data != nullptr && event->data_len > 0) {
                        message_assembly_.payload.append(
                            event->data, static_cast<size_t>(event->data_len));
                    }
                }
            } else if (valid_lengths && message_assembly_.active &&
                       message_assembly_.client_generation == client_generation_ &&
                       message_assembly_.connection_epoch == connection_epoch_ &&
                       message_assembly_.total_length ==
                           static_cast<size_t>(event->total_data_len) &&
                       message_assembly_.payload.size() ==
                           static_cast<size_t>(event->current_data_offset)) {
                if (event->data != nullptr && event->data_len > 0) {
                    message_assembly_.payload.append(
                        event->data, static_cast<size_t>(event->data_len));
                }
            } else {
                message_assembly_ = {};
            }

            if (message_assembly_.active && message_assembly_.payload.size() ==
                                                 message_assembly_.total_length) {
                schedule_message = true;
                event_generation = message_assembly_.client_generation;
                event_epoch = message_assembly_.connection_epoch;
                completed_topic = std::move(message_assembly_.topic);
                completed_payload = std::move(message_assembly_.payload);
                message_assembly_ = {};
            }
        }
    }
    if (report_sdk_stack) {
        ESP_LOGI(TAG, "MQTT SDK stack minimum free=%u bytes", static_cast<unsigned>(sdk_stack_free));
    }
    if (wake_publisher && publish_ack_semaphore_ != nullptr) {
        xSemaphoreGive(publish_ack_semaphore_);
    }
    switch (event->event_id) {
        case MQTT_EVENT_CONNECTED:
            ESP_LOGI(TAG, "Unified MQTT connected: generation=%u",
                     static_cast<unsigned>(event_generation));
            break;
        case MQTT_EVENT_DISCONNECTED:
            ESP_LOGW(TAG, "Unified MQTT disconnected; ESP-MQTT will reconnect");
            break;
        case MQTT_EVENT_DATA:
            if (!schedule_message) {
                ESP_LOGW(TAG, "Ignoring invalid or incomplete MQTT payload fragment");
                break;
            }
            {
                const size_t topic_bytes = completed_topic.size();
                const size_t payload_bytes = completed_payload.size();
                auto context = std::unique_ptr<PendingMessage>(
                    new (std::nothrow) PendingMessage{
                        event_generation,
                        event_epoch,
                        std::move(completed_topic),
                        std::move(completed_payload),
                    });
                PendingMessage* pending = context.get();
                const char* drop_reason = nullptr;
                if (pending == nullptr) {
                    drop_reason = "object_alloc_failed";
                } else if (xQueueSend(message_queue_, &pending, 0) != pdTRUE) {
                    drop_reason = "queue_send_rejected";
                }
                if (drop_reason != nullptr) {
                    // The worker and allocator can progress between these failure-adjacent samples.
                    const int64_t at_us_sample = esp_timer_get_time();
                    const UBaseType_t queue_depth_sample = uxQueueMessagesWaiting(message_queue_);
                    const size_t default_free = heap_caps_get_free_size(MALLOC_CAP_DEFAULT);
                    const size_t default_largest = heap_caps_get_largest_free_block(MALLOC_CAP_DEFAULT);
                    ESP_LOGE(TAG, "MQTT message dropped: reason=%s topic_bytes=%u payload_bytes=%u "
                                 "object_bytes=%u queue_depth_sample=%u at_us_sample=%" PRId64
                                 " default_free=%u default_largest=%u",
                             drop_reason, static_cast<unsigned>(topic_bytes),
                             static_cast<unsigned>(payload_bytes),
                             static_cast<unsigned>(sizeof(PendingMessage)),
                             static_cast<unsigned>(queue_depth_sample), at_us_sample,
                             static_cast<unsigned>(default_free),
                             static_cast<unsigned>(default_largest));
                } else {
                    context.release();
                }
            }
            break;
        case MQTT_EVENT_DELETED:
            ESP_LOGW(TAG, "MQTT outbox deleted expired message: msg_id=%d", event->msg_id);
            break;
        case MQTT_EVENT_ERROR:
            ESP_LOGW(TAG, "MQTT transport error");
            if (event->error_handle != nullptr &&
                event->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED &&
                (event->error_handle->connect_return_code == MQTT_CONNECTION_REFUSE_BAD_USERNAME ||
                 event->error_handle->connect_return_code ==
                     MQTT_CONNECTION_REFUSE_NOT_AUTHORIZED)) {
                ESP_LOGW(TAG, "MQTT credentials were rejected; refreshing bootstrap credentials");
                ScheduleCredentialRefresh(event_generation);
            }
            break;
        default:
            break;
    }
    if (drain_command_publications) DrainCommandPublications(event_client);
}

void UnifiedMqttService::OnConnected(const PendingConnection& connection) {
    const auto current = [&]() {
        return IsCurrentClientGeneration(connection.client_generation, connection.connection_epoch);
    };
    if (!current()) return;
    SubscribeTopics();
    for (const auto& hook : dispatch_.connected_hooks()) {
        if (!current()) return;
        hook.handle(hook.context);
    }
    if (!current()) return;
    if (wifi_trial_observer_ != nullptr && connection.wifi_generation != 0) {
        wifi_trial_observer_->NotifyCloudReachable(connection.wifi_generation);
    }
    if (!current()) return;
    ota_appearance_.OnConnected();
    PublishTelemetry();
    shadow_report_pending_.store(false);
    PublishShadowReport();
    std::lock_guard<std::mutex> lock(mqtt_mutex_);
    if (!started_.load() || !connected_.load() || client_generation_ != connection.client_generation ||
        connection_epoch_ != connection.connection_epoch) return;
    if (telemetry_timer_ == nullptr) {
        telemetry_timer_ = xTimerCreate(
            "mqtt_telemetry", pdMS_TO_TICKS(kTelemetryIntervalMs), pdTRUE,
            this, TelemetryTimerCallback);
    }
    if (telemetry_timer_ != nullptr) {
        xTimerStart(telemetry_timer_, 0);
    }
}

void UnifiedMqttService::SubscribeTopics() {
    std::lock_guard<std::mutex> api_lock(client_api_mutex_);
    esp_mqtt_client_handle_t client = nullptr;
    std::array<std::string, 4 + MqttDispatchTable::kMaxTopicRoutes> topics;
    {
        std::lock_guard<std::mutex> lock(mqtt_mutex_);
        if (!started_.load() || client_ == nullptr) {
            return;
        }
        client = client_;
        topics[0] = config_.mqtt_topic_shadow_desired;
        topics[1] = config_.mqtt_topic_ota_notify;
        topics[2] = config_.mqtt_topic_commands;
        topics[3] = config_.mqtt_topic_pc_status;
        size_t next = 4;
        for (const auto& route : dispatch_.topic_routes()) {
            topics[next++] = MqttDispatchTable::SubscriptionTopic(config_, route);
        }
    }
    for (const std::string& topic : topics) {
        if (!topic.empty() && esp_mqtt_client_subscribe(client, topic.c_str(), 0) < 0) {
            ESP_LOGW(TAG, "Failed to subscribe %s", topic.c_str());
        }
    }
}

void UnifiedMqttService::HandleMessage(const std::string& topic,
                                       const std::string& payload, uint32_t generation,
                                       uint64_t connection_epoch) {
    const std::string ota_topic = CopyTopic(&DeviceCloudConfig::mqtt_topic_ota_notify);
    const std::string shadow_topic = CopyTopic(&DeviceCloudConfig::mqtt_topic_shadow_desired);
    const std::string commands_topic = CopyTopic(&DeviceCloudConfig::mqtt_topic_commands);
    const std::string pc_status_topic = CopyTopic(&DeviceCloudConfig::mqtt_topic_pc_status);
    for (const auto& route : dispatch_.topic_routes()) {
        const std::string route_topic = CopyTopic(route.topic);
        if (!route_topic.empty() && topic == route_topic) {
            route.handle(route.context, payload);
            return;
        }
    }
    if (topic == ota_topic) {
        ota_appearance_.HandleOtaNotification(payload);
        return;
    }
    if (topic == shadow_topic) {
        ApplyDesiredShadow(payload, generation, connection_epoch);
        return;
    }
    if (topic == pc_status_topic) {
        MqttStreamHandler::HandlePcStatus(payload);
        return;
    }
    std::string command_no;
    if (ExtractCommandNo(topic, commands_topic, command_no)) {
        const CommandPublishContext context{generation, connection_epoch, topic + "/ack"};
        HandleCommand(command_no, payload, context);
    }
}

void UnifiedMqttService::ApplyDesiredShadow(const std::string& payload,
                                           uint32_t generation, uint64_t connection_epoch) {
    MqttShadowEffectsHandler::DesiredFrame frame;
    if (!MqttShadowEffectsHandler::ParseDesired(payload, frame)) return;
    std::string receipt;
    {
        std::lock_guard<std::mutex> lock(mqtt_mutex_);
        if (!started_.load() || !connected_.load() || !effect_authority_active_ || client_ == nullptr ||
            client_generation_ != generation || connection_epoch_ != connection_epoch) {
            return;
        }
        receipt = shadow_effects_.ApplyEffectsLocked(frame, payload, config_.mqtt_device_key);
    }
    if (!receipt.empty()) QueueEffectReceipt(receipt, generation, connection_epoch);
    if (shadow_effects_.ApplyDesiredDomains(frame, ota_appearance_)) PublishShadowReport();
}

void UnifiedMqttService::ReconnectAfterCredentialChange() {
    if (!started_.load()) {
        if (!Start()) {
            ESP_LOGE(TAG, "Failed to restart MQTT service after device binding");
        }
        return;
    }
    StartConnectionAsync();
}

void UnifiedMqttService::HandleCommand(const std::string& command_no,
                                       const std::string& payload,
                                       const CommandPublishContext& context) {
    cJSON* request = ParseCommandJson(payload);
    std::string command;
    if (cJSON_IsObject(request)) {
        const cJSON* command_json = cJSON_GetObjectItemCaseSensitive(request, "command");
        if (!cJSON_IsString(command_json)) {
            command_json = cJSON_GetObjectItemCaseSensitive(request, "type");
        }
        if (cJSON_IsString(command_json) && command_json->valuestring != nullptr) {
            command = command_json->valuestring;
        }
    } else if (payload == "ping") {
        command = "ping";
    }

    const MqttStreamHandler::Request stream_request = MqttStreamHandler::ParseRequest(command, request);
    const MqttCommandRoute* route = stream_request.stream ? nullptr : dispatch_.FindCommand(command);
    // A bare JSON string "ping" has no command field but keeps its old ping reply.
    if (!stream_request.stream && route == nullptr && IsPingCommand(payload)) {
        route = dispatch_.FindCommand("ping");
        if (command.empty()) command = "ping";
    }
    const bool use_user_dispatcher = !stream_request.stream && route == nullptr &&
                                     user_command_dispatcher_.dispatch != nullptr &&
                                     !command.empty();
    const bool binding_scoped_replay =
        (route != nullptr && route->binding_scoped_replay) ||
        (use_user_dispatcher && user_command_dispatcher_.binding_scoped_replay);
    const bool potentially_async =
        (route != nullptr && route->handle_async != nullptr) || use_user_dispatcher;
    std::unique_lock<std::mutex> operation_lock = stream_.BeginCommand(stream_request);
    MqttCommandLedger::Admission admission;
    uint32_t binding_epoch = 0;
    size_t reserved_in_flight_index = in_flight_commands_.size();
    bool send_in_flight_binding_mismatch = false;
    {
        std::lock_guard<std::mutex> lock(mqtt_mutex_);
        if (!IsCommandContextCurrentLocked(context) || !effect_authority_active_) {
            cJSON_Delete(request);
            return;
        }
        // config_ is replaced only when a client attaches, which also advances the epoch the
        // context was just matched against. Its stamp was derived with the identity it attached,
        // so this is the binding that authenticated the command.
        binding_epoch = config_.binding_epoch;
        admission = command_ledger_.Begin(command_no, payload);
        // The ledger survives a same-identity rebind; an announce result replays only to the
        // binding that admitted it. Byte collisions keep the ledger's own result.
        if (binding_scoped_replay &&
            admission.disposition == MqttCommandLedger::Disposition::kReplay &&
            !IsBindingReplayCurrentLocked(admission.ticket, binding_epoch)) {
            admission.acknowledgement =
                "{\"status\":\"error\",\"errorCode\":\"command_result_unavailable\"}";
        } else if (admission.disposition == MqttCommandLedger::Disposition::kInFlight) {
            for (auto& slot : in_flight_commands_) {
                if (slot.active && slot.ticket.authority == admission.ticket.authority &&
                    slot.ticket.sequence == admission.ticket.sequence) {
                    if (!slot.binding_scoped_replay ||
                        (binding_epoch != 0 && slot.binding_epoch == binding_epoch)) {
                        slot.context = context;
                    } else {
                        send_in_flight_binding_mismatch = true;
                    }
                    break;
                }
            }
        } else if (admission.disposition == MqttCommandLedger::Disposition::kExecute &&
                   potentially_async) {
            size_t active_user_in_flight = 0;
            if (use_user_dispatcher) {
                for (const auto& slot : in_flight_commands_) {
                    if (slot.active && slot.is_user_command &&
                        command_ledger_.IsInFlight(slot.ticket)) {
                        ++active_user_in_flight;
                    }
                }
            }
            if (use_user_dispatcher && active_user_in_flight >= kMaxUserInFlightCommands) {
                const std::string busy_ack = "{\"status\":\"error\",\"errorCode\":\"busy\"}";
                if (command_ledger_.Complete(admission.ticket, busy_ack) &&
                    binding_scoped_replay) {
                    binding_replay_scopes_[next_binding_replay_scope_] = {admission.ticket,
                                                                          binding_epoch};
                    next_binding_replay_scope_ =
                        (next_binding_replay_scope_ + 1) % binding_replay_scopes_.size();
                }
                admission.disposition = MqttCommandLedger::Disposition::kReject;
                admission.acknowledgement = busy_ack;
            } else {
                for (size_t index = 0; index < in_flight_commands_.size(); ++index) {
                    auto& slot = in_flight_commands_[index];
                    if (!slot.active || !command_ledger_.IsInFlight(slot.ticket)) {
                        slot = {true,
                                admission.ticket,
                                context,
                                binding_epoch,
                                binding_scoped_replay,
                                use_user_dispatcher};
                        reserved_in_flight_index = index;
                        break;
                    }
                }
            }
        }
    }
    if (admission.disposition != MqttCommandLedger::Disposition::kExecute) {
        if (stream_request.exact_stop && admission.disposition == MqttCommandLedger::Disposition::kReplay) {
            stream_.ScopeExactStopReplay(stream_request, context, admission.completion_scope,
                                         admission.acknowledgement);
        }
        cJSON_Delete(request);
        if (operation_lock.owns_lock()) operation_lock.unlock();
        if (send_in_flight_binding_mismatch) {
            QueueCommandPublication(
                context, "{\"status\":\"error\",\"errorCode\":\"command_result_unavailable\"}");
        } else if (admission.disposition != MqttCommandLedger::Disposition::kInFlight) {
            QueueCommandPublication(context, admission.acknowledgement);
        }
        return;
    }

    bool handled = false;
    bool success = false;
    MqttCommandLedger::CompletionScope completion_scope;
    std::string error_code;
    cJSON* result = cJSON_CreateObject();
    if (stream_request.stream) {
        handled = true;
        success = stream_.Execute(stream_request, command, command_no, payload, request, context,
                                  result, error_code, completion_scope);
        operation_lock.unlock();
    } else if (route != nullptr && route->handle != nullptr) {
        handled = true;
        success = route->handle(route->context, {request, binding_epoch}, result, error_code);
    } else if (potentially_async) {
        const MqttDeferredCommandToken token{admission.ticket, binding_epoch, binding_scoped_replay};
        const MqttCommandExecOutcome outcome =
            (route != nullptr && route->handle_async != nullptr)
                ? route->handle_async(route->context, {request, binding_epoch}, token, result,
                                      error_code)
                : user_command_dispatcher_.dispatch(user_command_dispatcher_.context, command,
                                                    command_no, payload, {request, binding_epoch},
                                                    token, result, error_code);
        if (outcome == MqttCommandExecOutcome::kInFlight) {
            cJSON_Delete(result);
            cJSON_Delete(request);
            return;
        }
        handled = (outcome != MqttCommandExecOutcome::kUnsupported);
        success = (outcome == MqttCommandExecOutcome::kCompletedOk);
    }

    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "status", success ? "ok" : "error");
    if (success) {
        cJSON_AddItemToObject(root, "result", result);
    } else {
        cJSON_Delete(result);
        cJSON_AddStringToObject(root, "errorCode",
                                handled && !error_code.empty() ? error_code.c_str()
                                                               : "unsupported_command");
    }
    cJSON_Delete(request);
    const std::string ack_payload = EncodeJson(root);
    cJSON_Delete(root);
    {
        std::lock_guard<std::mutex> lock(mqtt_mutex_);
        if (reserved_in_flight_index < in_flight_commands_.size()) {
            auto& slot = in_flight_commands_[reserved_in_flight_index];
            if (slot.active && slot.ticket.authority == admission.ticket.authority &&
                slot.ticket.sequence == admission.ticket.sequence) {
                slot = {};
            }
        }
        // A completed operation remains replayable after a transport epoch
        // changes. The ledger ticket rejects completion after authority reset.
        if (command_ledger_.Complete(admission.ticket, ack_payload, completion_scope) &&
            binding_scoped_replay) {
            binding_replay_scopes_[next_binding_replay_scope_] = {admission.ticket, binding_epoch};
            next_binding_replay_scope_ =
                (next_binding_replay_scope_ + 1) % binding_replay_scopes_.size();
        }
    }

    if (QueueCommandPublication(context, ack_payload)) {
        ESP_LOGI(TAG, "Command %s response queued for its original connection: %s", command_no.c_str(),
                 success ? "ok" : (handled ? "rejected" : "unsupported"));
    } else {
        ESP_LOGW(TAG, "Failed to acknowledge command %s", command_no.c_str());
    }
}

bool UnifiedMqttService::CompleteDeferredCommand(
    const MqttDeferredCommandToken& token, bool success,
    std::string_view result_json_or_error_code) {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "status", success ? "ok" : "error");
    if (success) {
        cJSON* parsed_result = nullptr;
        if (!result_json_or_error_code.empty()) {
            const std::string json_copy(result_json_or_error_code);
            parsed_result = ParseCommandJson(json_copy);
            if (!cJSON_IsObject(parsed_result)) {
                cJSON_Delete(parsed_result);
                parsed_result = nullptr;
            }
        }
        cJSON_AddItemToObject(root, "result",
                              parsed_result != nullptr ? parsed_result : cJSON_CreateObject());
    } else {
        const std::string code(result_json_or_error_code.empty() ? "command_failed"
                                                                 : result_json_or_error_code);
        cJSON_AddStringToObject(root, "errorCode", code.c_str());
    }
    std::string ack_payload = EncodeJson(root);
    cJSON_Delete(root);

    CommandPublishContext publish_context;
    bool has_publish_context = false;
    bool should_publish = false;
    {
        std::lock_guard<std::mutex> lock(mqtt_mutex_);
        for (auto& slot : in_flight_commands_) {
            if (slot.active && slot.ticket.authority == token.ticket.authority &&
                slot.ticket.sequence == token.ticket.sequence) {
                publish_context = slot.context;
                has_publish_context = true;
                slot = {};
                break;
            }
        }
        // Always complete in the ledger even while a client is detached for same-authority
        // credential refresh (effect_authority_active_ == false); the ledger's authority and
        // sequence fence rejects completions across authority resets.
        if (!command_ledger_.Complete(token.ticket, ack_payload)) {
            return false;
        }
        if (token.binding_scoped_replay) {
            binding_replay_scopes_[next_binding_replay_scope_] = {token.ticket,
                                                                  token.binding_epoch};
            next_binding_replay_scope_ =
                (next_binding_replay_scope_ + 1) % binding_replay_scopes_.size();
        }
        should_publish =
            has_publish_context && IsCommandContextCurrentLocked(publish_context);
    }
    if (!should_publish) {
        return true;
    }
    if (publish_context.ack_topic.empty() ||
        publish_context.ack_topic.size() > kMaxCommandPublicationTopicBytes ||
        ack_payload.size() > kMaxCommandPublicationPayloadBytes) {
        ESP_LOGW(TAG, "Dropping command output: topic or payload exceeds the publication limit");
        return true;
    }
    // Never block app_main waiting on client_api_mutex_ while mqtt_worker performs TLS
    // init/start/stop; hand off to mqtt_worker if the API lock is currently contended.
    std::unique_lock<std::mutex> api_lock(client_api_mutex_, std::try_to_lock);
    if (api_lock.owns_lock()) {
        QueueCommandPublicationWithApiLock(publish_context, ack_payload);
        return true;
    }
    const char* drop_reason = nullptr;
    size_t handoff_count_sample = 0;
    size_t handoff_bytes_sample = 0;
    const size_t request_bytes = ack_payload.size();
    {
        std::lock_guard<std::mutex> lock(mqtt_mutex_);
        handoff_count_sample = deferred_ack_handoff_count_;
        handoff_bytes_sample = deferred_ack_handoff_bytes_;
        if (!IsCommandContextCurrentLocked(publish_context)) {
            drop_reason = "connection_not_current";
        } else if (deferred_ack_handoff_count_ >= deferred_ack_handoffs_.size()) {
            drop_reason = "count_limit";
        } else if (request_bytes > kMaxCommandPublicationBytes - deferred_ack_handoff_bytes_) {
            drop_reason = "byte_limit";
        } else {
            const size_t tail =
                (deferred_ack_handoff_head_ + deferred_ack_handoff_count_) %
                deferred_ack_handoffs_.size();
            deferred_ack_handoffs_[tail] = {std::move(publish_context),
                                            std::move(ack_payload)};
            ++deferred_ack_handoff_count_;
            deferred_ack_handoff_bytes_ += request_bytes;
        }
    }
    if (drop_reason != nullptr) {
        ESP_LOGW(TAG,
                 "Dropping deferred command output during worker handoff: reason=%s "
                 "handoff_count=%u handoff_bytes=%u request_bytes=%u (cached in ledger)",
                 drop_reason, static_cast<unsigned>(handoff_count_sample),
                 static_cast<unsigned>(handoff_bytes_sample),
                 static_cast<unsigned>(request_bytes));
    }
    return true;
}

void UnifiedMqttService::TelemetryTimerCallback(TimerHandle_t timer) {
    auto* service = static_cast<UnifiedMqttService*>(pvTimerGetTimerID(timer));
    if (service != nullptr && service->started_.load()) {
        service->telemetry_pending_.store(true);
    }
}

void UnifiedMqttService::PublishTelemetry() {
    wifi_ap_record_t access_point = {};
    const bool has_wifi = esp_wifi_sta_get_ap_info(&access_point) == ESP_OK;
    const esp_app_desc_t* app = esp_app_get_description();
    const esp_partition_t* running = esp_ota_get_running_partition();

    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "firmware", app != nullptr ? app->version : "unknown");
    if (has_wifi) {
        cJSON_AddNumberToObject(root, "wifi_rssi", access_point.rssi);
    }
    shadow_effects_.AddTelemetry(root);
    cJSON_AddNumberToObject(root, "free_heap", esp_get_free_heap_size());
    cJSON_AddNumberToObject(root, "minimum_free_heap_size", esp_get_minimum_free_heap_size());
    cJSON_AddNumberToObject(root, "uptime_ms",
                           static_cast<double>(esp_timer_get_time() / 1000));
    cJSON_AddStringToObject(root, "ota_slot", running != nullptr ? running->label : "unknown");
    const std::string payload = EncodeJson(root);
    cJSON_Delete(root);
    const bool telemetry_queued = Publish(CopyTopic(&DeviceCloudConfig::mqtt_topic_telemetry), payload);
    ESP_LOGI(TAG, "MQTT health: connected=%d internal_free=%u internal_largest=%u stack_min_free=%u "
                 "psram_free=%u psram_largest=%u telemetry_queued=%d dma_free=%u dma_largest=%u",
             connected_.load(),
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
             static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)),
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
             telemetry_queued,
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
}

void UnifiedMqttService::PublishChangedVoiceIdentity() {
    if (!started_.load() || !connected_.load()) return;
    MqttVoiceIdentityReport state;
    if (shadow_effects_.ReadChangedIdentity(state)) PublishShadowReport(&state);
}

void UnifiedMqttService::PublishShadowReport(const MqttVoiceIdentityReport* voice_state) {
    std::string identity_report;
    const std::string payload =
        shadow_effects_.BuildShadowReport(ota_appearance_, voice_state, identity_report);
    if (Publish(CopyTopic(&DeviceCloudConfig::mqtt_topic_shadow_report), payload))
        shadow_effects_.RecordIdentityReport(std::move(identity_report));
}

void UnifiedMqttService::SetAppearanceService(MqttAppearanceBinding appearance) {
    ota_appearance_.SetAppearance(appearance);
}

void UnifiedMqttService::RequestShadowReport() {
    if (started_.load()) {
        shadow_report_pending_.store(true);
    }
}

void UnifiedMqttService::RequestTelemetryPublish() {
    if (started_.load()) {
        telemetry_pending_.store(true);
    }
}

bool UnifiedMqttService::Publish(const std::string& topic, const std::string& payload) {
    if (topic.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> api_lock(client_api_mutex_);
    esp_mqtt_client_handle_t client = nullptr;
    uint32_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(mqtt_mutex_);
        if (!connected_.load() || client_ == nullptr) {
            return false;
        }
        client = client_;
        generation = client_generation_;
    }
    if (esp_mqtt_client_enqueue(
            client, topic.c_str(), payload.data(), payload.size(), 0, 0, true) < 0) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mqtt_mutex_);
    return client_ == client && client_generation_ == generation;
}

bool UnifiedMqttService::PublishWithAck(const std::string& topic,
                                        const std::string& payload) {
    if (publish_ack_semaphore_ == nullptr || topic.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> reliable_lock(reliable_publish_mutex_);
    xSemaphoreTake(publish_ack_semaphore_, 0);

    const TickType_t started_at = xTaskGetTickCount();
    const TickType_t timeout = pdMS_TO_TICKS(kReliablePublishTimeoutMs);
    uint32_t generation = 0;
    int message_id = -1;

    {
        std::lock_guard<std::mutex> lock(mqtt_mutex_);
        const auto& pending = reliable_publish_.pending();
        if (pending.message_id >= 0) {
            if (pending.client_generation != client_generation_) {
                reliable_publish_.ClearPending();
            } else if (pending.topic != topic || pending.payload != payload) {
                ESP_LOGW(TAG, "Another reliable MQTT publish is still pending");
                return false;
            } else {
                generation = pending.client_generation;
                message_id = pending.message_id;
                if (pending.acknowledged) {
                    reliable_publish_.ClearPending();
                    return true;
                }
            }
        }
    }

    while (xTaskGetTickCount() - started_at < timeout) {
        if (message_id >= 0) {
            break;
        }
        {
            std::lock_guard<std::mutex> api_lock(client_api_mutex_);
            esp_mqtt_client_handle_t client = nullptr;
            uint64_t published_before_enqueue = 0;
            {
                std::lock_guard<std::mutex> lock(mqtt_mutex_);
                if (!connected_.load() || client_ == nullptr) {
                    return false;
                }
                client = client_;
                generation = client_generation_;
                published_before_enqueue = reliable_publish_.sequence();
            }
            message_id = esp_mqtt_client_enqueue(
                client, topic.c_str(), payload.data(), payload.size(), 1, 0, true);
            if (message_id >= 0) {
                std::lock_guard<std::mutex> lock(mqtt_mutex_);
                if (client_ != client || client_generation_ != generation) {
                    return false;
                }
                const bool already_acknowledged = reliable_publish_.AcknowledgedSince(
                    generation, message_id, published_before_enqueue);
                reliable_publish_.Track(generation, message_id, already_acknowledged, topic, payload);
            }
        }
        if (message_id < 0) {
            vTaskDelay(pdMS_TO_TICKS(kReliablePublishRetryMs));
        }
    }
    if (message_id < 0) {
        ESP_LOGW(TAG, "Reliable MQTT publish could not enter the outbox");
        return false;
    }

    while (true) {
        {
            std::lock_guard<std::mutex> lock(mqtt_mutex_);
            if (!reliable_publish_.IsTracking(generation, message_id)) {
                return false;
            }
            if (reliable_publish_.pending().acknowledged) {
                reliable_publish_.ClearPending();
                return true;
            }
        }
        const TickType_t elapsed = xTaskGetTickCount() - started_at;
        if (elapsed >= timeout) {
            break;
        }
        xSemaphoreTake(publish_ack_semaphore_, timeout - elapsed);
    }

    {
        std::lock_guard<std::mutex> lock(mqtt_mutex_);
        if (reliable_publish_.IsTracking(generation, message_id) &&
            reliable_publish_.pending().acknowledged) {
            reliable_publish_.ClearPending();
            return true;
        }
    }
    ESP_LOGW(TAG, "Reliable MQTT publish is still awaiting PUBACK: msg_id=%d", message_id);
    return false;
}

}  // namespace rodakos
