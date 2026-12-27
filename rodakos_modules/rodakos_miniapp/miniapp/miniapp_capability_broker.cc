#include "miniapp/miniapp_capability_broker.h"

#include "miniapp/miniapp_wasm_validator.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(ESP_PLATFORM)
#include "esp_timer.h"
#else
#include <chrono>
#endif

namespace rodakos {
namespace {

constexpr std::string_view kEmbeddedApiJson = R"JSON({
  "schema": "rodak-miniapp-api-v1",
  "module": "rodak_miniapp",
  "functions": [
    { "name": "ui_clear", "signature": "()i", "capability": "ui" },
    { "name": "ui_create_label", "signature": "(*~)i", "capability": "ui" },
    { "name": "ui_create_button", "signature": "(*~)i", "capability": "ui" },
    { "name": "ui_set_text", "signature": "(i*~)i", "capability": "ui" },
    { "name": "ui_set_pos", "signature": "(iii)i", "capability": "ui" },
    { "name": "ui_set_size", "signature": "(iii)i", "capability": "ui" },
    { "name": "sensor_get_temp_centi_c", "signature": "()i", "capability": "sensor_readonly" },
    { "name": "sensor_get_humidity_centi_pct", "signature": "()i", "capability": "sensor_readonly" },
    { "name": "system_get_uptime_ms", "signature": "()i", "capability": "sensor_readonly" },
    { "name": "storage_write", "signature": "(*~*~)i", "capability": "storage_sandbox" },
    { "name": "storage_read", "signature": "(*~*~)i", "capability": "storage_sandbox" },
    { "name": "storage_delete", "signature": "(*~)i", "capability": "storage_sandbox" }
  ]
})JSON";

MiniAppCapabilityBroker* BrokerFromExecEnv(wasm_exec_env_t exec_env) {
    if (exec_env == nullptr) {
        return nullptr;
    }
    wasm_module_inst_t inst = wasm_runtime_get_module_inst(exec_env);
    if (inst == nullptr) {
        return nullptr;
    }
    return static_cast<MiniAppCapabilityBroker*>(wasm_runtime_get_custom_data(inst));
}

bool ValidateGuestTextSlice(const char* text, uint32_t text_len) {
    if (text_len > kMiniAppMaxTextBytes) {
        return false;
    }
    if (text_len == 0) {
        return true;
    }
    if (text == nullptr) {
        return false;
    }
    return std::memchr(text, '\0', text_len) == nullptr;
}

uint32_t DefaultHostUptimeMs() {
#if defined(ESP_PLATFORM)
    return static_cast<uint32_t>(esp_timer_get_time() / 1000LL);
#else
    using Clock = std::chrono::steady_clock;
    static const auto kStart = Clock::now();
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - kStart).count();
    return static_cast<uint32_t>(elapsed);
#endif
}

int32_t NativeUiClear(wasm_exec_env_t exec_env) {
    auto* broker = BrokerFromExecEnv(exec_env);
    return broker != nullptr ? broker->HostUiClear(exec_env) : -1;
}

int32_t NativeUiCreateLabel(wasm_exec_env_t exec_env, const char* text, uint32_t text_len) {
    auto* broker = BrokerFromExecEnv(exec_env);
    return broker != nullptr ? broker->HostUiCreateLabel(exec_env, text, text_len) : -1;
}

int32_t NativeUiCreateButton(wasm_exec_env_t exec_env, const char* text, uint32_t text_len) {
    auto* broker = BrokerFromExecEnv(exec_env);
    return broker != nullptr ? broker->HostUiCreateButton(exec_env, text, text_len) : -1;
}

int32_t NativeUiSetText(wasm_exec_env_t exec_env,
                        int32_t widget_id,
                        const char* text,
                        uint32_t text_len) {
    auto* broker = BrokerFromExecEnv(exec_env);
    return broker != nullptr ? broker->HostUiSetText(exec_env, widget_id, text, text_len) : -1;
}

int32_t NativeUiSetPos(wasm_exec_env_t exec_env, int32_t widget_id, int32_t x, int32_t y) {
    auto* broker = BrokerFromExecEnv(exec_env);
    return broker != nullptr ? broker->HostUiSetPos(exec_env, widget_id, x, y) : -1;
}

