#include "rodakos_adapters/wifi_config.h"

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs_flash.h>

#include <atomic>
#include <cstring>
#include <limits>
#include <type_traits>

namespace {

constexpr const char* TAG = "WiFiConfig";
constexpr const char* kJournal = "undo_v1";
constexpr size_t kSSIDBytes = 32;
constexpr size_t kMaxPasswordBytes = 63;

// The extra byte accepts a raw 64-hex PSK persisted by older QR provisioning
// so that the adapter can still roll that invalid trial back.
struct Snapshot {
    int32_t attempts = 0;
    uint8_t confirmed = 0;
    uint8_t trial = 0;
    uint8_t reserved[2]{};
    char ssid[kSSIDBytes + 1]{};
    char password[kMaxPasswordBytes + 2]{};
    char prev_ssid[kSSIDBytes + 1]{};
    char prev_password[kMaxPasswordBytes + 2]{};
};
static_assert(sizeof(Snapshot) == 204 && std::is_trivially_copyable_v<Snapshot>);

void Wipe(char* ptr, size_t size) {
    volatile char* bytes = ptr;
    while (size--) *bytes++ = 0;
}

struct ScopedSnapshot : Snapshot {
    ~ScopedSnapshot() {
        Wipe(password, sizeof(password));
        Wipe(prev_password, sizeof(prev_password));
    }
};

void ClearPassword(std::string& password) {
    Wipe(password.data(), password.size());
    password.clear();
}

// WiFiConfig instances in the UI, MQTT and event loop share a single namespace.
// Yield on contention since flash operations cannot run in a critical section.
std::atomic_flag busy = ATOMIC_FLAG_INIT;
uint32_t revision = 1;

void AdvanceRevision() {
    if (++revision == 0) ++revision;
}

bool Readable(esp_err_t err) {
    return err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND;
}

template <size_t N>
bool ReadString(nvs_handle_t handle, const char* key, char (&out)[N]) {
    size_t length = N;
    const auto result = nvs_get_str(handle, key, out, &length);
    return result == ESP_ERR_NVS_NOT_FOUND ||
           (result == ESP_OK && length > 0 && length <= N && out[length - 1] == '\0');
}

class WiFiStore {
public:
    WiFiStore() {
        while (busy.test_and_set(std::memory_order_acquire)) vTaskDelay(1);
        if (nvs_open("wifi", NVS_READWRITE_PURGE, &handle_) != ESP_OK) handle_ = 0;
    }
    WiFiStore(const WiFiStore&) = delete;
    WiFiStore& operator=(const WiFiStore&) = delete;
    ~WiFiStore() {
        if (handle_ != 0) nvs_close(handle_);
        busy.clear(std::memory_order_release);
    }

    bool Load(uint32_t expected_revision = 0) {
        if (handle_ == 0 || (expected_revision != 0 && expected_revision != revision)) return false;
        size_t length = sizeof(Snapshot);
        const auto journal = nvs_get_blob(handle_, kJournal, static_cast<Snapshot*>(&current), &length);
        if (journal != ESP_ERR_NVS_NOT_FOUND) {
            if (journal != ESP_OK || length != sizeof(Snapshot) ||
                current.ssid[kSSIDBytes] || current.prev_ssid[kSSIDBytes] ||
                current.password[kMaxPasswordBytes + 1] ||
                current.prev_password[kMaxPasswordBytes + 1]) {
                ESP_LOGE(TAG, "Unreadable WiFi recovery record");
                return false;
            }
            ESP_LOGW(TAG, "Recovering interrupted WiFi credential update");
            return Finish(current);
        }

        if (!ReadString(handle_, "ssid", current.ssid) ||
            !ReadString(handle_, "password", current.password) ||
            !ReadString(handle_, "prev_ssid", current.prev_ssid) ||
            !ReadString(handle_, "prev_pass", current.prev_password) ||
            !Readable(nvs_get_u8(handle_, "trial", &current.trial)) ||
            !Readable(nvs_get_i32(handle_, "trial_fails", &current.attempts))) {
            return false;
        }
        const auto confirmed = nvs_get_u8(handle_, "confirmed", &current.confirmed);
        if (!Readable(confirmed)) return false;
        if (confirmed == ESP_ERR_NVS_NOT_FOUND && current.ssid[0] && !current.trial) {
            current.confirmed = 1;
        }
        if (!current.ssid[0]) current.confirmed = 0;
        if (!current.ssid[0] || !current.prev_ssid[0]) current.trial = 0;
        if (!current.trial || current.attempts < 0) current.attempts = 0;
        return true;
    }

