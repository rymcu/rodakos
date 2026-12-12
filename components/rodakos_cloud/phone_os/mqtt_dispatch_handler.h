#pragma once

#include "phone_os/device_cloud_config.h"
#include "phone_os/mqtt_command_ledger.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

struct cJSON;

namespace rodakos {

// Domain routes run on the MQTT worker after the transport has matched the message to the
// current client generation and connection epoch. They only parse their small input and hand
// off to their own task; none may block on network, codec or session setup.

// An optional device-scoped topic the server lists in the MQTT config, such as
// devices/<key>/inbox/changed. It is subscribed only when the listed topic matches the device
// key, because a broker whose ACL lacks it may drop the whole connection on SUBSCRIBE.
struct MqttTopicRoute {
    const std::string DeviceCloudConfig::* topic = nullptr;
    const char* device_suffix = nullptr;
    void (*handle)(void* context, const std::string& payload) = nullptr;
    void* context = nullptr;
};

struct MqttCommandRequest {
    // The strictly parsed command document; nullptr for the literal "ping" text form.
    const cJSON* json = nullptr;
    // DeviceCloudConfig::binding_epoch of the client the command arrived on; 0 means unbound.
    uint32_t binding_epoch = 0;
};

enum class MqttCommandExecOutcome : uint8_t {
    kCompletedOk = 0,
    kCompletedError = 1,
    kInFlight = 2,
    kUnsupported = 3,
};

struct MqttDeferredCommandToken {
    MqttCommandLedger::Ticket ticket;
    uint32_t binding_epoch = 0;
    bool binding_scoped_replay = false;
};

// Runs once per ledger-admitted command number. Synchronous routes set |handle|; deferred/actor
// routes set |handle_async| and finish via UnifiedMqttService::CompleteDeferredCommand.
struct MqttCommandRoute {
    const char* command = nullptr;
    // The ledger survives a same-identity rebind; a binding-scoped result replays only to the
    // binding that admitted it.
    bool binding_scoped_replay = false;
    bool (*handle)(void* context, const MqttCommandRequest& request, cJSON* result,
                   std::string& error_code) = nullptr;
    void* context = nullptr;
    MqttCommandExecOutcome (*handle_async)(void* context, const MqttCommandRequest& request,
                                           const MqttDeferredCommandToken& token, cJSON* result,
                                           std::string& error_code) = nullptr;
};

// Declarative UserApp command bridge registered before UnifiedMqttService::Start().
struct MqttUserCommandDispatcher {
    void* context = nullptr;
    MqttCommandExecOutcome (*dispatch)(void* context, std::string_view command_name,
                                       std::string_view command_no, std::string_view raw_payload,
                                       const MqttCommandRequest& request,
                                       const MqttDeferredCommandToken& token, cJSON* result,
                                       std::string& error_code) = nullptr;
    bool binding_scoped_replay = false;
};

// Runs after each successful connect and subscribe, so signals missed while offline are
// recovered without waiting for the next poll.
struct MqttConnectedHook {
    void (*handle)(void* context) = nullptr;
    void* context = nullptr;
};

// Runs on the MQTT worker when an active broker connection drops or is detached.
struct MqttDisconnectedHook {
    void (*handle)(void* context) = nullptr;
    void* context = nullptr;
};

// Fixed before the service first starts, so the worker reads it without a lock and no route
// can be added, replaced or removed under a running client.
class MqttDispatchTable {
public:
    static constexpr size_t kMaxTopicRoutes = 2;
    static constexpr size_t kMaxCommandRoutes = 4;
    static constexpr size_t kMaxConnectedHooks = 2;
    static constexpr size_t kMaxDisconnectedHooks = 2;

    bool AddTopic(const MqttTopicRoute& route);
    bool AddCommand(const MqttCommandRoute& route);
    bool AddConnected(const MqttConnectedHook& hook);
    bool AddDisconnected(const MqttDisconnectedHook& hook);
    void Seal() { sealed_ = true; }
    bool sealed() const { return sealed_; }

    std::span<const MqttTopicRoute> topic_routes() const { return {topics_.data(), topic_count_}; }
    std::span<const MqttConnectedHook> connected_hooks() const {
        return {connected_.data(), connected_count_};
    }
    std::span<const MqttDisconnectedHook> disconnected_hooks() const {
        return {disconnected_.data(), disconnected_count_};
    }
    const MqttCommandRoute* FindCommand(const std::string& command) const;
    // The subscription for a route, or empty when the server did not list it for this device.
    static std::string SubscriptionTopic(const DeviceCloudConfig& config, const MqttTopicRoute& route);

private:
    std::array<MqttTopicRoute, kMaxTopicRoutes> topics_{};
    std::array<MqttCommandRoute, kMaxCommandRoutes> commands_{};
    std::array<MqttConnectedHook, kMaxConnectedHooks> connected_{};
    std::array<MqttDisconnectedHook, kMaxDisconnectedHooks> disconnected_{};
    size_t topic_count_ = 0;
    size_t command_count_ = 0;
    size_t connected_count_ = 0;
    size_t disconnected_count_ = 0;
    bool sealed_ = false;
};

MqttCommandRoute PingCommandRoute();

// realtime voice §8.2: the command carries only a sequence number; the text arrives over the
// voice session the handler later opens off the MQTT worker.
class MqttVoiceAnnounceCommand {
public:
    // Returns an empty string when accepted, otherwise the ACK errorCode (such as busy).
    using Handler = std::function<std::string(uint32_t announce_seq, bool urgent, uint32_t binding_epoch)>;
    void SetHandler(Handler handler) { handler_ = std::move(handler); }
    MqttCommandRoute Route();

private:
    static bool Handle(void* context, const MqttCommandRequest& request, cJSON* result,
                       std::string& error_code);
    Handler handler_;
};

}  // namespace rodakos
