#pragma once

#include <atomic>
#include <cstddef>
#include <functional>
#include <mutex>
#include <string>
#include <type_traits>
#include <utility>

struct cJSON;

namespace rodakos {

class OtaUpdateService;

struct MqttAppearanceOps {
    void (*set_state_publisher)(void* context, std::function<void()> publisher) = nullptr;
    bool (*is_busy)(const void* context) = nullptr;
    void (*on_network_ready)(void* context) = nullptr;
    void (*apply_desired_json)(void* context, const char* encoded) = nullptr;
    std::string (*reported_json)(const void* context) = nullptr;
};

struct MqttAppearanceBinding {
    void* context = nullptr;
    const MqttAppearanceOps* ops = nullptr;

    constexpr MqttAppearanceBinding() = default;
    constexpr MqttAppearanceBinding(std::nullptr_t) {}
    constexpr MqttAppearanceBinding(void* ctx, const MqttAppearanceOps* table)
        : context(ctx), ops(table) {}

    template <typename Service,
              typename = std::enable_if_t<!std::is_same_v<std::decay_t<Service>, void> &&
                                          !std::is_same_v<std::decay_t<Service>,
                                                          MqttAppearanceBinding>>>
    MqttAppearanceBinding(Service* service) : MqttAppearanceBinding(Bind(service)) {}

    explicit constexpr operator bool() const { return context != nullptr && ops != nullptr; }

    void SetStatePublisher(std::function<void()> publisher) const {
        if (context != nullptr && ops != nullptr && ops->set_state_publisher != nullptr) {
            ops->set_state_publisher(context, std::move(publisher));
        }
    }

    bool IsBusy() const {
        return context != nullptr && ops != nullptr && ops->is_busy != nullptr &&
               ops->is_busy(context);
    }

    void OnNetworkReady() const {
        if (context != nullptr && ops != nullptr && ops->on_network_ready != nullptr) {
            ops->on_network_ready(context);
        }
    }

    void ApplyDesiredJson(const char* encoded) const {
        if (context != nullptr && ops != nullptr && ops->apply_desired_json != nullptr) {
            ops->apply_desired_json(context, encoded);
        }
    }

    std::string ReportedJson() const {
        if (context != nullptr && ops != nullptr && ops->reported_json != nullptr) {
            return ops->reported_json(context);
        }
        return {};
    }

    template <typename Service>
    static MqttAppearanceBinding Bind(Service* service) {
        if (service == nullptr) return {};
        static const MqttAppearanceOps kOps{
            [](void* ctx, std::function<void()> publisher) {
                static_cast<Service*>(ctx)->SetStatePublisher(std::move(publisher));
            },
            [](const void* ctx) { return static_cast<const Service*>(ctx)->IsBusy(); },
            [](void* ctx) { static_cast<Service*>(ctx)->OnNetworkReady(); },
            [](void* ctx, const char* encoded) {
                (void)static_cast<Service*>(ctx)->ApplyDesiredJson(encoded);
            },
            [](const void* ctx) { return static_cast<const Service*>(ctx)->ReportedJson(); },
        };
        return {service, &kOps};
    }
};

// The OTA and Appearance side of the MQTT service. The transport still selects the OTA notify
// topic, matches generation and epoch, decides the effect authority of a desired shadow and
// publishes; this only holds the domain state those paths hand off to.
class MqttOtaAppearanceHandler {
public:
    using ProgressPublisher = std::function<bool(const std::string& payload, bool wait_for_ack)>;

    // slot_mutex guards the deferred OTA slot. It is the service's own MQTT state lock, so the
    // slot keeps the lock it had inside the service and no lock is added to the order.
    MqttOtaAppearanceHandler(OtaUpdateService& ota, std::mutex& slot_mutex)
        : ota_(ota), slot_mutex_(slot_mutex) {}
    MqttOtaAppearanceHandler(const MqttOtaAppearanceHandler&) = delete;
    MqttOtaAppearanceHandler& operator=(const MqttOtaAppearanceHandler&) = delete;

    void BindProgressPublisher(ProgressPublisher publisher);
    void UnbindProgressPublisher();

    // Set before Start(); the worker reads the binding without a lock.
    void SetAppearance(MqttAppearanceBinding appearance);

    // A notification that arrives while Appearance is downloading waits in a single slot; a
    // newer one replaces it, so only the latest is acted on once Appearance is idle.
    void HandleOtaNotification(const std::string& payload);
    void RunDeferredOta();

    void OnConnected();
    void OnTelemetryPublished();
    bool TakeReportPending() { return report_pending_.exchange(false); }

    // Applies desired.appearance when it is a valid object. Returns whether desired carries an
    // appearance object at all, which asks for a shadow report even when it was rejected.
    bool ApplyDesired(const cJSON* desired);
    void AddReported(cJSON* report) const;

    // Rebuilds only the known fields in a fixed order, so unknown or oversized input never
    // reaches the Appearance service.
    static bool ProjectDesired(const cJSON* appearance, char* buffer, size_t capacity);

private:
    OtaUpdateService& ota_;
    std::mutex& slot_mutex_;
    MqttAppearanceBinding appearance_;
    std::atomic<bool> report_pending_{false};
    std::string deferred_ota_payload_;
};

}  // namespace rodakos