    bool Replace(const Snapshot& next) {
        // IDF persists individual keys immediately. Until the journal is erased,
        // any reader after a reset restores the complete previous snapshot.
        if (!Prepare(current)) return false;
        if (!Finish(next)) {
            // A flash error erasing a blob may occur after its index has
            // disappeared. Never start an unjournaled compensating write.
            size_t length = 0;
            if (nvs_get_blob(handle_, kJournal, nullptr, &length) == ESP_ERR_NVS_NOT_FOUND) {
                AdvanceRevision();
                return true;
            }
            if (length != sizeof(Snapshot) || !Finish(current)) {
                ESP_LOGE(TAG, "WiFi recovery pending after write failure");
            }
            return false;
        }
        AdvanceRevision();
        return true;
    }

    bool Clear() {
        // Forgetting must resume deletion after a reset, never restore secrets.
        const Snapshot empty{};
        if (!Prepare(empty)) return false;
        AdvanceRevision();
        return Finish(empty);
    }

    bool CountAttempt() {
        if (current.attempts == std::numeric_limits<int32_t>::max()) return true;
        return nvs_set_i32(handle_, "trial_fails", current.attempts + 1) == ESP_OK &&
               nvs_commit(handle_) == ESP_OK;
    }

    ScopedSnapshot current;

private:
    bool Prepare(const Snapshot& recovery) {
        return handle_ != 0 &&
               nvs_set_blob(handle_, kJournal, &recovery, sizeof(recovery)) == ESP_OK &&
               nvs_commit(handle_) == ESP_OK;
    }

    bool Finish(const Snapshot& value) {
        if (value.ssid[0] == '\0') {
            for (const char* key : {"ssid", "password", "confirmed", "trial",
                                    "prev_ssid", "prev_pass", "trial_fails"}) {
                if (!Readable(nvs_erase_key(handle_, key))) return false;
            }
            // Pre-trial firmware used ordinary non-purging handles.
            if (nvs_purge_all(handle_) != ESP_OK) return false;
        } else if (nvs_set_str(handle_, "ssid", value.ssid) != ESP_OK ||
                   nvs_set_str(handle_, "password", value.password) != ESP_OK ||
                   nvs_set_u8(handle_, "confirmed", value.confirmed) != ESP_OK ||
                   nvs_set_u8(handle_, "trial", value.trial) != ESP_OK ||
                   nvs_set_str(handle_, "prev_ssid", value.prev_ssid) != ESP_OK ||
                   nvs_set_str(handle_, "prev_pass", value.prev_password) != ESP_OK ||
                   nvs_set_i32(handle_, "trial_fails", value.attempts) != ESP_OK) {
            return false;
        }
        return nvs_commit(handle_) == ESP_OK && nvs_erase_key(handle_, kJournal) == ESP_OK &&
               nvs_commit(handle_) == ESP_OK;
    }

    nvs_handle_t handle_ = 0;
};

}  // namespace

WiFiConfig::WiFiConfig() = default;
WiFiConfig::~WiFiConfig() = default;

bool WiFiConfig::SaveCredentials(const std::string& ssid, const std::string& password) {
    if (ssid.empty()) return ClearCredentials();
    if (ssid.size() > kSSIDBytes || password.size() > kMaxPasswordBytes ||
        ssid.find('\0') != std::string::npos || password.find('\0') != std::string::npos) {
        return false;
    }
    WiFiStore store;
    if (!store.Load()) return false;
    const auto& previous = store.current;
    if (ssid == previous.ssid && password == previous.password) return true;

    ScopedSnapshot next;
    std::memcpy(next.ssid, ssid.data(), ssid.size());
    std::memcpy(next.password, password.data(), password.size());
    const char* backup_ssid = previous.trial ? previous.prev_ssid : previous.ssid;
    const char* backup_pass = previous.trial ? previous.prev_password : previous.password;
    if ((previous.confirmed || previous.trial) &&
        (ssid != backup_ssid || password != backup_pass)) {
        next.trial = 1;
        std::memcpy(next.prev_ssid, backup_ssid, sizeof(next.prev_ssid));
        std::memcpy(next.prev_password, backup_pass, sizeof(next.prev_password));
    } else {
        next.confirmed = 1;
    }
    if (!store.Replace(next)) {
        ESP_LOGE(TAG, "Failed to persist WiFi credentials");
        return false;
    }
    ESP_LOGI(TAG, "WiFi credentials saved: %s (trial=%u)", next.ssid,
             static_cast<unsigned>(next.trial));
    return true;
}