int32_t NativeUiSetSize(wasm_exec_env_t exec_env, int32_t widget_id, int32_t w, int32_t h) {
    auto* broker = BrokerFromExecEnv(exec_env);
    return broker != nullptr ? broker->HostUiSetSize(exec_env, widget_id, w, h) : -1;
}

int32_t NativeSensorGetTemp(wasm_exec_env_t exec_env) {
    auto* broker = BrokerFromExecEnv(exec_env);
    return broker != nullptr ? broker->HostSensorGetTempCentiC(exec_env) : -1;
}

int32_t NativeSensorGetHumidity(wasm_exec_env_t exec_env) {
    auto* broker = BrokerFromExecEnv(exec_env);
    return broker != nullptr ? broker->HostSensorGetHumidityCentiPct(exec_env) : -1;
}

int32_t NativeSystemGetUptime(wasm_exec_env_t exec_env) {
    auto* broker = BrokerFromExecEnv(exec_env);
    return broker != nullptr ? broker->HostSystemGetUptimeMs(exec_env) : -1;
}

int32_t NativeStorageWrite(wasm_exec_env_t exec_env,
                           const char* key_ptr,
                           uint32_t key_len,
                           const uint8_t* data_ptr,
                           uint32_t data_len) {
    auto* broker = BrokerFromExecEnv(exec_env);
    return broker != nullptr
               ? broker->HostStorageWrite(exec_env, key_ptr, key_len, data_ptr, data_len)
               : -1;
}

int32_t NativeStorageRead(wasm_exec_env_t exec_env,
                          const char* key_ptr,
                          uint32_t key_len,
                          uint8_t* out_ptr,
                          uint32_t out_cap) {
    auto* broker = BrokerFromExecEnv(exec_env);
    return broker != nullptr
               ? broker->HostStorageRead(exec_env, key_ptr, key_len, out_ptr, out_cap)
               : -1;
}

int32_t NativeStorageDelete(wasm_exec_env_t exec_env, const char* key_ptr, uint32_t key_len) {
    auto* broker = BrokerFromExecEnv(exec_env);
    return broker != nullptr ? broker->HostStorageDelete(exec_env, key_ptr, key_len) : -1;
}

// Note: WAMR register_natives sorts NativeSymbol in-place with qsort by symbol name, so
// SelfCheckContract looks up each entry by name rather than assuming unsorted array index order.
NativeSymbol g_miniapp_native_symbols[] = {
    {"ui_clear", reinterpret_cast<void*>(&NativeUiClear), "()i", nullptr},
    {"ui_create_label", reinterpret_cast<void*>(&NativeUiCreateLabel), "(*~)i", nullptr},
    {"ui_create_button", reinterpret_cast<void*>(&NativeUiCreateButton), "(*~)i", nullptr},
    {"ui_set_text", reinterpret_cast<void*>(&NativeUiSetText), "(i*~)i", nullptr},
    {"ui_set_pos", reinterpret_cast<void*>(&NativeUiSetPos), "(iii)i", nullptr},
    {"ui_set_size", reinterpret_cast<void*>(&NativeUiSetSize), "(iii)i", nullptr},
    {"sensor_get_temp_centi_c", reinterpret_cast<void*>(&NativeSensorGetTemp), "()i", nullptr},
    {"sensor_get_humidity_centi_pct",
     reinterpret_cast<void*>(&NativeSensorGetHumidity),
     "()i",
     nullptr},
    {"system_get_uptime_ms", reinterpret_cast<void*>(&NativeSystemGetUptime), "()i", nullptr},
    {"storage_write", reinterpret_cast<void*>(&NativeStorageWrite), "(*~*~)i", nullptr},
    {"storage_read", reinterpret_cast<void*>(&NativeStorageRead), "(*~*~)i", nullptr},
    {"storage_delete", reinterpret_cast<void*>(&NativeStorageDelete), "(*~)i", nullptr},
};

