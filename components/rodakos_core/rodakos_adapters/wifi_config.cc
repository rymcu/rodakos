#include "rodakos_adapters/wifi_config.h"
#include "settings.h"
#include <esp_log.h>

#include <algorithm>
#include <limits>

namespace {

constexpr const char* TAG = "WiFiConfig";

struct WiFiNvsSnapshot {
    std::string ssid;
    std::string password;
    bool confirmed = false;
    bool trial = false;
    std::string prev_ssid;
    std::string prev_password;
    int32_t trial_fails = 0;
};

void WipeSecret(std::string& value) {
    if (!value.empty()) {
        std::fill(value.begin(), value.end(), '\0');
        value.clear();
    }
}

void WipeSnapshotSecrets(WiFiNvsSnapshot& snapshot) {
    WipeSecret(snapshot.password);
    WipeSecret(snapshot.prev_password);
}

WiFiNvsSnapshot LoadSnapshot(const char* ns,
                             const char* ssid_key,
                             const char* pass_key,
                             const char* confirmed_key,
                             const char* trial_key,
                             const char* prev_ssid_key,
                             const char* prev_pass_key,
                             const char* fails_key) {
    WiFiNvsSnapshot snap;
    Settings wifi_settings(ns, false);
    snap.ssid = wifi_settings.GetString(ssid_key, "");
    snap.password = wifi_settings.GetString(pass_key, "");
    snap.prev_ssid = wifi_settings.GetString(prev_ssid_key, "");
    snap.prev_password = wifi_settings.GetString(prev_pass_key, "");
    snap.trial = wifi_settings.GetBool(trial_key, false);
    snap.trial_fails = wifi_settings.GetInt(fails_key, 0);
    if (snap.trial_fails < 0) {
        snap.trial_fails = 0;
    }

    bool confirmed_flag = false;
    const SettingsBoolReadStatus confirmed_status =
        wifi_settings.ReadBool(confirmed_key, confirmed_flag);
    if (confirmed_status == SettingsBoolReadStatus::kOk) {
        snap.confirmed = confirmed_flag;
    } else if (confirmed_status == SettingsBoolReadStatus::kNotFound &&
               !snap.ssid.empty() && !snap.trial) {
        // Legacy single-slot NVS upgrade: treat previously saved credentials as confirmed
        // so the first reprovisioning preserves them in the rollback backup slot.
        snap.confirmed = true;
    }

    if (snap.ssid.empty()) {
        snap.confirmed = false;
    }
    if (!snap.trial || snap.prev_ssid.empty()) {
        snap.trial = false;
        snap.trial_fails = 0;
    }
    return snap;
}

bool WriteSnapshotRaw(const char* ns,
                      const char* ssid_key,
                      const char* pass_key,
                      const char* confirmed_key,
                      const char* trial_key,
                      const char* prev_ssid_key,
                      const char* prev_pass_key,
                      const char* fails_key,
                      const WiFiNvsSnapshot& next) {
    Settings wifi_settings(ns, true);
    const bool written = wifi_settings.SetString(ssid_key, next.ssid) &&
                         wifi_settings.SetString(pass_key, next.password) &&
                         wifi_settings.SetBool(confirmed_key, next.confirmed) &&
                         wifi_settings.SetBool(trial_key, next.trial) &&
                         wifi_settings.SetString(prev_ssid_key, next.prev_ssid) &&
                         wifi_settings.SetString(prev_pass_key, next.prev_password) &&
                         wifi_settings.SetInt(fails_key, next.trial_fails);
    return written && wifi_settings.Commit();
}

bool WriteSnapshotWithRollback(const char* ns,
                               const char* ssid_key,
                               const char* pass_key,
                               const char* confirmed_key,
                               const char* trial_key,
                               const char* prev_ssid_key,
                               const char* prev_pass_key,
                               const char* fails_key,
                               const WiFiNvsSnapshot& next,
                               const WiFiNvsSnapshot& previous) {
    if (WriteSnapshotRaw(ns, ssid_key, pass_key, confirmed_key, trial_key,
                         prev_ssid_key, prev_pass_key, fails_key, next)) {
        return true;
    }
    // ESP-IDF 6's NVS simple handle applies set operations immediately;
    // restore the full previous snapshot when a later field or commit fails.
    const bool restored = WriteSnapshotRaw(ns, ssid_key, pass_key, confirmed_key, trial_key,
                                           prev_ssid_key, prev_pass_key, fails_key, previous);
    if (!restored) {
        ESP_LOGE(TAG, "Failed to restore WiFi credentials after write failure");
    }
    return false;
}

}  // namespace

WiFiConfig::WiFiConfig() = default;

WiFiConfig::~WiFiConfig() = default;

