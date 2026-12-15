#include "phone_os/user_app_runtime.h"

#ifdef ESP_PLATFORM
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#endif

#include <cJSON.h>
#include <esp_log.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <limits>

namespace rodak {
namespace {

constexpr const char* TAG = "UserApp";

std::string EncodeJsonObject(cJSON* obj) {
    if (obj == nullptr) {
        return "{}";
    }
    char* text = cJSON_PrintUnformatted(obj);
    if (text == nullptr) {
        return "{}";
    }
    std::string out(text);
    cJSON_free(text);
    return out;
}

cJSON* ParseStrictJsonObject(const std::string& json_text) {
    if (json_text.empty()) {
        return nullptr;
    }
    const char* end = nullptr;
    cJSON* parsed =
        cJSON_ParseWithLengthOpts(json_text.c_str(), json_text.size() + 1, &end, true);
    if (end != json_text.c_str() + json_text.size() || !cJSON_IsObject(parsed)) {
        cJSON_Delete(parsed);
        return nullptr;
    }
    return parsed;
}

void MergeJsonObjectFieldsInto(const std::string& encoded_object, cJSON* target_root) {
    if (!cJSON_IsObject(target_root) || encoded_object.empty() || encoded_object == "{}") {
        return;
    }
    cJSON* source = ParseStrictJsonObject(encoded_object);
    if (source == nullptr) {
        return;
    }
    cJSON* child = source->child;
    source->child = nullptr;
    while (child != nullptr) {
        cJSON* next = child->next;
        child->next = nullptr;
        child->prev = nullptr;
        if (child->string != nullptr) {
            cJSON_DeleteItemFromObjectCaseSensitive(target_root, child->string);
            cJSON_AddItemToObject(target_root, child->string, child);
        } else {
            cJSON_Delete(child);
        }
        child = next;
    }
    cJSON_Delete(source);
}

}  // namespace

ActorCallbacks UserAppRuntime::MakeActorCallbacks(UserAppRuntime* self) {
    return ActorCallbacks{
        .context = self,
        .pump_internal_work = PumpInternalWorkThunk,
        .on_command = OnActorCommandThunk,
        .on_coalesced_signals = OnActorSignalsThunk,
        .on_event = OnActorEventThunk,
        .on_led_tick = OnActorLedTickThunk,
        .on_user_timer = OnActorUserTimerThunk,
        .on_health_tick = OnActorHealthTickThunk,
        .next_external_deadline_us = NextExternalDeadlineUsThunk,
    };
}

ActorScheduleConfig UserAppRuntime::MakeScheduleConfig(const UserAppDescriptor& descriptor,
                                                       const ActorScheduleConfig& overrides) {
    ActorScheduleConfig cfg = overrides;
    if (descriptor.timer_period_ms > 0) {
        cfg.user_timer_period_us = static_cast<int64_t>(descriptor.timer_period_ms) * 1000;
    }
    return cfg;
}

UserAppRuntime::UserAppRuntime(const UserAppDescriptor& descriptor,
                               void* user_state,
                               rodakos::UnifiedMqttService* mqtt_service,
                               const ActorPlatformOps& platform_ops,
                               const UserAppRuntimeHooks& hooks,
                               std::span<const UserServiceEntry> services,
                               const ActorScheduleConfig& schedule_overrides)
    : descriptor_(descriptor),
      mqtt_service_(mqtt_service),
      platform_ops_(platform_ops),
      hooks_(hooks),
      services_(services),
      app_ctx_(user_state,
               AppCtxOps{
                   .runtime = this,
                   .post_event = [](void* rt, const Event& ev) {
                       return static_cast<UserAppRuntime*>(rt)->PostToApp(ev);
                   },
                   .signal_user_bits = [](void* rt, uint32_t user_bits) {
                       const uint32_t shifted = user_bits << ActorSignalBits::kUserShift;
                       if (shifted != 0) {
                           static_cast<UserAppRuntime*>(rt)->actor_loop_.SignalBits(shifted);
                       }
                   },
                   .request_shadow_report = [](void* rt) {
                       static_cast<UserAppRuntime*>(rt)->shadow_report_requested_ = true;
                   },
                   .request_telemetry_publish = [](void* rt) {
                       static_cast<UserAppRuntime*>(rt)->telemetry_publish_requested_ = true;
                   },
                   .is_cloud_connected = [](void* rt) {
                       auto* self = static_cast<UserAppRuntime*>(rt);
                       return self->mqtt_service_ != nullptr && self->mqtt_service_->IsConnected();
                   },
                   .now_ms = [](void* rt) -> int64_t {
                       return static_cast<UserAppRuntime*>(rt)->NowUs() / 1000;
                   },
                   .lookup_service = [](void* rt, std::string_view name) -> void* {
                       auto* self = static_cast<UserAppRuntime*>(rt);
                       for (const auto& entry : self->services_) {
                           if (entry.name == name) {
                               return entry.instance;
                           }
                       }
                       return nullptr;
                   },
               }),
      actor_loop_(platform_ops, MakeActorCallbacks(this),
                  MakeScheduleConfig(descriptor, schedule_overrides)),
      lifetime_cell_(std::make_shared<RuntimeLifetimeCell>()),
      deferred_timeout_us_(static_cast<int64_t>(descriptor.deferred_command_timeout_ms) * 1000) {
    lifetime_cell_->runtime = this;
}

UserAppRuntime::~UserAppRuntime() {
    if (lifetime_cell_ != nullptr) {
        std::lock_guard<std::recursive_mutex> lock(lifetime_cell_->mutex);
        lifetime_cell_->runtime = nullptr;
    }
}

int64_t UserAppRuntime::NowUs() const {
    if (platform_ops_.now_us != nullptr) {
        return platform_ops_.now_us(platform_ops_.context);
    }
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::microseconds>(now).count();
}

UserAppRuntime::ActorThreadId UserAppRuntime::CurrentActorThreadId() {
#ifdef ESP_PLATFORM
    // ESP-IDF's pthread_self() asserts on FreeRTOS tasks not created via pthread_create()
    // (including app_main and xTaskCreate* workers).
    return static_cast<void*>(xTaskGetCurrentTaskHandle());
#else
    return std::this_thread::get_id();
#endif
}

void UserAppRuntime::BindActorThread() {
    const auto current = CurrentActorThreadId();
    std::lock_guard<std::mutex> lock(deferred_mutex_);
    actor_thread_id_ = current;
    actor_thread_bound_ = true;
}

void UserAppRuntime::SetDeferredCommandTimeoutMs(uint32_t timeout_ms) {
    std::lock_guard<std::mutex> lock(deferred_mutex_);
    deferred_timeout_us_ = static_cast<int64_t>(timeout_ms) * 1000;
}

int64_t UserAppRuntime::EarliestDeferredDeadlineUs() {
    std::lock_guard<std::mutex> lock(deferred_mutex_);
    if (deferred_timeout_us_ <= 0) {
        return std::numeric_limits<int64_t>::max();
    }
    int64_t earliest = std::numeric_limits<int64_t>::max();
    for (const auto& slot : active_deferred_) {
        if (slot.active) {
            earliest = std::min(earliest, slot.deadline_us);
        }
    }
    return earliest;
}

void UserAppRuntime::TrackDeferredDeadline(const rodakos::MqttDeferredCommandToken& token) {
    const int64_t now_us = NowUs();
    std::lock_guard<std::mutex> lock(deferred_mutex_);
    if (deferred_timeout_us_ <= 0) {
        return;
    }
    for (auto& slot : active_deferred_) {
        if (!slot.active) {
            slot.active = true;
            slot.token = token;
            slot.deadline_us = now_us + deferred_timeout_us_;
            return;
        }
    }
}

void UserAppRuntime::ClearActiveDeferredLocked(uint64_t authority, uint64_t sequence) {
    for (auto& slot : active_deferred_) {
        if (slot.active && slot.token.ticket.authority == authority &&
            slot.token.ticket.sequence == sequence) {
            slot = {};
            return;
        }
    }
}

bool UserAppRuntime::SweepExpiredDeferredCommandsOnAppMain() {
    const int64_t now_us = NowUs();
    std::array<rodakos::MqttDeferredCommandToken,
               rodakos::UnifiedMqttService::kMaxUserInFlightCommands>
        expired{};
    size_t expired_count = 0;
    {
        std::lock_guard<std::mutex> lock(deferred_mutex_);
        if (deferred_timeout_us_ <= 0) {
            return false;
        }
        for (auto& slot : active_deferred_) {
            if (slot.active && now_us >= slot.deadline_us) {
                expired[expired_count++] = slot.token;
                slot = {};
            }
        }
    }
    if (expired_count == 0) {
        return false;
    }
    for (size_t i = 0; i < expired_count; ++i) {
        if (mqtt_service_ != nullptr) {
            mqtt_service_->CompleteDeferredCommand(expired[i], false, "command_timeout");
        }
    }
    return true;
}

bool UserAppRuntime::AttachToMqtt() {
    if (mqtt_service_ == nullptr) {
        return false;
    }
    if (!descriptor_.commands.empty()) {
        if (!mqtt_service_->SetUserCommandDispatcher({
                .context = this,
                .dispatch = OnMqttCommand,
                .binding_scoped_replay = false,
            })) {
            return false;
        }
    }
    if (!descriptor_.shadow.empty()) {
        if (!mqtt_service_->SetUserShadowContributor({
                .context = this,
                .apply_desired = OnMqttDesiredShadow,
                .add_reported = OnMqttAddReportedShadow,
            })) {
            return false;
        }
    }
    if (descriptor_.on_telemetry != nullptr) {
        if (!mqtt_service_->SetUserTelemetryContributor({
                .context = this,
                .add_telemetry = OnMqttAddTelemetry,
            })) {
            return false;
        }
    }
    if (!mqtt_service_->RegisterConnectedHook({
            .handle = OnMqttConnected,
            .context = this,
        })) {
        return false;
    }
    if (!mqtt_service_->RegisterDisconnectedHook({
            .handle = OnMqttDisconnected,
            .context = this,
        })) {
        return false;
    }
    return true;
}

void UserAppRuntime::StartOnAppMain() {
    BindActorThread();
    if (started_on_app_main_) {
        return;
    }
    started_on_app_main_ = true;
    if (descriptor_.on_system_ready != nullptr) {
        descriptor_.on_system_ready(app_ctx_);
    }
    RefreshSnapshotsOnAppMain();
    FlushPendingPublishRequestsOnAppMain();
    if (hooks_.on_after_dispatch != nullptr) {
        hooks_.on_after_dispatch(hooks_.context, NowUs());
    }
}

uint32_t UserAppRuntime::PollOnce() {
    BindActorThread();
    return actor_loop_.PollOnce();
}

void UserAppRuntime::RunLoop() {
    BindActorThread();
    actor_loop_.Run();
}

void UserAppRuntime::RefreshSnapshotsOnAppMain() {
    std::string reported_encoded = "{}";
    if (!descriptor_.shadow.empty()) {
        cJSON* reported_obj = cJSON_CreateObject();
        if (reported_obj != nullptr) {
            for (const auto& field : descriptor_.shadow) {
                if (!field.key.empty() && field.report != nullptr) {
                    ShadowFieldWriter writer(reported_obj, field.key);
                    field.report(app_ctx_, writer);
                }
            }
            reported_encoded = EncodeJsonObject(reported_obj);
            cJSON_Delete(reported_obj);
        }
    }

    std::string telemetry_encoded = "{}";
    if (descriptor_.on_telemetry != nullptr) {
        cJSON* telemetry_obj = cJSON_CreateObject();
        if (telemetry_obj != nullptr) {
            TelemetryWriter writer(telemetry_obj);
            descriptor_.on_telemetry(app_ctx_, writer);
            telemetry_encoded = EncodeJsonObject(telemetry_obj);
            cJSON_Delete(telemetry_obj);
        }
    }

    std::lock_guard<std::mutex> lock(snapshot_mutex_);
    cached_reported_shadow_json_ = std::move(reported_encoded);
    cached_telemetry_json_ = std::move(telemetry_encoded);
}

void UserAppRuntime::FlushPendingPublishRequestsOnAppMain() {
    const bool report_due = shadow_report_requested_;
    const bool telemetry_due = telemetry_publish_requested_;
    shadow_report_requested_ = false;
    telemetry_publish_requested_ = false;
    if (mqtt_service_ != nullptr) {
        if (report_due) {
            mqtt_service_->RequestShadowReport();
        }
        if (telemetry_due) {
            mqtt_service_->RequestTelemetryPublish();
        }
    }
}

int UserAppRuntime::FindCommandIndex(std::string_view name) const {
    for (size_t i = 0; i < descriptor_.commands.size(); ++i) {
        if (descriptor_.commands[i].name == name &&
            descriptor_.commands[i].handler != nullptr) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

rodakos::MqttCommandExecOutcome UserAppRuntime::OnMqttCommand(
    void* context, std::string_view command_name, std::string_view,
    std::string_view raw_payload, const rodakos::MqttCommandRequest&,
    const rodakos::MqttDeferredCommandToken& token, cJSON*, std::string& error_code) {
    auto* self = static_cast<UserAppRuntime*>(context);
    const int cmd_index = self->FindCommandIndex(command_name);
    if (cmd_index < 0) {
        return rodakos::MqttCommandExecOutcome::kUnsupported;
    }
    if (raw_payload.size() > kMaxInlineCommandPayloadBytes) {
        error_code = "payload_too_large";
        return rodakos::MqttCommandExecOutcome::kCompletedError;
    }

    uint16_t reserved_slot = 0;
    uint32_t seq = 0;
    bool found_slot = false;
    {
        std::lock_guard<std::mutex> lock(self->command_slot_mutex_);
        for (size_t i = 0; i < self->command_slots_.size(); ++i) {
            if (!self->command_slots_[i].occupied) {
                auto& slot = self->command_slots_[i];
                slot.occupied = true;
                slot.command_index = static_cast<uint16_t>(cmd_index);
                seq = ++self->next_command_seq_;
                slot.sequence = seq;
                slot.token = token;
                slot.payload_len = raw_payload.size();
                if (!raw_payload.empty()) {
                    std::memcpy(slot.payload.data(), raw_payload.data(), raw_payload.size());
                }
                slot.payload[raw_payload.size()] = '\0';
                reserved_slot = static_cast<uint16_t>(i);
                found_slot = true;
                break;
            }
        }
    }

    if (!found_slot) {
        error_code = "busy";
        return rodakos::MqttCommandExecOutcome::kCompletedError;
    }

    const ActorCommandItem item{
        .command_index = static_cast<uint16_t>(cmd_index),
        .slot_index = reserved_slot,
        .sequence = seq,
        .ticket_tag = token.ticket.sequence,
    };
    if (!self->actor_loop_.TryEnqueueCommand(item)) {
        {
            std::lock_guard<std::mutex> lock(self->command_slot_mutex_);
            auto& slot = self->command_slots_[reserved_slot];
            if (slot.occupied && slot.sequence == seq) {
                slot.occupied = false;
            }
        }
        error_code = "busy";
        return rodakos::MqttCommandExecOutcome::kCompletedError;
    }

    return rodakos::MqttCommandExecOutcome::kInFlight;
}

bool UserAppRuntime::OnMqttDesiredShadow(void* context, const cJSON* desired_object) {
    auto* self = static_cast<UserAppRuntime*>(context);
    if (!cJSON_IsObject(desired_object) || self->descriptor_.shadow.empty()) {
        return false;
    }

    bool matched_any = false;
    {
        std::lock_guard<std::mutex> lock(self->snapshot_mutex_);
        cJSON* staged = ParseStrictJsonObject(self->pending_desired_shadow_json_);
        if (staged == nullptr) {
            staged = cJSON_CreateObject();
        }
        for (const auto& field : self->descriptor_.shadow) {
            if (field.key.empty()) {
                continue;
            }
            const std::string key_str(field.key);
            const cJSON* item =
                cJSON_GetObjectItemCaseSensitive(desired_object, key_str.c_str());
            if (item == nullptr) {
                continue;
            }
            cJSON* dup = cJSON_Duplicate(item, true);
            if (dup != nullptr) {
                cJSON_DeleteItemFromObjectCaseSensitive(staged, key_str.c_str());
                cJSON_AddItemToObject(staged, key_str.c_str(), dup);
                matched_any = true;
            }
        }
        if (matched_any) {
            self->pending_desired_shadow_json_ = EncodeJsonObject(staged);
        }
        cJSON_Delete(staged);
    }

    if (matched_any) {
        self->actor_loop_.SignalBits(ActorSignalBits::kShadowDesired);
    }
    // Always return false here: when matched, app_main applies the field(s), updates the cached
    // reported snapshot, and calls RequestShadowReport() so no pre-apply stale echo is sent.
    return false;
}

void UserAppRuntime::OnMqttAddReportedShadow(void* context, cJSON* reported_root) {
    auto* self = static_cast<UserAppRuntime*>(context);
    std::string snapshot;
    {
        std::lock_guard<std::mutex> lock(self->snapshot_mutex_);
        snapshot = self->cached_reported_shadow_json_;
    }
    MergeJsonObjectFieldsInto(snapshot, reported_root);
}

void UserAppRuntime::OnMqttAddTelemetry(void* context, cJSON* telemetry_root) {
    auto* self = static_cast<UserAppRuntime*>(context);
    std::string snapshot;
    {
        std::lock_guard<std::mutex> lock(self->snapshot_mutex_);
        snapshot = self->cached_telemetry_json_;
    }
    MergeJsonObjectFieldsInto(snapshot, telemetry_root);
}

void UserAppRuntime::OnMqttConnected(void* context) {
    auto* self = static_cast<UserAppRuntime*>(context);
    self->actor_loop_.SignalBits(ActorSignalBits::kCloudConnected);
}

void UserAppRuntime::OnMqttDisconnected(void* context) {
    auto* self = static_cast<UserAppRuntime*>(context);
    self->actor_loop_.SignalBits(ActorSignalBits::kCloudDisconnected);
}

bool UserAppRuntime::CompleteDeferredFromApp(const std::weak_ptr<void>& lifetime_guard,
                                             uint64_t authority, uint64_t sequence,
                                             uint32_t binding_epoch, bool binding_scoped_replay,
                                             bool success, std::string_view json_or_error) {
    const std::shared_ptr<void> pinned = lifetime_guard.lock();
    if (pinned == nullptr) {
        return false;
    }
    auto* cell = static_cast<RuntimeLifetimeCell*>(pinned.get());
    std::lock_guard<std::recursive_mutex> live_lock(cell->mutex);
    UserAppRuntime* self = cell->runtime;
    if (self == nullptr) {
        return false;
    }

    bool on_actor_thread = false;
    {
        std::lock_guard<std::mutex> lock(self->deferred_mutex_);
        self->ClearActiveDeferredLocked(authority, sequence);
        on_actor_thread = (self->actor_thread_bound_ &&
                           CurrentActorThreadId() == self->actor_thread_id_);
    }
    if (on_actor_thread) {
        self->RefreshSnapshotsOnAppMain();
        self->FlushPendingPublishRequestsOnAppMain();
    } else {
        // Never touch UserApp callbacks or non-atomic actor flags off app_main; wake app_main via
        // Rule 1 system work so snapshot refreshes run serially on app_main.
        self->off_thread_completion_pending_.store(true, std::memory_order_release);
        self->actor_loop_.NotifyInternalWork();
    }
    if (self->mqtt_service_ == nullptr) {
        return false;
    }
    const rodakos::MqttDeferredCommandToken token{
        .ticket = {authority, sequence},
        .binding_epoch = binding_epoch,
        .binding_scoped_replay = binding_scoped_replay,
    };
    return self->mqtt_service_->CompleteDeferredCommand(token, success, json_or_error);
}

bool UserAppRuntime::PumpInternalWorkThunk(void* context) {
    auto* self = static_cast<UserAppRuntime*>(context);
    self->BindActorThread();
    bool ran = false;
    if (self->off_thread_completion_pending_.exchange(false, std::memory_order_acq_rel)) {
        self->RefreshSnapshotsOnAppMain();
        self->FlushPendingPublishRequestsOnAppMain();
        ran = true;
    }
    if (self->SweepExpiredDeferredCommandsOnAppMain()) {
        ran = true;
    }
    if (self->hooks_.pump_internal_work != nullptr &&
        self->hooks_.pump_internal_work(self->hooks_.context)) {
        ran = true;
    }
    return ran;
}

void UserAppRuntime::OnActorCommandThunk(void* context, const ActorCommandItem& item) {
    static_cast<UserAppRuntime*>(context)->HandleActorCommand(item);
}

void UserAppRuntime::OnActorSignalsThunk(void* context, uint32_t signal_bits) {
    static_cast<UserAppRuntime*>(context)->HandleActorSignals(signal_bits);
}

void UserAppRuntime::OnActorEventThunk(void* context, const Event& event) {
    auto* self = static_cast<UserAppRuntime*>(context);
    if (self->descriptor_.on_event != nullptr) {
        self->descriptor_.on_event(self->app_ctx_, event);
    }
    self->RefreshSnapshotsOnAppMain();
    self->FlushPendingPublishRequestsOnAppMain();
    if (self->hooks_.on_after_dispatch != nullptr) {
        self->hooks_.on_after_dispatch(self->hooks_.context, self->NowUs());
    }
}

void UserAppRuntime::OnActorLedTickThunk(void* context, int64_t now_us) {
    auto* self = static_cast<UserAppRuntime*>(context);
    self->SweepExpiredDeferredCommandsOnAppMain();
    if (self->hooks_.on_led_tick != nullptr) {
        self->hooks_.on_led_tick(self->hooks_.context, now_us);
    }
}

void UserAppRuntime::OnActorUserTimerThunk(void* context, int64_t now_us) {
    auto* self = static_cast<UserAppRuntime*>(context);
    if (self->descriptor_.on_event != nullptr) {
        const Event timer_event{
            .kind = EventKind::kUserTimer,
            .subkind = 0,
            .source_id = 0,
            .value_a = static_cast<int32_t>((now_us / 1000) & 0x7FFFFFFF),
            .value_b = 0,
            .sequence = 0,
        };
        self->descriptor_.on_event(self->app_ctx_, timer_event);
    }
    self->RefreshSnapshotsOnAppMain();
    self->FlushPendingPublishRequestsOnAppMain();
    if (self->hooks_.on_after_dispatch != nullptr) {
        self->hooks_.on_after_dispatch(self->hooks_.context, self->NowUs());
    }
}

void UserAppRuntime::OnActorHealthTickThunk(void* context, int64_t now_us,
                                            uint32_t lowest_stack_free) {
    auto* self = static_cast<UserAppRuntime*>(context);
    if (self->hooks_.on_health_tick != nullptr) {
        self->hooks_.on_health_tick(self->hooks_.context, now_us, lowest_stack_free);
    }
}

int64_t UserAppRuntime::NextExternalDeadlineUsThunk(void* context) {
    return static_cast<UserAppRuntime*>(context)->EarliestDeferredDeadlineUs();
}

void UserAppRuntime::HandleActorCommand(const ActorCommandItem& item) {
    rodakos::MqttDeferredCommandToken token{};
    std::string raw_payload;
    uint16_t cmd_index = item.command_index;
    bool valid_slot = false;
    {
        std::lock_guard<std::mutex> lock(command_slot_mutex_);
        if (item.slot_index < command_slots_.size()) {
            auto& slot = command_slots_[item.slot_index];
            if (slot.occupied && slot.sequence == item.sequence) {
                token = slot.token;
                cmd_index = slot.command_index;
                raw_payload.assign(slot.payload.data(), slot.payload_len);
                slot.occupied = false;
                valid_slot = true;
            }
        }
    }
    if (!valid_slot || cmd_index >= descriptor_.commands.size() ||
        descriptor_.commands[cmd_index].handler == nullptr) {
        return;
    }

    cJSON* parsed_request = ParseStrictJsonObject(raw_payload);
    cJSON* result_obj = cJSON_CreateObject();
    CommandReply reply(result_obj);
    {
        TrackDeferredDeadline(token);
        DeferredReply deferred(
            DeferredCompletionBackend{
                .lifetime_guard = lifetime_cell_,
                .complete = CompleteDeferredFromApp,
            },
            token.ticket.authority, token.ticket.sequence, token.binding_epoch,
            token.binding_scoped_replay);

        const CmdResult outcome = descriptor_.commands[cmd_index].handler(
            app_ctx_, JsonValueView(parsed_request), reply, deferred);

        RefreshSnapshotsOnAppMain();
        FlushPendingPublishRequestsOnAppMain();
        if (hooks_.on_after_dispatch != nullptr) {
            hooks_.on_after_dispatch(hooks_.context, NowUs());
        }

        if (outcome == CmdResult::kDone) {
            deferred.Disarm();
            {
                std::lock_guard<std::mutex> lock(deferred_mutex_);
                ClearActiveDeferredLocked(token.ticket.authority, token.ticket.sequence);
            }
            const std::string encoded_result =
                reply.failed() ? std::string(reply.error_code()) : EncodeJsonObject(result_obj);
            if (mqtt_service_ != nullptr) {
                mqtt_service_->CompleteDeferredCommand(token, !reply.failed(), encoded_result);
            }
        } else {
            ESP_LOGD(TAG, "Command '%.*s' deferred on app_main",
                     static_cast<int>(descriptor_.commands[cmd_index].name.size()),
                     descriptor_.commands[cmd_index].name.data());
        }
    }

    cJSON_Delete(result_obj);
    cJSON_Delete(parsed_request);
}

void UserAppRuntime::HandleActorSignals(uint32_t signal_bits) {
    if ((signal_bits & ActorSignalBits::kShadowDesired) != 0) {
        ApplyPendingDesiredShadowOnAppMain();
    }
    const bool got_conn = (signal_bits & ActorSignalBits::kCloudConnected) != 0;
    const bool got_disc = (signal_bits & ActorSignalBits::kCloudDisconnected) != 0;
    if (descriptor_.on_event != nullptr && (got_conn || got_disc)) {
        if (got_conn && got_disc) {
            if (app_ctx_.IsCloudConnected()) {
                descriptor_.on_event(app_ctx_, Event{.kind = EventKind::kCloudDisconnected});
                descriptor_.on_event(app_ctx_, Event{.kind = EventKind::kCloudConnected});
            } else {
                descriptor_.on_event(app_ctx_, Event{.kind = EventKind::kCloudConnected});
                descriptor_.on_event(app_ctx_, Event{.kind = EventKind::kCloudDisconnected});
            }
        } else if (got_conn) {
            descriptor_.on_event(app_ctx_, Event{.kind = EventKind::kCloudConnected});
        } else {
            descriptor_.on_event(app_ctx_, Event{.kind = EventKind::kCloudDisconnected});
        }
    }
    if (hooks_.on_system_signals != nullptr) {
        hooks_.on_system_signals(hooks_.context, signal_bits, app_ctx_);
    }
    const uint32_t user_bits = signal_bits >> ActorSignalBits::kUserShift;
    if (user_bits != 0 && descriptor_.on_event != nullptr) {
        descriptor_.on_event(app_ctx_,
                             Event{
                                 .kind = EventKind::kCustom,
                                 .subkind = 1,
                                 .source_id = 0,
                                 .value_a = static_cast<int32_t>(user_bits),
                             });
    }
    RefreshSnapshotsOnAppMain();
    FlushPendingPublishRequestsOnAppMain();
    if (hooks_.on_after_dispatch != nullptr) {
        hooks_.on_after_dispatch(hooks_.context, NowUs());
    }
}

void UserAppRuntime::ApplyPendingDesiredShadowOnAppMain() {
    std::string pending_json;
    {
        std::lock_guard<std::mutex> lock(snapshot_mutex_);
        pending_json.swap(pending_desired_shadow_json_);
    }
    if (pending_json.empty()) {
        return;
    }
    cJSON* desired = ParseStrictJsonObject(pending_json);
    if (desired == nullptr) {
        return;
    }
    bool touched = false;
    for (const auto& field : descriptor_.shadow) {
        if (field.key.empty()) {
            continue;
        }
        const std::string key_str(field.key);
        const cJSON* item = cJSON_GetObjectItemCaseSensitive(desired, key_str.c_str());
        if (item == nullptr) {
            continue;
        }
        touched = true;
        if (field.apply != nullptr && !field.apply(app_ctx_, JsonValueView(item))) {
            ESP_LOGW(TAG, "Rejected desired shadow field '%s'", key_str.c_str());
        }
    }
    cJSON_Delete(desired);
    if (touched) {
        shadow_report_requested_ = true;
    }
}

}  // namespace rodak