std::string AsciiLower(std::string_view input) {
    std::string out(input.size(), '\0');
    for (size_t i = 0; i < input.size(); ++i) {
        const unsigned char ch = static_cast<unsigned char>(input[i]);
        out[i] = static_cast<char>((ch >= 'A' && ch <= 'Z') ? (ch - 'A' + 'a') : ch);
    }
    return out;
}

}  // namespace

bool MiniAppStorageLeaseSet::PathsConflict(std::string_view left, std::string_view right) {
    const std::string l = AsciiLower(left);
    const std::string r = AsciiLower(right);
    if (l == r) {
        return true;
    }
    if (l.size() < r.size() && r.starts_with(l) && r[l.size()] == '/') {
        return true;
    }
    if (r.size() < l.size() && l.starts_with(r) && l[r.size()] == '/') {
        return true;
    }
    return false;
}

bool MiniAppStorageLeaseSet::TryAcquire(std::string_view normalized_virtual_path) {
    if (normalized_virtual_path.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& existing : active_paths_) {
        if (PathsConflict(existing, normalized_virtual_path)) {
            return false;
        }
    }
    active_paths_.emplace_back(normalized_virtual_path);
    return true;
}

bool MiniAppStorageLeaseSet::Conflicts(std::string_view normalized_virtual_path) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& existing : active_paths_) {
        if (PathsConflict(existing, normalized_virtual_path)) {
            return true;
        }
    }
    return false;
}

void MiniAppStorageLeaseSet::Release(std::string_view normalized_virtual_path) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::string needle = AsciiLower(normalized_virtual_path);
    active_paths_.erase(
        std::remove_if(active_paths_.begin(),
                       active_paths_.end(),
                       [&](const std::string& item) { return AsciiLower(item) == needle; }),
        active_paths_.end());
}