bool WiFiConfig::SaveCredentials(const std::string& ssid, const std::string& password) {
    WiFiNvsSnapshot previous = LoadSnapshot(
        kNamespace, kSSIDKey, kPasswordKey, kConfirmedKey,
        kTrialKey, kPrevSSIDKey, kPrevPasswordKey, kTrialFailsKey);
    WiFiNvsSnapshot next;

    if (ssid.empty()) {
        next = {};
    } else if (!previous.ssid.empty() && previous.ssid == ssid && previous.password == password) {
        if (previous.trial && !previous.prev_ssid.empty()) {
            next = previous;
        } else {
            next.ssid = ssid;
            next.password = password;
            next.confirmed = true;
            next.trial = false;
            next.trial_fails = 0;
        }
    } else if (previous.trial && !previous.prev_ssid.empty()) {
        // Never overwrite the confirmed backup slot with an unconfirmed trial network.
        if (ssid == previous.prev_ssid && password == previous.prev_password) {
            next.ssid = previous.prev_ssid;
            next.password = previous.prev_password;
            next.confirmed = true;
            next.trial = false;
            next.trial_fails = 0;
        } else {
            next.ssid = ssid;
            next.password = password;
            next.confirmed = false;
            next.trial = true;
            next.prev_ssid = previous.prev_ssid;
            next.prev_password = previous.prev_password;
            next.trial_fails = 0;
        }
    } else if (previous.confirmed && !previous.ssid.empty()) {
        next.ssid = ssid;
        next.password = password;
        next.confirmed = false;
        next.trial = true;
        next.prev_ssid = previous.ssid;
        next.prev_password = previous.password;
        next.trial_fails = 0;
    } else {
        // First provisioning without a confirmed prior network saves directly as confirmed.
        next.ssid = ssid;
        next.password = password;
        next.confirmed = true;
        next.trial = false;
        next.trial_fails = 0;
    }

    const bool ok = WriteSnapshotWithRollback(
        kNamespace, kSSIDKey, kPasswordKey, kConfirmedKey,
        kTrialKey, kPrevSSIDKey, kPrevPasswordKey, kTrialFailsKey, next, previous);
    const bool started_trial = next.trial;
    const std::string backup_ssid = next.prev_ssid;
    WipeSnapshotSecrets(previous);
    WipeSnapshotSecrets(next);

    if (!ok) {
        ESP_LOGE(TAG, "Failed to persist WiFi credentials");
        return false;
    }
    if (started_trial) {
        ESP_LOGI(TAG, "WiFi trial started for '%s' (backup='%s')",
                 ssid.c_str(), backup_ssid.c_str());
    } else {
        ESP_LOGI(TAG, "WiFi credentials saved: %s", ssid.c_str());
    }
    return true;
}

bool WiFiConfig::LoadCredentials(std::string& ssid, std::string& password) {
    Settings wifi_settings(kNamespace, false);

    ssid = wifi_settings.GetString(kSSIDKey, "");
    password = wifi_settings.GetString(kPasswordKey, "");

    if (ssid.empty()) {
        WipeSecret(password);
        ESP_LOGI(TAG, "No saved WiFi credentials");
        return false;
    }

    ESP_LOGI(TAG, "Loaded WiFi credentials: %s", ssid.c_str());
    return true;
}

std::string WiFiConfig::GetSavedSSID() {
    Settings wifi_settings(kNamespace, false);
    return wifi_settings.GetString(kSSIDKey, "");
}

bool WiFiConfig::GetTrialState(WiFiTrialState& state) {
    WiFiNvsSnapshot snap = LoadSnapshot(
        kNamespace, kSSIDKey, kPasswordKey, kConfirmedKey,
        kTrialKey, kPrevSSIDKey, kPrevPasswordKey, kTrialFailsKey);
    state.active = snap.trial && !snap.ssid.empty() && !snap.prev_ssid.empty();
    state.has_backup = !snap.prev_ssid.empty();
    state.failed_attempts = state.active ? snap.trial_fails : 0;
    state.active_ssid = snap.ssid;
    state.backup_ssid = state.has_backup ? snap.prev_ssid : std::string();
    WipeSnapshotSecrets(snap);
    return true;
}

bool WiFiConfig::LoadBackupCredentials(std::string& ssid, std::string& password) {
    WiFiNvsSnapshot snap = LoadSnapshot(
        kNamespace, kSSIDKey, kPasswordKey, kConfirmedKey,
        kTrialKey, kPrevSSIDKey, kPrevPasswordKey, kTrialFailsKey);
    const bool valid = snap.trial && !snap.prev_ssid.empty();
    if (valid) {
        ssid = snap.prev_ssid;
        password = snap.prev_password;
    } else {
        ssid.clear();
        WipeSecret(password);
    }
    WipeSnapshotSecrets(snap);
    return valid;
}

