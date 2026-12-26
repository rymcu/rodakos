#include "test_framework.h"

#include "rodakos_adapters/wifi_connection_policy.h"

#include <string>

RODAK_TEST("WiFi event SSID must exactly match the current target") {
    const std::string target = "new-network";
    const std::string matching = "new-network";
    const std::string stale = "old-network";

    RODAK_CHECK(WiFiEventMatchesTargetSSID(
        target, reinterpret_cast<const uint8_t*>(matching.data()), matching.size()));
    RODAK_CHECK_FALSE(WiFiEventMatchesTargetSSID(
        target, reinterpret_cast<const uint8_t*>(stale.data()), stale.size()));
}

RODAK_TEST("WiFi event SSID comparison preserves embedded and full length bytes") {
    const std::string target(32, 'x');
    std::string shorter(31, 'x');

    RODAK_CHECK(WiFiEventMatchesTargetSSID(
        target, reinterpret_cast<const uint8_t*>(target.data()), target.size()));
    RODAK_CHECK_FALSE(WiFiEventMatchesTargetSSID(
        target, reinterpret_cast<const uint8_t*>(shorter.data()), shorter.size()));
    RODAK_CHECK_FALSE(WiFiEventMatchesTargetSSID(target, nullptr, target.size()));
}

RODAK_TEST("WiFi event SSID comparison treats high bytes as raw octets") {
    const std::string target({static_cast<char>(0x80), static_cast<char>(0xff), 'x'});
    const uint8_t event[] = {0x80, 0xff, 'x'};
    const uint8_t wrong[] = {0x80, 0xfe, 'x'};

    RODAK_CHECK(WiFiEventMatchesTargetSSID(target, event, sizeof(event)));
    RODAK_CHECK_FALSE(WiFiEventMatchesTargetSSID(target, wrong, sizeof(wrong)));
}

RODAK_TEST("WiFi GOT IP requires target STA connected in the active generation") {
    RODAK_CHECK(ShouldAcceptWiFiGotIP(7, 7, true));
    RODAK_CHECK_FALSE(ShouldAcceptWiFiGotIP(7, 6, true));
    RODAK_CHECK_FALSE(ShouldAcceptWiFiGotIP(7, 7, false));
    RODAK_CHECK_FALSE(ShouldAcceptWiFiGotIP(0, 0, true));
}

RODAK_TEST("WiFi retry policy stops at the retry budget and requires an active callback") {
    RODAK_CHECK(ShouldRetryWiFiConnection(0, 3, true, true));
    RODAK_CHECK(ShouldRetryWiFiConnection(2, 3, true, true));
    RODAK_CHECK_FALSE(ShouldRetryWiFiConnection(3, 3, true, true));
    RODAK_CHECK_FALSE(ShouldRetryWiFiConnection(0, 3, false, true));
    RODAK_CHECK_FALSE(ShouldRetryWiFiConnection(0, 3, true, false));
    RODAK_CHECK_FALSE(ShouldRetryWiFiConnection(-1, 3, true, true));
}

RODAK_TEST("WiFi disconnect reasons map wrong passwords to an auth rejection") {
    for (const uint8_t reason : {2, 14, 15, 202, 204}) {
        RODAK_CHECK(ClassifyWiFiDisconnectReason(reason) == WiFiFailureKind::kAuthRejected);
    }
    for (const uint8_t reason : {201, 210, 211}) {
        RODAK_CHECK(ClassifyWiFiDisconnectReason(reason) == WiFiFailureKind::kNetworkNotFound);
    }
    for (const uint8_t reason : {0, 1, 8, 200, 203, 205}) {
        RODAK_CHECK(ClassifyWiFiDisconnectReason(reason) == WiFiFailureKind::kOther);
    }
}

RODAK_TEST("WiFi trial evaluation requires an active trial with a backup slot") {
    WiFiTrialEvaluationInput input;
    input.auth_rejected = true;
    input.elapsed_ms = kWiFiTrialTimeoutMs;
    input.failed_attempts = kWiFiTrialMaxAttempts;
    RODAK_CHECK(EvaluateWiFiTrial(input) == WiFiTrialDecision::kNone);

    input.trial_active = true;
    input.has_backup = false;
    RODAK_CHECK(EvaluateWiFiTrial(input) == WiFiTrialDecision::kNone);
}

RODAK_TEST("WiFi trial promotes unbound devices on IP and bound devices only on cloud confirmation") {
    WiFiTrialEvaluationInput unbound;
    unbound.trial_active = true;
    unbound.has_backup = true;
    unbound.requires_cloud_confirmation = false;
    unbound.has_ip = false;
    RODAK_CHECK(EvaluateWiFiTrial(unbound) == WiFiTrialDecision::kNone);
    unbound.has_ip = true;
    RODAK_CHECK(EvaluateWiFiTrial(unbound) == WiFiTrialDecision::kPromote);

    WiFiTrialEvaluationInput bound;
    bound.trial_active = true;
    bound.has_backup = true;
    bound.requires_cloud_confirmation = true;
    bound.has_ip = true;
    bound.cloud_confirmed = false;
    bound.elapsed_ms = static_cast<int64_t>(kWiFiTrialTimeoutMs) - 1;
    RODAK_CHECK(EvaluateWiFiTrial(bound) == WiFiTrialDecision::kNone);

    bound.cloud_confirmed = true;
    RODAK_CHECK(EvaluateWiFiTrial(bound) == WiFiTrialDecision::kPromote);
}

RODAK_TEST("WiFi trial rolls back on auth failure, retry exhaustion, timeout, or reboot budget") {
    WiFiTrialEvaluationInput base;
    base.trial_active = true;
    base.has_backup = true;
    base.requires_cloud_confirmation = true;

    WiFiTrialEvaluationInput auth_fail = base;
    auth_fail.auth_rejected = true;
    RODAK_CHECK(EvaluateWiFiTrial(auth_fail) == WiFiTrialDecision::kRollback);

    WiFiTrialEvaluationInput exhausted = base;
    exhausted.connect_exhausted = true;
    RODAK_CHECK(EvaluateWiFiTrial(exhausted) == WiFiTrialDecision::kRollback);

    WiFiTrialEvaluationInput timed_out = base;
    timed_out.has_ip = true;
    timed_out.elapsed_ms = kWiFiTrialTimeoutMs;
    RODAK_CHECK(EvaluateWiFiTrial(timed_out) == WiFiTrialDecision::kRollback);

    WiFiTrialEvaluationInput attempts_under = base;
    attempts_under.failed_attempts = kWiFiTrialMaxAttempts - 1;
    RODAK_CHECK(EvaluateWiFiTrial(attempts_under) == WiFiTrialDecision::kNone);

    WiFiTrialEvaluationInput attempts_over = base;
    attempts_over.failed_attempts = kWiFiTrialMaxAttempts;
    RODAK_CHECK(EvaluateWiFiTrial(attempts_over) == WiFiTrialDecision::kRollback);
}
