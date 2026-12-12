#pragma once

#include "phone_os/app_actor_loop.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>

struct cJSON;

namespace rodak {

class AppCtx;

// Zero-allocation borrowed view over a parsed JSON value. Valid for the duration of the callback.
class JsonValueView {
public:
    constexpr JsonValueView() = default;
    explicit constexpr JsonValueView(const cJSON* node) : node_(node) {}

    bool IsValid() const { return node_ != nullptr; }
    bool IsNull() const;
    bool IsBool() const;
    bool IsNumber() const;
    bool IsString() const;
    bool IsObject() const;
    bool IsArray() const;

    bool BoolOr(bool fallback = false) const;
    int64_t IntOr(int64_t fallback = 0) const;
    double NumberOr(double fallback = 0.0) const;
    std::string_view StringOr(std::string_view fallback = {}) const;

    bool HasField(std::string_view key) const;
    JsonValueView GetField(std::string_view key) const;

    const cJSON* raw() const { return node_; }

private:
    const cJSON* node_ = nullptr;
};

// Structured JSON object writer used for command result payloads and telemetry fields.
class JsonObjectWriter {
public:
    explicit JsonObjectWriter(cJSON* target) : target_(target) {}
    JsonObjectWriter(const JsonObjectWriter&) = delete;
    JsonObjectWriter& operator=(const JsonObjectWriter&) = delete;

    void AddBool(std::string_view key, bool value);
    void AddInt(std::string_view key, int64_t value);
    void AddNumber(std::string_view key, double value);
    void AddString(std::string_view key, std::string_view value);
    void AddNull(std::string_view key);

    template <typename Fn>
    void AddObject(std::string_view key, Fn&& build_nested) {
        cJSON* child = BeginNestedObject(key);
        if (child != nullptr) {
            JsonObjectWriter nested_writer(child);
            build_nested(nested_writer);
        }
    }

    cJSON* raw() const { return target_; }

private:
    cJSON* BeginNestedObject(std::string_view key);
    cJSON* target_ = nullptr;
};

using TelemetryWriter = JsonObjectWriter;

// Writer for a single declarative shadow reported field value.
class ShadowFieldWriter {
public:
    ShadowFieldWriter(cJSON* parent, std::string_view key) : parent_(parent), key_(key) {}
    ShadowFieldWriter(const ShadowFieldWriter&) = delete;
    ShadowFieldWriter& operator=(const ShadowFieldWriter&) = delete;

    void SetBool(bool value);
    void SetInt(int64_t value);
    void SetNumber(double value);
    void SetString(std::string_view value);
    void SetNull();

    template <typename Fn>
    void SetObject(Fn&& build_nested) {
        cJSON* obj = BeginObject();
        if (obj != nullptr) {
            JsonObjectWriter writer(obj);
            build_nested(writer);
        }
    }

    bool written() const { return written_; }

private:
    cJSON* BeginObject();
    cJSON* parent_ = nullptr;
    std::string_view key_;
    bool written_ = false;
};

enum class CmdResult : uint8_t {
    kDone = 0,
    kDeferred = 1,
};

// Immediate command reply builder when a CommandHandler returns CmdResult::kDone.
class CommandReply {
public:
    explicit CommandReply(cJSON* result_object) : writer_(result_object) {}
    CommandReply(const CommandReply&) = delete;
    CommandReply& operator=(const CommandReply&) = delete;

    JsonObjectWriter& Writer() { return writer_; }
    void AddBool(std::string_view key, bool value) { writer_.AddBool(key, value); }
    void AddInt(std::string_view key, int64_t value) { writer_.AddInt(key, value); }
    void AddNumber(std::string_view key, double value) { writer_.AddNumber(key, value); }
    void AddString(std::string_view key, std::string_view value) { writer_.AddString(key, value); }

    void Fail(std::string_view error_code) {
        failed_ = true;
        error_code_.assign(error_code.empty() ? "command_failed" : error_code);
    }