bool WiFiConfig::RecordTrialAttempt(int32_t& out_attempts) {
    WiFiNvsSnapshot previous = LoadSnapshot(
        kNamespace, kSSIDKey, kPasswordKey, kConfirmedKey,
        kTrialKey, kPrevSSIDKey, kPrevPasswordKey, kTrialFailsKey);
    if (!previous.trial || previous.prev_ssid.empty()) {
        out_attempts = 0;
        WipeSnapshotSecrets(previous);
        return false;
    }
    WiFiNvsSnapshot next = previous;
    if (next.trial_fails < std::numeric_limits<int32_t>::max()) {
        ++next.trial_fails;
    }
    const bool ok = WriteSnapshotWithRollback(
        kNamespace, kSSIDKey, kPasswordKey, kConfirmedKey,
        kTrialKey, kPrevSSIDKey, kPrevPasswordKey, kTrialFailsKey, next, previous);
    out_attempts = ok ? next.trial_fails : previous.trial_fails;
    WipeSnapshotSecrets(previous);
    WipeSnapshotSecrets(next);
    if (!ok) {
        ESP_LOGE(TAG, "Failed to persist WiFi trial attempt count");
        return false;
    }
    return true;
}

bool WiFiConfig::ConfirmTrial(const std::string& expected_ssid) {
    WiFiNvsSnapshot previous = LoadSnapshot(
        kNamespace, kSSIDKey, kPasswordKey, kConfirmedKey,
        kTrialKey, kPrevSSIDKey, kPrevPasswordKey, kTrialFailsKey);
    if (!expected_ssid.empty() && previous.ssid != expected_ssid) {
        WipeSnapshotSecrets(previous);
        return false;
    }
    if (!previous.trial && previous.prev_ssid.empty() && previous.trial_fails == 0) {
        WipeSnapshotSecrets(previous);
        return true;
    }
    WiFiNvsSnapshot next;
    next.ssid = previous.ssid;
    next.password = previous.password;
    next.confirmed = !previous.ssid.empty();
    next.trial = false;
    next.trial_fails = 0;

    const std::string confirmed_ssid = next.ssid;
    const bool ok = WriteSnapshotWithRollback(
        kNamespace, kSSIDKey, kPasswordKey, kConfirmedKey,
        kTrialKey, kPrevSSIDKey, kPrevPasswordKey, kTrialFailsKey, next, previous);
    WipeSnapshotSecrets(previous);
    WipeSnapshotSecrets(next);
    if (!ok) {
        ESP_LOGE(TAG, "Failed to confirm WiFi trial credentials");
        return false;
    }
    ESP_LOGI(TAG, "WiFi trial confirmed: %s", confirmed_ssid.c_str());
    return true;
}

bool WiFiConfig::RollbackTrial(std::string& restored_ssid,
                               std::string& restored_password,
                               const std::string& expected_ssid) {
    restored_ssid.clear();
    WipeSecret(restored_password);

    WiFiNvsSnapshot previous = LoadSnapshot(
        kNamespace, kSSIDKey, kPasswordKey, kConfirmedKey,
        kTrialKey, kPrevSSIDKey, kPrevPasswordKey, kTrialFailsKey);
    if (!previous.trial || previous.prev_ssid.empty() ||
        (!expected_ssid.empty() && previous.ssid != expected_ssid)) {
        WipeSnapshotSecrets(previous);
        return false;
    }

    WiFiNvsSnapshot next;
    next.ssid = previous.prev_ssid;
    next.password = previous.prev_password;
    next.confirmed = true;
    next.trial = false;
    next.trial_fails = 0;

    const std::string failed_ssid = previous.ssid;
    const bool ok = WriteSnapshotWithRollback(
        kNamespace, kSSIDKey, kPasswordKey, kConfirmedKey,
        kTrialKey, kPrevSSIDKey, kPrevPasswordKey, kTrialFailsKey, next, previous);
    if (ok) {
        restored_ssid = next.ssid;
        restored_password = next.password;
    }
    WipeSnapshotSecrets(previous);
    WipeSnapshotSecrets(next);
    if (!ok) {
        ESP_LOGE(TAG, "Failed to roll back WiFi trial credentials");
        return false;
    }
    ESP_LOGW(TAG, "WiFi trial rolled back from '%s' to '%s'",
             failed_ssid.c_str(), restored_ssid.c_str());
    return true;
}

bool WiFiConfig::ClearCredentials() {
    WiFiNvsSnapshot empty;
    const bool ok = WriteSnapshotRaw(
        kNamespace, kSSIDKey, kPasswordKey, kConfirmedKey,
        kTrialKey, kPrevSSIDKey, kPrevPasswordKey, kTrialFailsKey, empty);
    if (!ok) {
        ESP_LOGE(TAG, "Failed to clear WiFi credentials");
        return false;
    }
    ESP_LOGI(TAG, "WiFi credentials and trial backup cleared");
    return true;
}
