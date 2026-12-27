#pragma once

#include "miniapp/miniapp_capability_broker.h"
#include "miniapp/miniapp_package.h"
#include "miniapp/miniapp_quota_ledger.h"
#include "miniapp/miniapp_wasm_validator.h"

#include <lvgl.h>
#include "wasm_export.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>

namespace rodakos {

enum class MiniAppSandboxState : uint8_t {
    kIdle = 0,
    kRunning,
    kTrapped,
    kStopped,
};

struct MiniAppSandboxConfig {
    std::string trusted_public_key_pem;
    std::string expected_key_id;
    std::string storage_root;
    MiniAppHeapSnapshotProvider heap_snapshot_provider;
    MiniAppSensorSnapshotProvider sensor_snapshot_provider;
    std::function<void()> on_error_card_return_home;
};

class MiniAppSandbox {
public:
    MiniAppSandbox();
    ~MiniAppSandbox();

    MiniAppSandbox(const MiniAppSandbox&) = delete;
    MiniAppSandbox& operator=(const MiniAppSandbox&) = delete;

    bool LaunchFromSignedBundle(std::span<const uint8_t> bundle,
                                const MiniAppSandboxConfig& config,
                                lv_obj_t* host_container,
                                std::string& error);

    bool DispatchEvent(int32_t widget_id, int32_t event_code);
    bool DispatchTick(uint32_t now_ms);

    void SetPaused(bool paused);
    bool paused() const { return paused_; }

    void RequestEscapeTerminate();
    void Shutdown();

    MiniAppSandboxState state() const { return state_; }
    const MiniAppManifest& manifest() const { return manifest_; }
    const MiniAppWasmInspection& inspection() const { return inspection_; }
    const MiniAppQuotaLedger& ledger() const { return ledger_; }
    const std::string& last_trap_reason() const { return last_trap_reason_; }

    lv_obj_t* sandbox_root() const { return sandbox_root_; }
    lv_obj_t* error_card() const { return error_card_; }
    lv_obj_t* FindGuestWidgetForTesting(int32_t widget_id) const;

private:
    static void ErrorCardHomeClicked(lv_event_t* event);
    bool CallMeteredExport(const char* export_name,
                           uint32_t argc,
                           uint32_t* argv,
                           std::string& trap_reason);
    void TransitionToErrorCard(std::string_view trap_reason);
    void ReleaseWamrInstanceOnly();

    MiniAppSandboxState state_ = MiniAppSandboxState::kIdle;
    MiniAppManifest manifest_{};
    MiniAppWasmInspection inspection_{};
    MiniAppQuotaLedger ledger_{kMiniAppDefaultQuotaBytes};
    MiniAppStorageLeaseSet lease_set_{};
    std::unique_ptr<MiniAppCapabilityBroker> broker_;
    std::function<void()> on_error_card_return_home_;

    mutable std::mutex instance_mutex_;
    std::atomic<bool> escape_requested_{false};
    bool wamr_acquired_ = false;
    bool paused_ = false;

    uint8_t* loaded_wasm_buf_ = nullptr;
    wasm_module_t module_ = nullptr;
    wasm_module_inst_t module_inst_ = nullptr;
    wasm_exec_env_t exec_env_ = nullptr;

    lv_obj_t* host_container_ = nullptr;
    lv_obj_t* sandbox_root_ = nullptr;
    lv_obj_t* error_card_ = nullptr;
    lv_obj_t* error_reason_label_ = nullptr;
    std::string last_trap_reason_;
};

}  // namespace rodakos
