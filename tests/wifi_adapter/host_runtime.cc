#include "host_runtime.h"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

struct HostTimer { void* id; TimerCallbackFunction_t callback; bool active = false; bool deleting = false; };
esp_event_base_t WIFI_EVENT = "wifi";
esp_event_base_t IP_EVENT = "ip";
namespace {
struct Registration { esp_event_base_t base; esp_event_handler_t callback; void* arg; };
struct Event { esp_event_base_t base; int32_t id; std::vector<uint8_t> payload; };
std::mutex mutex, event_mutex;
std::condition_variable timer_idle;
std::vector<std::unique_ptr<Registration>> handlers;
std::vector<std::unique_ptr<HostTimer>> timers;
std::deque<Event> events;
esp_netif_t netif;
std::atomic<int64_t> now{0};
std::atomic<int> connect_calls{0}, disconnect_calls{0}, driver_calls{0}, overlaps{0};
std::atomic<int> ip_info_calls{0};
int timers_in_flight = 0;
bool timer_deletion = false, associated = false, event_post_failure = false;
std::string configured_ssid, configured_password, associated_ssid;
std::string netif_hostname, mdns_hostname, mdns_instance_name;
struct NvsEntry {
    enum class Kind { kString, kI32, kU8, kBlob } kind = Kind::kString;
    std::string str_val;
    int32_t i32_val = 0;
    uint8_t u8_val = 0;
};
struct NvsHandleState {
    std::string ns;
    bool read_write = false;
};
std::map<std::string, std::map<std::string, NvsEntry>> nvs_store;
std::map<nvs_handle_t, NvsHandleState> nvs_handles;
nvs_handle_t next_nvs_handle = 1;
std::string fail_next_nvs_write_key;
bool fail_next_nvs_commit = false;
int writes_until_power_loss = 0;
std::function<void()> before_wifi_write;
std::function<void()> before_task_delay;
void AfterNvsWrite() {
    if (writes_until_power_loss > 0 && --writes_until_power_loss == 0) {
        throw wifi_host::SimulatedPowerLoss{};
    }
}
bool FailWrite(const char* key) {
    if (fail_next_nvs_write_key.empty() || fail_next_nvs_write_key != key) return false;
    fail_next_nvs_write_key.clear();
    return true;
}
esp_err_t mdns_init_result = ESP_OK;
esp_err_t connect_result = ESP_OK, disconnect_result = ESP_ERR_WIFI_NOT_CONNECT;
esp_err_t ap_info_result = ESP_OK;
esp_err_t ip_info_result = ESP_OK;
uint32_t live_ip = 0;
std::function<void()> before_connect, before_timer;
thread_local bool event_context = false;
struct DriverCall {
    DriverCall() { if (driver_calls.fetch_add(1) != 0) ++overlaps; }
    ~DriverCall() { --driver_calls; }
};
void Enqueue(esp_event_base_t base, int id, const void* payload, size_t size) {
    std::lock_guard<std::mutex> lock(mutex);
    Event event{base, id, {}};
    if (size) event.payload.assign(static_cast<const uint8_t*>(payload), static_cast<const uint8_t*>(payload) + size);
    events.push_back(std::move(event));
}
}
namespace wifi_host {
void Reset() {
    std::lock_guard<std::mutex> lock(mutex);
    netif_hostname.clear(); mdns_hostname.clear(); mdns_instance_name.clear();
    mdns_init_result = ESP_OK;
    handlers.clear(); timers.clear(); events.clear();
    now = 0; connect_calls = 0; disconnect_calls = 0; overlaps = 0; driver_calls = 0;
    timer_deletion = associated = event_post_failure = false;
    configured_ssid.clear(); configured_password.clear(); associated_ssid.clear();
    nvs_store.clear(); nvs_handles.clear(); next_nvs_handle = 1;
    fail_next_nvs_write_key.clear(); fail_next_nvs_commit = false;
    writes_until_power_loss = 0;
    before_wifi_write = nullptr;
    before_task_delay = nullptr;
    connect_result = ESP_OK; disconnect_result = ESP_ERR_WIFI_NOT_CONNECT;
    ap_info_result = ESP_OK; ip_info_result = ESP_OK; live_ip = 0; ip_info_calls = 0;
    before_connect = {}; before_timer = {}; timers_in_flight = 0;
}
void Drain() {
    std::lock_guard<std::mutex> dispatch(event_mutex);
    for (;;) {
        Event event;
        std::vector<Registration> callbacks;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (events.empty()) break;
            event = std::move(events.front()); events.pop_front();
            for (auto& handler : handlers) if (handler->base == event.base) callbacks.push_back(*handler);
        }
        event_context = true;
        for (const auto& handler : callbacks)
            handler.callback(handler.arg, event.base, event.id, event.payload.empty() ? nullptr : event.payload.data());
        event_context = false;
    }
}
void Advance(uint32_t milliseconds, bool drain) {
    now += static_cast<int64_t>(milliseconds) * 1000;
    std::vector<HostTimer*> selected;
    std::function<void()> hook;
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (auto& timer : timers) if (timer->active && !timer->deleting) selected.push_back(timer.get());
        timers_in_flight += static_cast<int>(selected.size());
        hook = before_timer;
    }
    for (auto* timer : selected) {
        if (hook) hook();
        timer->callback(timer);
        std::lock_guard<std::mutex> lock(mutex);
        --timers_in_flight;
        timer_idle.notify_all();
    }
    if (drain) Drain();
}
void SetConnectedDriver(const std::string& ssid) {
    std::lock_guard<std::mutex> lock(mutex); associated = true; associated_ssid = ssid;
}
void Connected(const std::string& ssid) {
    SetConnectedDriver(ssid);
    StaleConnected(ssid);
}
void StaleConnected(const std::string& ssid) {
    wifi_event_sta_connected_t event{};
    event.ssid_len = static_cast<uint8_t>(ssid.size());
    std::memcpy(event.ssid, ssid.data(), std::min(ssid.size(), sizeof(event.ssid)));
    Enqueue(WIFI_EVENT, WIFI_EVENT_STA_CONNECTED, &event, sizeof(event)); Drain();
}
void GotIP(uint32_t ip) {
    { std::lock_guard<std::mutex> lock(mutex); live_ip = ip; }
    StaleGotIP(ip);
}
void StaleGotIP(uint32_t ip) {
    ip_event_got_ip_t event{}; event.esp_netif = &netif; event.ip_info.ip.addr = ip;
    Enqueue(IP_EVENT, IP_EVENT_STA_GOT_IP, &event, sizeof(event)); Drain();
}
void LostIP() {
    { std::lock_guard<std::mutex> lock(mutex); live_ip = 0; }
    StaleLostIP();
}
void StaleLostIP() {
    ip_event_got_ip_t event{}; event.esp_netif = &netif;
    Enqueue(IP_EVENT, IP_EVENT_STA_LOST_IP, &event, sizeof(event)); Drain();
}
void ForeignLostIP() {
    static esp_netif_t foreign_netif;
    ip_event_got_ip_t event{}; event.esp_netif = &foreign_netif;
    Enqueue(IP_EVENT, IP_EVENT_STA_LOST_IP, &event, sizeof(event)); Drain();
}
void MissingLostIP() {
    Enqueue(IP_EVENT, IP_EVENT_STA_LOST_IP, nullptr, 0);
    ip_event_got_ip_t event{};
    Enqueue(IP_EVENT, IP_EVENT_STA_LOST_IP, &event, sizeof(event)); Drain();
}
void Disconnected(const std::string& ssid, bool still_associated, uint8_t reason) {
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!still_associated) associated = false;
    }
    wifi_event_sta_disconnected_t event{};
    event.reason = reason;
    event.ssid_len = static_cast<uint8_t>(ssid.size());
    std::memcpy(event.ssid, ssid.data(), std::min(ssid.size(), sizeof(event.ssid)));
    Enqueue(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, &event, sizeof(event)); Drain();
}
void SetConnectResult(esp_err_t error) { std::lock_guard<std::mutex> lock(mutex); connect_result = error; }
void SetDisconnectResult(esp_err_t error) { std::lock_guard<std::mutex> lock(mutex); disconnect_result = error; }
void SetAPInfoResult(esp_err_t error) { std::lock_guard<std::mutex> lock(mutex); ap_info_result = error; }
void SetIPInfoResult(esp_err_t error) { std::lock_guard<std::mutex> lock(mutex); ip_info_result = error; }
void SetEventPostFailure(bool value) { std::lock_guard<std::mutex> lock(mutex); event_post_failure = value; }
void BeforeConnect(std::function<void()> hook) { std::lock_guard<std::mutex> lock(mutex); before_connect = std::move(hook); }
void BeforeTimer(std::function<void()> hook) { std::lock_guard<std::mutex> lock(mutex); before_timer = std::move(hook); }
int ConnectCalls() { return connect_calls; }
int DisconnectCalls() { return disconnect_calls; }
int DriverOverlaps() { return overlaps; }
int IPInfoCalls() { return ip_info_calls; }
int LiveTimers() { std::lock_guard<std::mutex> lock(mutex); return static_cast<int>(timers.size()); }
bool TimerDeletionRequested() { std::lock_guard<std::mutex> lock(mutex); return timer_deletion; }
std::string ConfiguredSSID() { std::lock_guard<std::mutex> lock(mutex); return configured_ssid; }
std::string ConfiguredPassword() { std::lock_guard<std::mutex> lock(mutex); return configured_password; }
std::string NetifHostname() { std::lock_guard<std::mutex> lock(mutex); return netif_hostname; }
std::string MdnsHostname() { std::lock_guard<std::mutex> lock(mutex); return mdns_hostname; }
std::string MdnsInstanceName() { std::lock_guard<std::mutex> lock(mutex); return mdns_instance_name; }
void SetMdnsInitResult(esp_err_t error) { std::lock_guard<std::mutex> lock(mutex); mdns_init_result = error; }
void SeedLegacyNvsWifi(const std::string& ssid, const std::string& password) {
    std::lock_guard<std::mutex> lock(mutex);
    auto& ns = nvs_store["wifi"];
    ns.clear();
    ns["ssid"] = NvsEntry{NvsEntry::Kind::kString, ssid, 0, 0};
    ns["password"] = NvsEntry{NvsEntry::Kind::kString, password, 0, 0};
}
void InterruptNextWifiSnapshot(int after_writes) {
    std::lock_guard<std::mutex> lock(mutex);
    writes_until_power_loss = after_writes;
}

