#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include "phone_os/serial_console_transport.h"
#include "phone_os/server_trust.h"

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

class WiFiAdapter;

namespace rodakos {

class DeviceCloudConfigService;

#ifdef RODAKOS_RELEASE_TESTS
struct SerialReleaseDiagnosticEntry {
    void* context = nullptr;
    // Returns true if this domain handled the serial line.
    bool (*handle_line)(void* context, std::string_view line) = nullptr;
    // Optional guard returning a non-null rejection reason (e.g. "voice_cycle_busy")
    // when an active release-test cycle blocks mutating serial commands.
    const char* (*mutation_block_reason)(void* context, std::string_view line) = nullptr;
};
#endif

// Receives the operator-side WiFi/cloud provisioning frame from the USB
// Serial/JTAG driver used by the active console. Logs and input remain on one
// COM channel, while RX does not depend on the stdin descriptor state.
class SerialProvisioningService {
public:
    using CloudRefreshCallback = std::function<void()>;
    using VoiceTestCallback = std::function<bool(const std::string&)>;
    using AppLaunchCallback = std::function<bool(const std::string&)>;
#ifdef RODAKOS_RELEASE_TESTS
    static constexpr size_t kMaxReleaseDiagnostics = 8;
#endif

    SerialProvisioningService(WiFiAdapter* wifi,
                              DeviceCloudConfigService& cloud_config,
                              CloudRefreshCallback cloud_refresh = {},
                              VoiceTestCallback voice_test = {},
                              AppLaunchCallback app_launch = {});
    ~SerialProvisioningService();

    SerialProvisioningService(const SerialProvisioningService&) = delete;
    SerialProvisioningService& operator=(const SerialProvisioningService&) = delete;

    bool Start();
    void Stop();
    bool IsRunning() const { return running_.load(); }
    void SetAppLaunchCallback(AppLaunchCallback callback);
#ifdef RODAKOS_RELEASE_TESTS
    // Configure once before Start; drops the MQTT transport for a TLS reconnect test.
    void SetMqttDropCallback(std::function<bool()> callback) { mqtt_drop_callback_ = std::move(callback); }
    // Configure once before Start; drives first setup without the touch screen in hardware tests.
    void SetLanOnboardingTestCallback(std::function<bool(const std::string&)> callback) {
        lan_onboarding_test_callback_ = std::move(callback);
    }
    // Configure before Start; registered diagnostic controllers outlive this service.
    bool RegisterReleaseDiagnostic(const SerialReleaseDiagnosticEntry& entry) {
        if (entry.handle_line == nullptr && entry.mutation_block_reason == nullptr) {
            return false;
        }
        if (release_diagnostic_count_ >= kMaxReleaseDiagnostics) {
            return false;
        }
        release_diagnostics_[release_diagnostic_count_++] = entry;
        return true;
    }
#endif

    // Clear a provisioning transaction left behind by an interrupted boot.
    // Recovery is deliberately conservative: an incomplete transaction is
    // treated as unconfigured rather than allowing mixed credentials to run.
    static bool RecoverPendingTransaction(DeviceCloudConfigService& cloud_config);
    // Other WiFi + bootstrap URL writers (QR setup) share this marker, so one boot-time
    // recovery covers every interrupted provisioning path.
    static bool SetTransactionPending(bool pending);

private:
    struct Request {
        std::string ssid;
        std::string password;
        std::string bootstrap_url;
        std::string binding_nonce;
        ServerTrust server_trust;
    };

    static void TaskEntry(void* arg);
    void Run();
    bool HandleLine(const std::string& line);
    bool ParseRequest(const std::string& json, Request& request, std::string& error) const;
    bool ApplyRequest(const Request& request, std::string& binding_proof, std::string& error);
    bool PrepareConsoleInput();
    void RestoreConsoleInput();
    void SendReady();
    void SendResult(bool ok, const char* error = nullptr, const char* device_key = nullptr,
                    const char* binding_proof = nullptr);

    WiFiAdapter* wifi_ = nullptr;
    DeviceCloudConfigService& cloud_config_;
    CloudRefreshCallback cloud_refresh_callback_;
    VoiceTestCallback voice_test_callback_;
    AppLaunchCallback app_launch_callback_;
#ifdef RODAKOS_RELEASE_TESTS
    std::array<SerialReleaseDiagnosticEntry, kMaxReleaseDiagnostics> release_diagnostics_{};
    size_t release_diagnostic_count_ = 0;
    std::function<bool()> mqtt_drop_callback_;
    std::function<bool(const std::string&)> lan_onboarding_test_callback_;
#endif
    mutable std::mutex lifecycle_mutex_;
    std::atomic<bool> running_{false};
    std::atomic<bool> cloud_refresh_pending_{false};
    SerialConsoleTransport console_transport_;
    TaskHandle_t task_ = nullptr;
    StaticSemaphore_t stopped_semaphore_storage_ = {};
    SemaphoreHandle_t stopped_semaphore_ = nullptr;
};

}  // namespace rodakos