bool ResolveMiniAppStoragePath(std::string_view storage_root,
                               std::string_view app_id,
                               std::string_view raw_key,
                               std::string& out_virtual_path,
                               std::string& out_host_path,
                               std::string& error) {
    out_virtual_path.clear();
    out_host_path.clear();
    if (!IsValidMiniAppAppId(app_id) || storage_root.empty()) {
        error = "storage_sandbox_unconfigured";
        return false;
    }
    if (raw_key.empty() || raw_key.size() > kMiniAppMaxStorageKeyBytes) {
        error = "storage_key_length_invalid";
        return false;
    }
    if (raw_key.front() == '/' || raw_key.front() == '\\' || raw_key.front() == '~') {
        error = "storage_absolute_path_forbidden";
        return false;
    }
    for (unsigned char ch : raw_key) {
        if (ch == '\0') {
            error = "storage_nul_byte_forbidden";
            return false;
        }
        if (ch < 0x20 || ch == 0x7f || ch == ':') {
            error = "storage_character_forbidden";
            return false;
        }
    }

    std::vector<std::string> segments;
    size_t start = 0;
    while (start <= raw_key.size()) {
        size_t sep = raw_key.find_first_of("/\\", start);
        if (sep == std::string_view::npos) {
            sep = raw_key.size();
        }
        if (sep == start) {
            error = "storage_empty_segment_forbidden";
            return false;
        }
        const std::string_view seg = raw_key.substr(start, sep - start);
        if (seg == "." || seg == "..") {
            error = "storage_traversal_forbidden";
            return false;
        }
        for (unsigned char ch : seg) {
            const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                            (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' || ch == '.';
            if (!ok) {
                error = "storage_character_forbidden";
                return false;
            }
        }
        segments.emplace_back(seg);
        if (segments.size() > kMiniAppMaxStoragePathDepth) {
            error = "storage_depth_exceeded";
            return false;
        }
        if (sep == raw_key.size()) {
            break;
        }
        start = sep + 1;
    }

    std::string rel;
    for (size_t i = 0; i < segments.size(); ++i) {
        if (i > 0) {
            rel.push_back('/');
        }
        rel += segments[i];
    }

    const std::string expected_prefix = "/miniapps/data/" + std::string(app_id) + "/";
    out_virtual_path = expected_prefix + rel;
    if (!out_virtual_path.starts_with(expected_prefix) ||
        out_virtual_path.starts_with("/rodakos")) {
        out_virtual_path.clear();
        error = "storage_escape_rejected";
        return false;
    }

    std::string root_clean(storage_root);
    while (root_clean.size() > 1 &&
           (root_clean.back() == '/' || root_clean.back() == '\\')) {
        root_clean.pop_back();
    }
    out_host_path = root_clean + out_virtual_path;
    error.clear();
    return true;
}

MiniAppCapabilityBroker::MiniAppCapabilityBroker(std::string app_id,
                                                 uint32_t granted_capabilities,
                                                 MiniAppQuotaLedger& ledger,
                                                 std::string storage_root,
                                                 MiniAppStorageLeaseSet& lease_set,
                                                 MiniAppSensorSnapshotProvider sensor_provider,
                                                 MiniAppWidgetEventCallback event_callback)
    : app_id_(std::move(app_id)),
      granted_capabilities_(granted_capabilities),
      ledger_(ledger),
      storage_root_(std::move(storage_root)),
      lease_set_(lease_set),
      sensor_provider_(std::move(sensor_provider)),
      event_callback_(std::move(event_callback)) {
    while (storage_root_.size() > 1 &&
           (storage_root_.back() == '/' || storage_root_.back() == '\\')) {
        storage_root_.pop_back();
    }
}

MiniAppCapabilityBroker::~MiniAppCapabilityBroker() {
    ClearWidgets();
}

void MiniAppCapabilityBroker::AttachContainer(lv_obj_t* sandbox_root,
                                              int32_t width,
                                              int32_t height) {
    sandbox_root_ = sandbox_root;
    container_width_ = std::max<int32_t>(1, width);
    container_height_ = std::max<int32_t>(1, height);
}

void MiniAppCapabilityBroker::ClearWidgets() {
    for (auto& slot : slots_) {
        if (slot.obj != nullptr) {
            lv_obj_delete(slot.obj);
            slot.obj = nullptr;
            ledger_.ReleaseWidget();
        }
        if (slot.owned_text != nullptr) {
            ledger_.FreeCopiedString(slot.owned_text);
            slot.owned_text = nullptr;
        }
        slot.broker = nullptr;
        slot.id = 0;
        slot.kind = WidgetKind::kNone;
    }
}

lv_obj_t* MiniAppCapabilityBroker::FindWidgetForTesting(int32_t widget_id) const {
    const WidgetSlot* slot = LookupSlot(widget_id);
    return slot != nullptr ? slot->obj : nullptr;
}

MiniAppCapabilityBroker::WidgetSlot* MiniAppCapabilityBroker::LookupSlot(int32_t widget_id) {
    if (widget_id < 1 || static_cast<size_t>(widget_id) > slots_.size()) {
        return nullptr;
    }
    WidgetSlot& slot = slots_[static_cast<size_t>(widget_id - 1)];
    return slot.obj != nullptr ? &slot : nullptr;
}

const MiniAppCapabilityBroker::WidgetSlot* MiniAppCapabilityBroker::LookupSlot(
    int32_t widget_id) const {
    if (widget_id < 1 || static_cast<size_t>(widget_id) > slots_.size()) {
        return nullptr;
    }
    const WidgetSlot& slot = slots_[static_cast<size_t>(widget_id - 1)];
    return slot.obj != nullptr ? &slot : nullptr;
}

void MiniAppCapabilityBroker::TrapQuotaExhausted(wasm_exec_env_t exec_env) {
    quota_exhausted_ = true;
    if (exec_env != nullptr) {
        wasm_module_inst_t inst = wasm_runtime_get_module_inst(exec_env);
        if (inst != nullptr) {
            wasm_runtime_set_exception(inst, "psram quota exhausted");
        }
    }
}

void MiniAppCapabilityBroker::ButtonClickedCallback(lv_event_t* event) {
    auto* slot = static_cast<WidgetSlot*>(lv_event_get_user_data(event));
    if (slot == nullptr || slot->broker == nullptr || slot->id <= 0) {
        return;
    }
    // Copy the callback onto the stack: if on_event traps, TransitionToErrorCard destroys
    // *broker synchronously before this handler unwinds.
    MiniAppWidgetEventCallback callback = slot->broker->event_callback_;
    const int32_t widget_id = slot->id;
    if (callback) {
        callback(widget_id, kMiniAppEventClick);
    }
}

int32_t MiniAppCapabilityBroker::CreateTextWidget(wasm_exec_env_t exec_env,
                                                  WidgetKind kind,
                                                  const char* text,
                                                  uint32_t text_len) {
    if ((granted_capabilities_ & kMiniAppCapUi) == 0 || sandbox_root_ == nullptr) {
        return -1;
    }
    if (!ValidateGuestTextSlice(text, text_len)) {
        return -2;
    }

    size_t free_idx = slots_.size();
    for (size_t i = 0; i < slots_.size(); ++i) {
        if (slots_[i].obj == nullptr) {
            free_idx = i;
            break;
        }
    }
    if (free_idx >= slots_.size() || !ledger_.ChargeWidget()) {
        TrapQuotaExhausted(exec_env);
        return -3;
    }

    const std::string_view slice(text != nullptr ? text : "", text_len);
    char* copy = ledger_.CopyStringChecked(slice);
    if (copy == nullptr) {
        ledger_.ReleaseWidget();
        TrapQuotaExhausted(exec_env);
        return -3;
    }

    lv_obj_t* created = nullptr;
    if (kind == WidgetKind::kLabel) {
        created = lv_label_create(sandbox_root_);
        if (created != nullptr) {
            lv_label_set_text_static(created, copy);
        }
    } else if (kind == WidgetKind::kButton) {
        created = lv_button_create(sandbox_root_);
        if (created != nullptr) {
            lv_obj_t* label = lv_label_create(created);
            if (label != nullptr) {
                lv_label_set_text_static(label, copy);
                lv_obj_center(label);
            }
        }
    }
    if (created == nullptr) {
        ledger_.FreeCopiedString(copy);
        ledger_.ReleaseWidget();
        return -4;
    }

    WidgetSlot& slot = slots_[free_idx];
    slot.obj = created;
    slot.owned_text = copy;
    slot.broker = this;
    slot.id = static_cast<int32_t>(free_idx + 1);
    slot.kind = kind;

    if (kind == WidgetKind::kButton) {
        lv_obj_add_event_cb(created, ButtonClickedCallback, LV_EVENT_CLICKED, &slot);
    }
    return slot.id;
}

int32_t MiniAppCapabilityBroker::HostUiClear(wasm_exec_env_t exec_env) {
    (void)exec_env;
    if ((granted_capabilities_ & kMiniAppCapUi) == 0 || sandbox_root_ == nullptr) {
        return -1;
    }
    ClearWidgets();
    return 0;
}

int32_t MiniAppCapabilityBroker::HostUiCreateLabel(wasm_exec_env_t exec_env,
                                                   const char* text,
                                                   uint32_t text_len) {
    return CreateTextWidget(exec_env, WidgetKind::kLabel, text, text_len);
}

int32_t MiniAppCapabilityBroker::HostUiCreateButton(wasm_exec_env_t exec_env,
                                                    const char* text,
                                                    uint32_t text_len) {
    return CreateTextWidget(exec_env, WidgetKind::kButton, text, text_len);
}

int32_t MiniAppCapabilityBroker::HostUiSetText(wasm_exec_env_t exec_env,
                                               int32_t widget_id,
                                               const char* text,
                                               uint32_t text_len) {
    if ((granted_capabilities_ & kMiniAppCapUi) == 0) {
        return -1;
    }
    if (!ValidateGuestTextSlice(text, text_len)) {
        return -2;
    }
    WidgetSlot* slot = LookupSlot(widget_id);
    if (slot == nullptr) {
        return -4;
    }
    char* copy = ledger_.CopyStringChecked(std::string_view(text != nullptr ? text : "", text_len));
    if (copy == nullptr) {
        TrapQuotaExhausted(exec_env);
        return -3;
    }
    lv_obj_t* label =
        slot->kind == WidgetKind::kLabel ? slot->obj : lv_obj_get_child(slot->obj, 0);
    if (label != nullptr) {
        lv_label_set_text_static(label, copy);
    }
    if (slot->owned_text != nullptr) {
        ledger_.FreeCopiedString(slot->owned_text);
    }
    slot->owned_text = copy;
    return 0;
}

int32_t MiniAppCapabilityBroker::HostUiSetPos(wasm_exec_env_t exec_env,
                                              int32_t widget_id,
                                              int32_t x,
                                              int32_t y) {
    (void)exec_env;
    if ((granted_capabilities_ & kMiniAppCapUi) == 0) {
        return -1;
    }
    WidgetSlot* slot = LookupSlot(widget_id);
    if (slot == nullptr) {
        return -4;
    }
    const int32_t clamped_x = std::clamp<int32_t>(x, 0, std::max<int32_t>(0, container_width_ - 1));
    const int32_t clamped_y =
        std::clamp<int32_t>(y, 0, std::max<int32_t>(0, container_height_ - 1));
    lv_obj_set_pos(slot->obj, static_cast<lv_coord_t>(clamped_x),
                   static_cast<lv_coord_t>(clamped_y));
    return 0;
}

int32_t MiniAppCapabilityBroker::HostUiSetSize(wasm_exec_env_t exec_env,
                                               int32_t widget_id,
                                               int32_t w,
                                               int32_t h) {
    (void)exec_env;
    if ((granted_capabilities_ & kMiniAppCapUi) == 0) {
        return -1;
    }
    WidgetSlot* slot = LookupSlot(widget_id);
    if (slot == nullptr) {
        return -4;
    }
    const int32_t clamped_w = std::clamp<int32_t>(w, 1, container_width_);
    const int32_t clamped_h = std::clamp<int32_t>(h, 1, container_height_);
    lv_obj_set_size(slot->obj, static_cast<lv_coord_t>(clamped_w),
                    static_cast<lv_coord_t>(clamped_h));
    return 0;
}

int32_t MiniAppCapabilityBroker::HostSensorGetTempCentiC(wasm_exec_env_t exec_env) {
    (void)exec_env;
    if ((granted_capabilities_ & kMiniAppCapSensorReadOnly) == 0) {
        return INT32_MIN;
    }
    return sensor_provider_ ? sensor_provider_().temp_centi_c : 2500;
}

int32_t MiniAppCapabilityBroker::HostSensorGetHumidityCentiPct(wasm_exec_env_t exec_env) {
    (void)exec_env;
    if ((granted_capabilities_ & kMiniAppCapSensorReadOnly) == 0) {
        return -1;
    }
    return sensor_provider_ ? sensor_provider_().humidity_centi_pct : 5000;
}

int32_t MiniAppCapabilityBroker::HostSystemGetUptimeMs(wasm_exec_env_t exec_env) {
    (void)exec_env;
    if ((granted_capabilities_ & kMiniAppCapSensorReadOnly) == 0) {
        return -1;
    }
    const uint32_t uptime = sensor_provider_ ? sensor_provider_().uptime_ms : DefaultHostUptimeMs();
    return static_cast<int32_t>(uptime & 0x7fffffffU);
}

namespace {

void WalkStorageDirUsage(const std::string& dir_path,
                         const std::string& exclude_host_path,
                         size_t depth,
                         size_t& out_bytes,
                         size_t& out_file_count) {
    if (depth > kMiniAppMaxStoragePathDepth + 2) {
        return;
    }
    DIR* dir = opendir(dir_path.c_str());
    if (dir == nullptr) {
        return;
    }
    while (struct dirent* ent = readdir(dir)) {
        if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        std::string child = dir_path;
        if (!child.empty() && child.back() != '/') {
            child.push_back('/');
        }
        child += ent->d_name;

        struct stat st = {};
        if (stat(child.c_str(), &st) != 0) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            WalkStorageDirUsage(child, exclude_host_path, depth + 1, out_bytes, out_file_count);
        } else if (S_ISREG(st.st_mode)) {
            if (!exclude_host_path.empty() && child == exclude_host_path) {
                continue;
            }
            ++out_file_count;
            if (st.st_size > 0) {
                out_bytes += static_cast<size_t>(st.st_size);
            }
        }
    }
    closedir(dir);
}

bool EnsureParentDirectories(const std::string& file_path, const std::string& storage_root) {
    const size_t last_slash = file_path.rfind('/');
    if (last_slash == std::string::npos || last_slash == 0) {
        return false;
    }
    const std::string parent = file_path.substr(0, last_slash);
    size_t pos = 1;
    if (storage_root.size() > 1 && parent.size() > storage_root.size() &&
        parent.starts_with(storage_root) && parent[storage_root.size()] == '/') {
        pos = storage_root.size() + 1;
    }
    while (pos <= parent.size()) {
        size_t next = parent.find('/', pos);
        if (next == std::string::npos) {
            next = parent.size();
        }
        if (next > 0) {
            const std::string prefix = parent.substr(0, next);
            struct stat st = {};
            if (stat(prefix.c_str(), &st) != 0) {
                if (mkdir(prefix.c_str(), 0755) != 0 && errno != EEXIST) {
                    return false;
                }
            } else if (!S_ISDIR(st.st_mode)) {
                return false;
            }
        }
        if (next == parent.size()) {
            break;
        }
        pos = next + 1;
    }
    struct stat st = {};
    return stat(parent.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

}  // namespace

void MiniAppCapabilityBroker::ComputeCurrentAppStorageUsage(const std::string& app_dir_host_path,
                                                            const std::string& exclude_host_path,
                                                            size_t& out_bytes,
                                                            size_t& out_file_count) const {
    out_bytes = 0;
    out_file_count = 0;
    WalkStorageDirUsage(app_dir_host_path, exclude_host_path, 0, out_bytes, out_file_count);
}

int32_t MiniAppCapabilityBroker::HostStorageWrite(wasm_exec_env_t exec_env,
                                                  const char* key_ptr,
                                                  uint32_t key_len,
                                                  const uint8_t* data_ptr,
                                                  uint32_t data_len) {
    if ((granted_capabilities_ & kMiniAppCapStorageSandbox) == 0) {
        return -1;
    }
    if (key_ptr == nullptr || (data_len > 0 && data_ptr == nullptr) ||
        data_len > kMiniAppMaxSingleFileBytes) {
        return -2;
    }
    std::string virtual_path;
    std::string host_path;
    std::string path_err;
    if (!ResolveMiniAppStoragePath(storage_root_,
                                   app_id_,
                                   std::string_view(key_ptr, key_len),
                                   virtual_path,
                                   host_path,
                                   path_err)) {
        return -3;
    }
    if (!lease_set_.TryAcquire(virtual_path)) {
        return -4;
    }
    struct LeaseGuard {
        MiniAppStorageLeaseSet& set;
        const std::string& path;
        ~LeaseGuard() { set.Release(path); }
    } guard{lease_set_, virtual_path};

    auto* staging = static_cast<uint8_t*>(ledger_.Allocate(data_len == 0 ? 1 : data_len, false));
    if (staging == nullptr) {
        TrapQuotaExhausted(exec_env);
        return -5;
    }
    if (data_len > 0) {
        std::memcpy(staging, data_ptr, data_len);
    }

    const std::string app_root = storage_root_ + "/miniapps/data/" + app_id_;
    size_t existing_other_bytes = 0;
    size_t existing_other_files = 0;
    ComputeCurrentAppStorageUsage(app_root, host_path, existing_other_bytes, existing_other_files);
    if (existing_other_files + 1 > kMiniAppMaxStorageFiles ||
        existing_other_bytes + data_len > kMiniAppMaxTotalStorageBytes) {
        ledger_.Free(staging);
        return -6;
    }

    if (!EnsureParentDirectories(host_path, storage_root_)) {
        ledger_.Free(staging);
        return -7;
    }

    std::FILE* fp = std::fopen(host_path.c_str(), "wb");
    if (fp == nullptr) {
        ledger_.Free(staging);
        return -7;
    }
    const size_t written = data_len > 0 ? std::fwrite(staging, 1, data_len, fp) : 0;
    const int closed = std::fclose(fp);
    ledger_.Free(staging);
    if ((data_len > 0 && written != data_len) || closed != 0) {
        return -7;
    }
    return static_cast<int32_t>(data_len);
}

int32_t MiniAppCapabilityBroker::HostStorageRead(wasm_exec_env_t exec_env,
                                                 const char* key_ptr,
                                                 uint32_t key_len,
                                                 uint8_t* out_ptr,
                                                 uint32_t out_cap) {
    if ((granted_capabilities_ & kMiniAppCapStorageSandbox) == 0) {
        return -1;
    }
    if (key_ptr == nullptr || (out_cap > 0 && out_ptr == nullptr)) {
        return -2;
    }
    std::string virtual_path;
    std::string host_path;
    std::string path_err;
    if (!ResolveMiniAppStoragePath(storage_root_,
                                   app_id_,
                                   std::string_view(key_ptr, key_len),
                                   virtual_path,
                                   host_path,
                                   path_err)) {
        return -3;
    }
    if (lease_set_.Conflicts(virtual_path)) {
        return -4;
    }

    std::FILE* fp = std::fopen(host_path.c_str(), "rb");
    if (fp == nullptr) {
        return -8;
    }
    if (std::fseek(fp, 0, SEEK_END) != 0) {
        std::fclose(fp);
        return -7;
    }
    const long file_size = std::ftell(fp);
    if (file_size < 0 || static_cast<size_t>(file_size) > kMiniAppMaxSingleFileBytes ||
        std::fseek(fp, 0, SEEK_SET) != 0) {
        std::fclose(fp);
        return -7;
    }
    const size_t to_read = std::min<size_t>(static_cast<size_t>(file_size), out_cap);
    auto* staging = static_cast<uint8_t*>(ledger_.Allocate(to_read == 0 ? 1 : to_read, false));
    if (staging == nullptr) {
        std::fclose(fp);
        TrapQuotaExhausted(exec_env);
        return -5;
    }
    const size_t got = to_read > 0 ? std::fread(staging, 1, to_read, fp) : 0;
    std::fclose(fp);
    if (got != to_read) {
        ledger_.Free(staging);
        return -7;
    }
    if (got > 0) {
        std::memcpy(out_ptr, staging, got);
    }
    ledger_.Free(staging);
    return static_cast<int32_t>(got);
}

int32_t MiniAppCapabilityBroker::HostStorageDelete(wasm_exec_env_t exec_env,
                                                   const char* key_ptr,
                                                   uint32_t key_len) {
    (void)exec_env;
    if ((granted_capabilities_ & kMiniAppCapStorageSandbox) == 0) {
        return -1;
    }
    if (key_ptr == nullptr) {
        return -2;
    }
    std::string virtual_path;
    std::string host_path;
    std::string path_err;
    if (!ResolveMiniAppStoragePath(storage_root_,
                                   app_id_,
                                   std::string_view(key_ptr, key_len),
                                   virtual_path,
                                   host_path,
                                   path_err)) {
        return -3;
    }
    if (!lease_set_.TryAcquire(virtual_path)) {
        return -4;
    }
    struct LeaseGuard {
        MiniAppStorageLeaseSet& set;
        const std::string& path;
        ~LeaseGuard() { set.Release(path); }
    } guard{lease_set_, virtual_path};

    struct stat st = {};
    if (stat(host_path.c_str(), &st) != 0) {
        return errno == ENOENT ? 0 : -7;
    }
    return unlink(host_path.c_str()) == 0 ? 1 : -7;
}

std::span<NativeSymbol> MiniAppCapabilityBroker::GetNativeSymbols() {
    return g_miniapp_native_symbols;
}

bool MiniAppCapabilityBroker::SelfCheckContract(std::string& error) {
    if (!VerifyMiniAppApiJsonContract(kEmbeddedApiJson, error)) {
        return false;
    }
    const auto specs = GetMiniAppApiSpecs();
    const auto symbols = GetNativeSymbols();
    if (specs.size() != symbols.size()) {
        error = "native_symbol_count_mismatch";
        return false;
    }
    for (const auto& spec : specs) {
        const auto it = std::find_if(symbols.begin(), symbols.end(), [&](const NativeSymbol& sym) {
            return sym.symbol != nullptr && spec.name == sym.symbol;
        });
        if (it == symbols.end() || it->signature == nullptr ||
            spec.wamr_signature != it->signature || it->func_ptr == nullptr) {
            error = "native_symbol_signature_mismatch";
            return false;
        }
    }
    error.clear();
    return true;
}

}  // namespace rodakos