void BeforeNextWifiJournalWrite(std::function<void()> hook) {
    std::lock_guard<std::mutex> lock(mutex);
    before_wifi_write = std::move(hook);
}

void BeforeNextTaskDelay(std::function<void()> hook) {
    std::lock_guard<std::mutex> lock(mutex);
    before_task_delay = std::move(hook);
}

void FailNextNvsWriteKey(const std::string& key) {
    std::lock_guard<std::mutex> lock(mutex);
    fail_next_nvs_write_key = key;
}
void FailNextNvsCommit(bool fail) {
    std::lock_guard<std::mutex> lock(mutex);
    fail_next_nvs_commit = fail;
}
std::string NvsGetString(const std::string& ns_name, const std::string& key) {
    std::lock_guard<std::mutex> lock(mutex);
    auto ns_it = nvs_store.find(ns_name);
    if (ns_it == nvs_store.end()) return {};
    auto key_it = ns_it->second.find(key);
    if (key_it == ns_it->second.end() || key_it->second.kind != NvsEntry::Kind::kString) return {};
    return key_it->second.str_val;
}
bool NvsGetBool(const std::string& ns_name, const std::string& key, bool default_value) {
    std::lock_guard<std::mutex> lock(mutex);
    auto ns_it = nvs_store.find(ns_name);
    if (ns_it == nvs_store.end()) return default_value;
    auto key_it = ns_it->second.find(key);
    if (key_it == ns_it->second.end() || key_it->second.kind != NvsEntry::Kind::kU8) return default_value;
    return key_it->second.u8_val != 0;
}
int32_t NvsGetInt(const std::string& ns_name, const std::string& key, int32_t default_value) {
    std::lock_guard<std::mutex> lock(mutex);
    auto ns_it = nvs_store.find(ns_name);
    if (ns_it == nvs_store.end()) return default_value;
    auto key_it = ns_it->second.find(key);
    if (key_it == ns_it->second.end() || key_it->second.kind != NvsEntry::Kind::kI32) return default_value;
    return key_it->second.i32_val;
}
bool NvsHasKey(const std::string& ns_name, const std::string& key) {
    std::lock_guard<std::mutex> lock(mutex);
    auto ns_it = nvs_store.find(ns_name);
    return ns_it != nvs_store.end() && ns_it->second.find(key) != ns_it->second.end();
}
}
const char* esp_err_to_name(esp_err_t) { return "fake-error"; }
esp_err_t nvs_flash_init() { return ESP_OK; }
esp_err_t nvs_flash_erase() {
    std::lock_guard<std::mutex> lock(mutex);
    nvs_store.clear();
    return ESP_OK;
}
esp_err_t nvs_open(const char* name, nvs_open_mode_t open_mode, nvs_handle_t* out_handle) {
    if (name == nullptr || out_handle == nullptr) return ESP_ERR_INVALID_ARG;
    std::lock_guard<std::mutex> lock(mutex);
    if (open_mode == NVS_READONLY && nvs_store.find(name) == nvs_store.end()) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    if (open_mode != NVS_READONLY) {
        (void)nvs_store[name];
    }
    const nvs_handle_t handle = next_nvs_handle++;
    nvs_handles[handle] = NvsHandleState{name, open_mode != NVS_READONLY};
    *out_handle = handle;
    return ESP_OK;
}
void nvs_close(nvs_handle_t handle) {
    std::lock_guard<std::mutex> lock(mutex);
    nvs_handles.erase(handle);
}
esp_err_t nvs_commit(nvs_handle_t handle) {
    std::lock_guard<std::mutex> lock(mutex);
    auto it = nvs_handles.find(handle);
    if (it == nvs_handles.end() || !it->second.read_write) return ESP_ERR_INVALID_ARG;
    if (fail_next_nvs_commit) {
        fail_next_nvs_commit = false;
        return ESP_FAIL;
    }
    return ESP_OK;
}
esp_err_t nvs_get_blob(nvs_handle_t handle, const char* key, void* out_value, size_t* length) {
    if (key == nullptr || length == nullptr) return ESP_ERR_INVALID_ARG;
    std::lock_guard<std::mutex> lock(mutex);
    auto hit = nvs_handles.find(handle);
    if (hit == nvs_handles.end()) return ESP_ERR_INVALID_ARG;
    const auto& ns = nvs_store.at(hit->second.ns);
    auto it = ns.find(key);
    if (it == ns.end()) return ESP_ERR_NVS_NOT_FOUND;
    if (it->second.kind != NvsEntry::Kind::kBlob) return ESP_ERR_NVS_TYPE_MISMATCH;
    const std::string& data = it->second.str_val;
    if (out_value != nullptr) {
        if (*length < data.size()) return ESP_ERR_NO_MEM;
        std::memcpy(out_value, data.data(), data.size());
    }
    *length = data.size();
    return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t handle, const char* key, const void* value, size_t length) {
    if (key == nullptr || value == nullptr) return ESP_ERR_INVALID_ARG;
    std::function<void()> hook;
    {
        std::lock_guard<std::mutex> lock(mutex);
        hook.swap(before_wifi_write);
    }
    if (hook) hook();
    std::lock_guard<std::mutex> lock(mutex);
    auto hit = nvs_handles.find(handle);
    if (hit == nvs_handles.end() || !hit->second.read_write) return ESP_ERR_INVALID_ARG;
    if (FailWrite(key)) return ESP_FAIL;
    nvs_store[hit->second.ns][key] = NvsEntry{NvsEntry::Kind::kBlob,
        std::string(static_cast<const char*>(value), length), 0, 0};
    AfterNvsWrite();
    return ESP_OK;
}
esp_err_t nvs_erase_key(nvs_handle_t handle, const char* key) {
    if (key == nullptr) return ESP_ERR_INVALID_ARG;
    std::lock_guard<std::mutex> lock(mutex);
    auto hit = nvs_handles.find(handle);
    if (hit == nvs_handles.end() || !hit->second.read_write) return ESP_ERR_INVALID_ARG;
    if (FailWrite(key)) return ESP_FAIL;
    if (nvs_store[hit->second.ns].erase(key) == 0) return ESP_ERR_NVS_NOT_FOUND;
    AfterNvsWrite();
    return ESP_OK;
}
esp_err_t nvs_purge_all(nvs_handle_t handle) {
    std::lock_guard<std::mutex> lock(mutex);
    auto hit = nvs_handles.find(handle);
    return hit != nvs_handles.end() && hit->second.read_write ? ESP_OK : ESP_ERR_INVALID_ARG;
}
esp_err_t nvs_get_str(nvs_handle_t handle, const char* key, char* out_value, size_t* length) {
    if (key == nullptr || length == nullptr) return ESP_ERR_INVALID_ARG;
    std::lock_guard<std::mutex> lock(mutex);
    auto hit = nvs_handles.find(handle);
    if (hit == nvs_handles.end()) return ESP_ERR_INVALID_ARG;
    auto ns_it = nvs_store.find(hit->second.ns);
    if (ns_it == nvs_store.end()) return ESP_ERR_NVS_NOT_FOUND;
    auto kit = ns_it->second.find(key);
    if (kit == ns_it->second.end()) return ESP_ERR_NVS_NOT_FOUND;
    if (kit->second.kind != NvsEntry::Kind::kString) return ESP_ERR_NVS_TYPE_MISMATCH;
    const size_t required = kit->second.str_val.size() + 1;
    if (out_value == nullptr) {
        *length = required;
        return ESP_OK;
    }
    if (*length < required) return ESP_ERR_NO_MEM;
    std::memcpy(out_value, kit->second.str_val.c_str(), required);
    *length = required;
    return ESP_OK;
}
esp_err_t nvs_set_str(nvs_handle_t handle, const char* key, const char* value) {
    if (key == nullptr || value == nullptr) return ESP_ERR_INVALID_ARG;
    std::lock_guard<std::mutex> lock(mutex);
    auto hit = nvs_handles.find(handle);
    if (hit == nvs_handles.end() || !hit->second.read_write) return ESP_ERR_INVALID_ARG;
    if (FailWrite(key)) return ESP_FAIL;
    nvs_store[hit->second.ns][key] = NvsEntry{NvsEntry::Kind::kString, value, 0, 0};
    AfterNvsWrite();
    return ESP_OK;
}
esp_err_t nvs_get_i32(nvs_handle_t handle, const char* key, int32_t* out_value) {
    if (key == nullptr || out_value == nullptr) return ESP_ERR_INVALID_ARG;
    std::lock_guard<std::mutex> lock(mutex);
    auto hit = nvs_handles.find(handle);
    if (hit == nvs_handles.end()) return ESP_ERR_INVALID_ARG;
    auto ns_it = nvs_store.find(hit->second.ns);
    if (ns_it == nvs_store.end()) return ESP_ERR_NVS_NOT_FOUND;
    auto kit = ns_it->second.find(key);
    if (kit == ns_it->second.end()) return ESP_ERR_NVS_NOT_FOUND;
    if (kit->second.kind != NvsEntry::Kind::kI32) return ESP_ERR_NVS_TYPE_MISMATCH;
    *out_value = kit->second.i32_val;
    return ESP_OK;
}
esp_err_t nvs_set_i32(nvs_handle_t handle, const char* key, int32_t value) {
    if (key == nullptr) return ESP_ERR_INVALID_ARG;
    std::lock_guard<std::mutex> lock(mutex);
    auto hit = nvs_handles.find(handle);
    if (hit == nvs_handles.end() || !hit->second.read_write) return ESP_ERR_INVALID_ARG;
    if (FailWrite(key)) return ESP_FAIL;
    nvs_store[hit->second.ns][key] = NvsEntry{NvsEntry::Kind::kI32, {}, value, 0};
    AfterNvsWrite();
    return ESP_OK;
}
esp_err_t nvs_get_u8(nvs_handle_t handle, const char* key, uint8_t* out_value) {
    if (key == nullptr || out_value == nullptr) return ESP_ERR_INVALID_ARG;
    std::lock_guard<std::mutex> lock(mutex);
    auto hit = nvs_handles.find(handle);
    if (hit == nvs_handles.end()) return ESP_ERR_INVALID_ARG;
    auto ns_it = nvs_store.find(hit->second.ns);
    if (ns_it == nvs_store.end()) return ESP_ERR_NVS_NOT_FOUND;
    auto kit = ns_it->second.find(key);
    if (kit == ns_it->second.end()) return ESP_ERR_NVS_NOT_FOUND;
    if (kit->second.kind != NvsEntry::Kind::kU8) return ESP_ERR_NVS_TYPE_MISMATCH;
    *out_value = kit->second.u8_val;
    return ESP_OK;
}
esp_err_t nvs_set_u8(nvs_handle_t handle, const char* key, uint8_t value) {
    if (key == nullptr) return ESP_ERR_INVALID_ARG;
    std::lock_guard<std::mutex> lock(mutex);
    auto hit = nvs_handles.find(handle);
    if (hit == nvs_handles.end() || !hit->second.read_write) return ESP_ERR_INVALID_ARG;
    if (FailWrite(key)) return ESP_FAIL;
    nvs_store[hit->second.ns][key] = NvsEntry{NvsEntry::Kind::kU8, {}, 0, value};
    AfterNvsWrite();
    return ESP_OK;
}
esp_err_t nvs_get_stats(const char*, nvs_stats_t* nvs_stats) {
    if (nvs_stats == nullptr) return ESP_ERR_INVALID_ARG;
    std::lock_guard<std::mutex> lock(mutex);
    size_t used = 0;
    for (const auto& entry : nvs_store) used += entry.second.size();
    nvs_stats->used_entries = used;
    nvs_stats->free_entries = 1000;
    nvs_stats->available_entries = 1000;
    nvs_stats->total_entries = used + 1000;
    nvs_stats->namespace_count = nvs_store.size();
    return ESP_OK;
}
esp_err_t esp_netif_init() { return ESP_OK; }
esp_err_t esp_event_loop_create_default() { return ESP_OK; }
esp_netif_t* esp_netif_create_default_wifi_sta() { DriverCall call; return &netif; }
void esp_netif_destroy_default_wifi(void*) { DriverCall call; }
esp_err_t esp_netif_get_ip_info(esp_netif_t*, esp_netif_ip_info_t* result) {
    DriverCall call; ++ip_info_calls; std::lock_guard<std::mutex> lock(mutex);
    if (ip_info_result != ESP_OK) return ip_info_result;
    result->ip.addr = live_ip;
    result->gw.addr = 0xc0a85801;       // 192.168.88.1
    result->netmask.addr = 0xffffff00;  // 255.255.255.0
    return ESP_OK;
}
esp_err_t esp_netif_set_hostname(esp_netif_t*, const char* hostname) {
    DriverCall call; std::lock_guard<std::mutex> lock(mutex); netif_hostname = hostname; return ESP_OK;
}
esp_err_t esp_read_mac(uint8_t* mac, esp_mac_type_t) {
    const uint8_t fixed[6] = {0x44, 0x1b, 0xf6, 0xc3, 0xb4, 0x30};
    std::copy(fixed, fixed + 6, mac); return ESP_OK;
}
esp_err_t mdns_init() { std::lock_guard<std::mutex> lock(mutex); return mdns_init_result; }
esp_err_t mdns_hostname_set(const char* hostname) {
    std::lock_guard<std::mutex> lock(mutex); mdns_hostname = hostname; return ESP_OK;
}
esp_err_t mdns_instance_name_set(const char* instance) {
    std::lock_guard<std::mutex> lock(mutex); mdns_instance_name = instance; return ESP_OK;
}
esp_err_t esp_wifi_init(const wifi_init_config_t*) { DriverCall call; return ESP_OK; }
esp_err_t esp_wifi_deinit() { DriverCall call; return ESP_OK; }
esp_err_t esp_wifi_start() { DriverCall call; return ESP_OK; }
esp_err_t esp_wifi_stop() { DriverCall call; return ESP_OK; }
esp_err_t esp_wifi_set_mode(int) { DriverCall call; return ESP_OK; }
esp_err_t esp_wifi_set_config(int, const wifi_config_t* config) {
    DriverCall call; std::lock_guard<std::mutex> lock(mutex);
    configured_ssid.assign(reinterpret_cast<const char*>(config->sta.ssid), strnlen(reinterpret_cast<const char*>(config->sta.ssid), 32));
    configured_password.assign(reinterpret_cast<const char*>(config->sta.password), strnlen(reinterpret_cast<const char*>(config->sta.password), 64));
    return ESP_OK;
}
esp_err_t esp_wifi_connect() {
    DriverCall call; ++connect_calls;
    std::function<void()> hook; esp_err_t result;
    { std::lock_guard<std::mutex> lock(mutex); hook = before_connect; result = connect_result; }
    if (hook) hook();
    return result;
}
esp_err_t esp_wifi_disconnect() {
    DriverCall call; ++disconnect_calls;
    std::lock_guard<std::mutex> lock(mutex);
    if (disconnect_result == ESP_ERR_WIFI_NOT_CONNECT) associated = false;
    return disconnect_result;
}
esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t* ap) {
    DriverCall call; std::lock_guard<std::mutex> lock(mutex);
    if (ap_info_result != ESP_OK) return ap_info_result;
    if (!associated) return ESP_ERR_WIFI_NOT_CONNECT;
    std::memcpy(ap->ssid, associated_ssid.data(), std::min(associated_ssid.size(), sizeof(ap->ssid)));
    ap->rssi = -57;
    return ESP_OK;
}
esp_err_t esp_wifi_scan_start(const wifi_scan_config_t*, bool) { DriverCall call; return ESP_OK; }
esp_err_t esp_wifi_scan_stop() { DriverCall call; return ESP_OK; }
esp_err_t esp_wifi_clear_ap_list() { DriverCall call; return ESP_OK; }
esp_err_t esp_wifi_scan_get_ap_num(uint16_t* count) { DriverCall call; *count = 0; return ESP_OK; }
esp_err_t esp_wifi_scan_get_ap_records(uint16_t*, wifi_ap_record_t*) { DriverCall call; return ESP_OK; }
esp_err_t esp_event_handler_instance_register(esp_event_base_t base, int32_t, esp_event_handler_t callback,
                                              void* arg, esp_event_handler_instance_t* instance) {
    std::lock_guard<std::mutex> lock(mutex);
    auto item = std::make_unique<Registration>(Registration{base, callback, arg});
    *instance = item.get(); handlers.push_back(std::move(item)); return ESP_OK;
}
esp_err_t esp_event_handler_instance_unregister(esp_event_base_t, int32_t, esp_event_handler_instance_t instance) {
    std::lock_guard<std::mutex> lock(mutex);
    handlers.erase(std::remove_if(handlers.begin(), handlers.end(), [instance](const auto& item) {
        return item.get() == instance;
    }), handlers.end()); return ESP_OK;
}
esp_err_t esp_event_post(esp_event_base_t base, int32_t id, const void* data, size_t size, TickType_t) {
    { std::lock_guard<std::mutex> lock(mutex); if (event_post_failure) return ESP_FAIL; }
    Enqueue(base, id, data, size); return ESP_OK;
}
int64_t esp_timer_get_time() { return now; }
TaskHandle_t xTaskGetCurrentTaskHandle() {
    static int event_id; static thread_local int task_id;
    return event_context ? &event_id : &task_id;
}
void vTaskDelay(TickType_t) {
    std::function<void()> hook;
    {
        std::lock_guard<std::mutex> lock(mutex);
        hook.swap(before_task_delay);
    }
    if (hook) hook();
    std::this_thread::yield();
}
TimerHandle_t xTimerCreate(const char*, TickType_t, BaseType_t, void* id, TimerCallbackFunction_t callback) {
    std::lock_guard<std::mutex> lock(mutex);
    auto timer = std::make_unique<HostTimer>(HostTimer{id, callback});
    auto* pointer = timer.get(); timers.push_back(std::move(timer)); return pointer;
}
BaseType_t xTimerStart(TimerHandle_t timer, TickType_t) {
    std::lock_guard<std::mutex> lock(mutex); timer->active = true; return pdPASS;
}
BaseType_t xTimerDelete(TimerHandle_t timer, TickType_t) {
    std::lock_guard<std::mutex> lock(mutex); timer->deleting = true; timer->active = false;
    timer_deletion = true; return pdPASS;
}
BaseType_t xTimerPendFunctionCall(PendedFunction_t callback, void* arg, uint32_t value, TickType_t) {
    {
        std::unique_lock<std::mutex> lock(mutex);
        timer_idle.wait(lock, []() { return timers_in_flight == 0; });
        timers.erase(std::remove_if(timers.begin(), timers.end(), [](const auto& item) {
            return item->deleting;
        }), timers.end());
    }
    callback(arg, value); return pdPASS;
}
void* pvTimerGetTimerID(TimerHandle_t timer) { return timer->id; }
