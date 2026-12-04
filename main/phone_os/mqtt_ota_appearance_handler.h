#pragma once

#include <atomic>
#include <cstddef>
#include <functional>
#include <mutex>
#include <string>

struct cJSON;

namespace rodakos {

class AppearanceService;
class OtaUpdateService;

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

    // Set before Start(); the worker reads the pointer without a lock.
    void SetAppearance(AppearanceService* appearance);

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
    AppearanceService* appearance_ = nullptr;
    std::atomic<bool> report_pending_{false};
    std::string deferred_ota_payload_;
};

}  // namespace rodakos
