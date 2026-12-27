#pragma once

#include "miniapp/miniapp_package.h"
#include "miniapp/miniapp_quota_ledger.h"

#include <lvgl.h>
#include "wasm_export.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rodakos {

inline constexpr int32_t kMiniAppEventClick = 1;
inline constexpr size_t kMiniAppMaxTextBytes = 512;
inline constexpr size_t kMiniAppMaxStorageKeyBytes = 64;
inline constexpr size_t kMiniAppMaxSingleFileBytes = 16384;
inline constexpr size_t kMiniAppMaxTotalStorageBytes = 65536;
inline constexpr size_t kMiniAppMaxStorageFiles = 64;
inline constexpr size_t kMiniAppMaxStoragePathDepth = 4;

struct MiniAppSensorSnapshot {
    int32_t temp_centi_c = 2500;
    int32_t humidity_centi_pct = 5000;
    uint32_t uptime_ms = 0;
};

using MiniAppSensorSnapshotProvider = std::function<MiniAppSensorSnapshot()>;
using MiniAppWidgetEventCallback = std::function<void(int32_t widget_id, int32_t event_code)>;

class MiniAppStorageLeaseSet {
public:
    bool TryAcquire(std::string_view normalized_virtual_path);
    bool Conflicts(std::string_view normalized_virtual_path) const;
    void Release(std::string_view normalized_virtual_path);

private:
    static bool PathsConflict(std::string_view left, std::string_view right);

    mutable std::mutex mutex_;
    std::vector<std::string> active_paths_;
};

bool ResolveMiniAppStoragePath(std::string_view storage_root,
                               std::string_view app_id,
                               std::string_view raw_key,
                               std::string& out_virtual_path,
                               std::string& out_host_path,
                               std::string& error);

class MiniAppCapabilityBroker {
public:
    MiniAppCapabilityBroker(std::string app_id,
                            uint32_t granted_capabilities,
                            MiniAppQuotaLedger& ledger,
                            std::string storage_root,
                            MiniAppStorageLeaseSet& lease_set,
                            MiniAppSensorSnapshotProvider sensor_provider,
                            MiniAppWidgetEventCallback event_callback);
    ~MiniAppCapabilityBroker();

    MiniAppCapabilityBroker(const MiniAppCapabilityBroker&) = delete;
    MiniAppCapabilityBroker& operator=(const MiniAppCapabilityBroker&) = delete;

    void AttachContainer(lv_obj_t* sandbox_root, int32_t width, int32_t height);
    void ClearWidgets();

    lv_obj_t* FindWidgetForTesting(int32_t widget_id) const;
    size_t live_widget_count() const { return ledger_.live_widget_count(); }
    bool quota_exhausted() const { return quota_exhausted_; }

    int32_t HostUiClear(wasm_exec_env_t exec_env);
    int32_t HostUiCreateLabel(wasm_exec_env_t exec_env, const char* text, uint32_t text_len);
    int32_t HostUiCreateButton(wasm_exec_env_t exec_env, const char* text, uint32_t text_len);
    int32_t HostUiSetText(wasm_exec_env_t exec_env,
                          int32_t widget_id,
                          const char* text,
                          uint32_t text_len);
    int32_t HostUiSetPos(wasm_exec_env_t exec_env, int32_t widget_id, int32_t x, int32_t y);
    int32_t HostUiSetSize(wasm_exec_env_t exec_env, int32_t widget_id, int32_t w, int32_t h);

    int32_t HostSensorGetTempCentiC(wasm_exec_env_t exec_env);
    int32_t HostSensorGetHumidityCentiPct(wasm_exec_env_t exec_env);
    int32_t HostSystemGetUptimeMs(wasm_exec_env_t exec_env);

    int32_t HostStorageWrite(wasm_exec_env_t exec_env,
                             const char* key_ptr,
                             uint32_t key_len,
                             const uint8_t* data_ptr,
                             uint32_t data_len);
    int32_t HostStorageRead(wasm_exec_env_t exec_env,
                            const char* key_ptr,
                            uint32_t key_len,
                            uint8_t* out_ptr,
                            uint32_t out_cap);
    int32_t HostStorageDelete(wasm_exec_env_t exec_env, const char* key_ptr, uint32_t key_len);

    static std::span<NativeSymbol> GetNativeSymbols();
    static bool SelfCheckContract(std::string& error);

private:
    enum class WidgetKind : uint8_t {
        kNone = 0,
        kLabel,
        kButton,
    };

    struct WidgetSlot {
        lv_obj_t* obj = nullptr;
        char* owned_text = nullptr;
        MiniAppCapabilityBroker* broker = nullptr;
        int32_t id = 0;
        WidgetKind kind = WidgetKind::kNone;
    };

    static void ButtonClickedCallback(lv_event_t* event);
    int32_t CreateTextWidget(wasm_exec_env_t exec_env,
                             WidgetKind kind,
                             const char* text,
                             uint32_t text_len);
    WidgetSlot* LookupSlot(int32_t widget_id);
    const WidgetSlot* LookupSlot(int32_t widget_id) const;
    void TrapQuotaExhausted(wasm_exec_env_t exec_env);
    void ComputeCurrentAppStorageUsage(const std::string& app_dir_host_path,
                                       const std::string& exclude_host_path,
                                       size_t& out_bytes,
                                       size_t& out_file_count) const;

    std::string app_id_;
    uint32_t granted_capabilities_ = kMiniAppCapNone;
    MiniAppQuotaLedger& ledger_;
    std::string storage_root_;
    MiniAppStorageLeaseSet& lease_set_;
    MiniAppSensorSnapshotProvider sensor_provider_;
    MiniAppWidgetEventCallback event_callback_;
    lv_obj_t* sandbox_root_ = nullptr;
    int32_t container_width_ = 320;
    int32_t container_height_ = 200;
    bool quota_exhausted_ = false;
    std::array<WidgetSlot, kMiniAppMaxWidgets> slots_{};
};

}  // namespace rodakos