    bool failed() const { return failed_; }
    std::string_view error_code() const { return error_code_; }

private:
    JsonObjectWriter writer_;
    bool failed_ = false;
    std::string error_code_;
};

struct DeferredCompletionBackend {
    void* context = nullptr;
    std::weak_ptr<void> lifetime_guard{};
    bool (*complete)(void* context, const std::weak_ptr<void>& lifetime_guard,
                     uint64_t authority, uint64_t sequence,
                     uint32_t binding_epoch, bool binding_scoped_replay,
                     bool success, std::string_view json_or_error) = nullptr;
};

// Move-only completion handle for asynchronous commands returning CmdResult::kDeferred.
// UserApp state must only be accessed on app_main; completing a DeferredReply from an app_main
// callback refreshes shadow/telemetry snapshots synchronously, while completing from another
// thread safely records the MQTT completion and marshals snapshot refreshes back onto app_main.
// If destroyed while still pending, automatically completes with errorCode="command_abandoned"
// so MqttCommandLedger never leaks an eternal in-flight ticket.
class DeferredReply {
public:
    DeferredReply() = default;
    DeferredReply(DeferredCompletionBackend backend, uint64_t authority, uint64_t sequence,
                  uint32_t binding_epoch, bool binding_scoped_replay)
        : backend_(std::move(backend)),
          authority_(authority),
          sequence_(sequence),
          binding_epoch_(binding_epoch),
          binding_scoped_replay_(binding_scoped_replay),
          pending_(backend_.complete != nullptr) {}

    ~DeferredReply() {
        if (pending_) {
            CompleteError("command_abandoned");
        }
    }

    DeferredReply(const DeferredReply&) = delete;
    DeferredReply& operator=(const DeferredReply&) = delete;

    DeferredReply(DeferredReply&& other) noexcept { MoveFrom(std::move(other)); }
    DeferredReply& operator=(DeferredReply&& other) noexcept {
        if (this != &other) {
            if (pending_) {
                CompleteError("command_abandoned");
            }
            MoveFrom(std::move(other));
        }
        return *this;
    }

    bool IsPending() const { return pending_; }
    explicit operator bool() const { return pending_; }

    bool CompleteOk() { return CompleteOkJson("{}"); }
    bool CompleteOkJson(std::string_view result_object_json);
    bool CompleteError(std::string_view error_code);

    template <typename Fn>
    bool CompleteOk(Fn&& build_result) {
        if (!pending_) {
            return false;
        }
        return CompleteOkWithBuilder(
            [](void* fn_ptr, JsonObjectWriter& writer) {
                (*static_cast<std::remove_reference_t<Fn>*>(fn_ptr))(writer);
            },
            const_cast<void*>(static_cast<const void*>(&build_result)));
    }

    // Internal runtime hook used when the handler returned CmdResult::kDone synchronously.
    void Disarm() {
        pending_ = false;
        backend_ = {};
    }

private:
    bool CompleteOkWithBuilder(void (*invoker)(void*, JsonObjectWriter&), void* fn_ptr);
    void MoveFrom(DeferredReply&& other) noexcept {
        backend_ = std::move(other.backend_);
        authority_ = other.authority_;
        sequence_ = other.sequence_;
        binding_epoch_ = other.binding_epoch_;
        binding_scoped_replay_ = other.binding_scoped_replay_;
        pending_ = other.pending_;
        other.pending_ = false;
        other.backend_ = {};
    }

