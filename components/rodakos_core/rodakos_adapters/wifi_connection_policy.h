#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

// Compare SSIDs as raw octets; WiFi SSIDs are not signed text.
bool WiFiEventMatchesTargetSSID(const std::string& target_ssid,
                                const uint8_t* event_ssid,
                                size_t event_ssid_length);

// GOT_IP is associated only after STA_CONNECTED recorded the same generation.
bool ShouldAcceptWiFiGotIP(uint32_t active_generation,
                           uint32_t sta_connected_generation,
                           bool connection_active);

bool ShouldRetryWiFiConnection(int retry_count,
                               int max_retries,
                               bool connection_active,
                               bool has_callback);

enum class WiFiFailureKind {
    kOther,
    // The access point rejected the credentials (wrong or changed password).
    kAuthRejected,
    kNetworkNotFound,
};

// Maps an ESP-IDF wifi_err_reason_t value to what the user can act on.
WiFiFailureKind ClassifyWiFiDisconnectReason(uint8_t reason);

// Only a configuration that has acquired an IP uses persistent recovery.
uint32_t WiFiRecoveryBackoffMs(uint32_t retry_count);

inline constexpr uint32_t kWiFiTrialTimeoutMs = 120000;
inline constexpr int32_t kWiFiTrialMaxAttempts = 5;

enum class WiFiTrialDecision {
    kNone,
    // Trial credentials passed verification and should replace the backup slot.
    kPromote,
    // Trial failed or exhausted its budget and should roll back to the backup slot.
    kRollback,
};

struct WiFiTrialEvaluationInput {
    bool trial_active = false;
    bool has_backup = false;
    // Unbound devices promote on IP acquisition; bound devices wait for trusted cloud reachability.
    bool requires_cloud_confirmation = false;
    bool has_ip = false;
    bool cloud_confirmed = false;
    bool auth_rejected = false;
    bool connect_exhausted = false;
    int32_t failed_attempts = 0;
    int64_t elapsed_ms = 0;
};

WiFiTrialDecision EvaluateWiFiTrial(const WiFiTrialEvaluationInput& input);