bool WiFiConfig::LoadCredentials(std::string& ssid, std::string& password) {
    WiFiStore store;
    ClearPassword(password);
    ssid.clear();
    if (!store.Load() || !store.current.ssid[0]) return false;
    ssid = store.current.ssid;
    password = store.current.password;
    return true;
}

std::string WiFiConfig::GetSavedSSID() {
    WiFiStore store;
    return store.Load() ? store.current.ssid : "";
}

bool WiFiConfig::GetTrialState(WiFiTrialState& state, const std::string* password) {
    WiFiStore store;
    state = {};
    if (!store.Load()) return false;
    const auto& current = store.current;
    state.active = current.trial && (password == nullptr || *password == current.password);
    state.has_backup = current.prev_ssid[0] != '\0';
    state.failed_attempts = state.active ? current.attempts : 0;
    state.revision = revision;
    state.active_ssid = current.ssid;
    state.backup_ssid = current.prev_ssid;
    return true;
}

bool WiFiConfig::LoadBackupCredentials(std::string& ssid, std::string& password) {
    WiFiStore store;
    ClearPassword(password);
    ssid.clear();
    if (!store.Load() || !store.current.trial) return false;
    ssid = store.current.prev_ssid;
    password = store.current.prev_password;
    return true;
}

bool WiFiConfig::RecordTrialAttempt(int32_t& out_attempts, uint32_t expected_revision) {
    WiFiStore store;
    out_attempts = 0;
    if (!store.Load(expected_revision) || !store.current.trial) return false;
    out_attempts = store.current.attempts;
    if (!store.CountAttempt()) return false;
    if (out_attempts < std::numeric_limits<int32_t>::max()) ++out_attempts;
    return true;
}

bool WiFiConfig::ConfirmTrial(const std::string& expected_ssid, uint32_t expected_revision) {
    WiFiStore store;
    if (!store.Load(expected_revision) ||
        (!expected_ssid.empty() && expected_ssid != store.current.ssid)) return false;
    if (!store.current.trial) return !store.current.prev_ssid[0];
    ScopedSnapshot next;
    std::memcpy(next.ssid, store.current.ssid, sizeof(next.ssid));
    std::memcpy(next.password, store.current.password, sizeof(next.password));
    next.confirmed = 1;
    if (!store.Replace(next)) return false;
    ESP_LOGI(TAG, "WiFi trial confirmed: %s", next.ssid);
    return true;
}

bool WiFiConfig::RollbackTrial(std::string& restored_ssid,
                               std::string& restored_password,
                               const std::string& expected_ssid,
                               uint32_t expected_revision) {
    WiFiStore store;
    restored_ssid.clear();
    ClearPassword(restored_password);
    if (!store.Load(expected_revision) || !store.current.trial ||
        (!expected_ssid.empty() && expected_ssid != store.current.ssid)) return false;

    ScopedSnapshot next;
    std::memcpy(next.ssid, store.current.prev_ssid, sizeof(next.ssid));
    std::memcpy(next.password, store.current.prev_password, sizeof(next.password));
    next.confirmed = 1;
    if (!store.Replace(next)) return false;
    restored_ssid = next.ssid;
    restored_password = next.password;
    ESP_LOGW(TAG, "WiFi trial rolled back from '%s' to '%s'", store.current.ssid, next.ssid);
    return true;
}

bool WiFiConfig::ClearCredentials() {
    WiFiStore store;
    if (!store.Clear()) {
        ESP_LOGE(TAG, "Failed to clear WiFi credentials");
        return false;
    }
    ESP_LOGI(TAG, "WiFi credentials and trial backup cleared");
    return true;
}