    DeferredCompletionBackend backend_{};
    uint64_t authority_ = 0;
    uint64_t sequence_ = 0;
    uint32_t binding_epoch_ = 0;
    bool binding_scoped_replay_ = false;
    bool pending_ = false;
};

struct AppCtxOps {
    void* runtime = nullptr;
    bool (*post_event)(void* runtime, const Event& event) = nullptr;
    void (*signal_user_bits)(void* runtime, uint32_t user_bits) = nullptr;
    void (*request_shadow_report)(void* runtime) = nullptr;
    void (*request_telemetry_publish)(void* runtime) = nullptr;
    bool (*is_cloud_connected)(void* runtime) = nullptr;
    int64_t (*now_ms)(void* runtime) = nullptr;
    void* (*lookup_service)(void* runtime, std::string_view name) = nullptr;
};

// Single-threaded execution context passed to every UserApp callback on app_main.
class AppCtx {
public:
    AppCtx(void* user_state = nullptr, const AppCtxOps& ops = {})
        : user_state_(user_state), ops_(ops) {}

    void* raw_state() const { return user_state_; }

    template <typename StateT>
    StateT& State() const {
        return *static_cast<StateT*>(user_state_);
    }

    bool PostToApp(const Event& event) const {
        return ops_.post_event != nullptr ? ops_.post_event(ops_.runtime, event) : false;
    }

    void SignalUserBits(uint32_t user_mask) const {
        if (ops_.signal_user_bits != nullptr) {
            ops_.signal_user_bits(ops_.runtime, user_mask);
        }
    }

    void RequestShadowReport() const {
        if (ops_.request_shadow_report != nullptr) {
            ops_.request_shadow_report(ops_.runtime);
        }
    }

    void RequestTelemetryPublish() const {
        if (ops_.request_telemetry_publish != nullptr) {
            ops_.request_telemetry_publish(ops_.runtime);
        }
    }

    bool IsCloudConnected() const {
        return ops_.is_cloud_connected != nullptr ? ops_.is_cloud_connected(ops_.runtime) : false;
    }

    int64_t NowMs() const {
        return ops_.now_ms != nullptr ? ops_.now_ms(ops_.runtime) : 0;
    }

    void* LookupService(std::string_view service_name) const {
        return ops_.lookup_service != nullptr ? ops_.lookup_service(ops_.runtime, service_name)
                                              : nullptr;
    }

    template <typename ServiceT>
    ServiceT* Service(std::string_view service_name) const {
        return static_cast<ServiceT*>(LookupService(service_name));
    }

private:
    void* user_state_ = nullptr;
    AppCtxOps ops_{};
};

using CommandHandler = CmdResult (*)(AppCtx& ctx, JsonValueView payload,
                                     CommandReply& reply, DeferredReply& deferred);

struct CommandDef {
    std::string_view name;
    CommandHandler handler = nullptr;
};

struct ShadowFieldDef {
    std::string_view key;
    bool (*apply)(AppCtx& ctx, JsonValueView desired_value) = nullptr;
    void (*report)(AppCtx& ctx, ShadowFieldWriter& out) = nullptr;
};

// Compile-time declarative UserApp descriptor (zero heap allocation, zero std::function).
struct UserAppDescriptor {
    std::string_view app_name;
    std::span<const CommandDef> commands{};
    std::span<const ShadowFieldDef> shadow{};
    void (*on_system_ready)(AppCtx& ctx) = nullptr;
    void (*on_telemetry)(AppCtx& ctx, TelemetryWriter& out) = nullptr;
    void (*on_event)(AppCtx& ctx, const Event& event) = nullptr;
    uint32_t timer_period_ms = 0;
    uint32_t deferred_command_timeout_ms = 15'000;
};

// Optional marker base / trait helper for stateful user applications.
struct UserApp {};

}  // namespace rodak

namespace rodakos {
using rodak::AppCtx;
using rodak::CmdResult;
using rodak::CommandDef;
using rodak::CommandHandler;
using rodak::CommandReply;
using rodak::DeferredReply;
using rodak::JsonObjectWriter;
using rodak::JsonValueView;
using rodak::ShadowFieldDef;
using rodak::ShadowFieldWriter;
using rodak::TelemetryWriter;
using rodak::UserApp;
using rodak::UserAppDescriptor;
}  // namespace rodakos
