#include "miniapp/miniapp_sandbox.h"

#include <esp_log.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace rodakos {
namespace {

constexpr const char* TAG = "MiniAppSandbox";
constexpr uint32_t kMiniAppOperandStackBytes = 8192;

}  // namespace

MiniAppSandbox::MiniAppSandbox() = default;

MiniAppSandbox::~MiniAppSandbox() {
    Shutdown();
}

bool MiniAppSandbox::LaunchFromSignedBundle(std::span<const uint8_t> bundle,
                                            const MiniAppSandboxConfig& config,
                                            lv_obj_t* host_container,
                                            std::string& error) {
    if (state_ != MiniAppSandboxState::kIdle) {
        Shutdown();
        escape_requested_.store(false, std::memory_order_release);
    }
    if (escape_requested_.load(std::memory_order_acquire)) {
        error = "terminated by user";
        return false;
    }
    if (host_container == nullptr) {
        error = "host_container_null";
        return false;
    }
    if (!MiniAppCapabilityBroker::SelfCheckContract(error)) {
        return false;
    }

    VerifiedMiniAppPackage pkg;
    if (!VerifyMiniAppPackage(
            bundle, config.trusted_public_key_pem, config.expected_key_id, pkg, error)) {
        ESP_LOGW(TAG, "Rejected .rmini package before load: %s", error.c_str());
        return false;
    }

    MiniAppWasmInspection inspection;
    if (!ValidateMiniAppWasmBytecode(pkg.wasm_bytes,
                                     pkg.manifest.max_memory_pages,
                                     pkg.manifest.capabilities,
                                     inspection,
                                     error)) {
        ESP_LOGW(TAG, "Rejected WASM module '%s' before load: %s",
                 pkg.manifest.app_id.c_str(), error.c_str());
        return false;
    }

    const MiniAppHeapSnapshot heap_snapshot = config.heap_snapshot_provider
                                                  ? config.heap_snapshot_provider()
                                                  : QueryDefaultMiniAppHeapSnapshot();
    if (!CheckMiniAppHeapAdmission(pkg.manifest.psram_quota_bytes, heap_snapshot, error)) {
        ESP_LOGW(TAG, "Rejected MiniApp '%s' on heap admission: %s (internal_largest=%zu psram=%zu)",
                 pkg.manifest.app_id.c_str(),
                 error.c_str(),
                 heap_snapshot.internal_largest_free_bytes,
                 heap_snapshot.psram_free_bytes);
        return false;
    }

    auto native_symbols = MiniAppCapabilityBroker::GetNativeSymbols();
    size_t global_overhead = 0;
    if (!AcquireMiniAppWamrRuntime(native_symbols.data(),
                                   static_cast<uint32_t>(native_symbols.size()),
                                   global_overhead,
                                   error)) {
        return false;
    }
    wamr_acquired_ = true;

    if (global_overhead >= pkg.manifest.psram_quota_bytes) {
        Shutdown();
        error = "quota_exhausted_by_runtime_init";
        return false;
    }

    manifest_ = std::move(pkg.manifest);
    inspection_ = inspection;
    host_container_ = host_container;
    on_error_card_return_home_ = config.on_error_card_return_home;
    paused_ = false;
    last_trap_reason_.clear();
    ledger_.ForceReleaseAll();
    ledger_.ResetQuota(manifest_.psram_quota_bytes - global_overhead);

    loaded_wasm_buf_ = static_cast<uint8_t*>(ledger_.Allocate(pkg.wasm_bytes.size(), false));
    if (loaded_wasm_buf_ == nullptr) {
        Shutdown();
        error = "quota_exhausted_loading_wasm";
        return false;
    }
    std::memcpy(loaded_wasm_buf_, pkg.wasm_bytes.data(), pkg.wasm_bytes.size());

    char wamr_err[128] = {};
    {
        ScopedActiveMiniAppLedger active_ledger(&ledger_);
        module_ = wasm_runtime_load(loaded_wasm_buf_,
                                    static_cast<uint32_t>(pkg.wasm_bytes.size()),
                                    wamr_err,
                                    sizeof(wamr_err));
        if (module_ == nullptr) {
            Shutdown();
            error = wamr_err[0] != '\0' ? std::string("wamr_load_failed:") + wamr_err
                                        : "wamr_load_failed";
            return false;
        }

        wasm_module_inst_t created_inst = wasm_runtime_instantiate(
            module_, kMiniAppOperandStackBytes, 0, wamr_err, sizeof(wamr_err));
        if (created_inst == nullptr) {
            Shutdown();
            error = wamr_err[0] != '\0' ? std::string("wamr_instantiate_failed:") + wamr_err
                                        : "wamr_instantiate_failed";
            return false;
        }

        wasm_exec_env_t created_exec_env =
            wasm_runtime_create_exec_env(created_inst, kMiniAppOperandStackBytes);
        if (created_exec_env == nullptr) {
            wasm_runtime_deinstantiate(created_inst);
            Shutdown();
            error = "wamr_exec_env_failed";
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(instance_mutex_);
            module_inst_ = created_inst;
            exec_env_ = created_exec_env;
            if (escape_requested_.load(std::memory_order_acquire)) {
                wasm_runtime_terminate_exec_env(exec_env_);
            }
        }
    }

    lv_obj_update_layout(host_container_);
    int32_t host_w = lv_obj_get_width(host_container_);
    int32_t host_h = lv_obj_get_height(host_container_);
    if (host_w <= 0) host_w = 320;
    if (host_h <= 0) host_h = 200;

    sandbox_root_ = lv_obj_create(host_container_);
    lv_obj_set_pos(sandbox_root_, 0, 0);
    lv_obj_set_size(sandbox_root_, static_cast<lv_coord_t>(host_w), static_cast<lv_coord_t>(host_h));
    lv_obj_set_style_pad_all(sandbox_root_, 0, 0);
    lv_obj_set_style_border_width(sandbox_root_, 0, 0);
    lv_obj_set_style_radius(sandbox_root_, 0, 0);
    lv_obj_remove_flag(sandbox_root_, LV_OBJ_FLAG_OVERFLOW_VISIBLE);

    broker_ = std::make_unique<MiniAppCapabilityBroker>(
        manifest_.app_id,
        manifest_.capabilities,
        ledger_,
        config.storage_root,
        lease_set_,
        config.sensor_snapshot_provider,
        [this](int32_t widget_id, int32_t event_code) {
            DispatchEvent(widget_id, event_code);
        });
    broker_->AttachContainer(sandbox_root_, host_w, host_h);
    wasm_runtime_set_custom_data(module_inst_, broker_.get());

    state_ = MiniAppSandboxState::kRunning;
    uint32_t argv[1] = {0};
    std::string trap_reason;
    if (!CallMeteredExport("on_start", 0, argv, trap_reason)) {
        TransitionToErrorCard(trap_reason);
    }
    error.clear();
    return true;
}

bool MiniAppSandbox::CallMeteredExport(const char* export_name,
                                       uint32_t argc,
                                       uint32_t* argv,
                                       std::string& trap_reason) {
    if (state_ != MiniAppSandboxState::kRunning || module_inst_ == nullptr ||
        exec_env_ == nullptr) {
        trap_reason = "sandbox_not_running";
        return false;
    }
    if (escape_requested_.load(std::memory_order_acquire)) {
        trap_reason = "terminated by user";
        return false;
    }

    wasm_function_inst_t fn = wasm_runtime_lookup_function(module_inst_, export_name);
    if (fn == nullptr) {
        trap_reason = std::string("missing_export:") + export_name;
        return false;
    }

    ScopedActiveMiniAppLedger active_ledger(&ledger_);
    wasm_runtime_clear_exception(module_inst_);
    wasm_runtime_set_instruction_count_limit(
        exec_env_, static_cast<int>(manifest_.instruction_budget));
    const bool ok = wasm_runtime_call_wasm(exec_env_, fn, argc, argv);
    wasm_runtime_set_instruction_count_limit(exec_env_, -1);

    if (!ok) {
        const char* exc = wasm_runtime_get_exception(module_inst_);
        trap_reason = (exc != nullptr && exc[0] != '\0') ? exc : "wasm_execution_trapped";
        return false;
    }
    if (broker_ != nullptr && broker_->quota_exhausted()) {
        trap_reason = "psram quota exhausted";
        return false;
    }
    if (escape_requested_.load(std::memory_order_acquire)) {
        trap_reason = "terminated by user";
        return false;
    }
    return true;
}

bool MiniAppSandbox::DispatchEvent(int32_t widget_id, int32_t event_code) {
    if (state_ != MiniAppSandboxState::kRunning || paused_ || !inspection_.has_on_event) {
        return false;
    }
    uint32_t argv[2] = {static_cast<uint32_t>(widget_id), static_cast<uint32_t>(event_code)};
    std::string trap_reason;
    if (!CallMeteredExport("on_event", 2, argv, trap_reason)) {
        TransitionToErrorCard(trap_reason);
        return false;
    }
    return true;
}

bool MiniAppSandbox::DispatchTick(uint32_t now_ms) {
    if (state_ != MiniAppSandboxState::kRunning || paused_ || !inspection_.has_on_tick) {
        return false;
    }
    uint32_t argv[1] = {now_ms};
    std::string trap_reason;
    if (!CallMeteredExport("on_tick", 1, argv, trap_reason)) {
        TransitionToErrorCard(trap_reason);
        return false;
    }
    return true;
}

void MiniAppSandbox::SetPaused(bool paused) {
    paused_ = paused;
}

void MiniAppSandbox::RequestEscapeTerminate() {
    escape_requested_.store(true, std::memory_order_release);
    std::lock_guard<std::mutex> lock(instance_mutex_);
    if (exec_env_ != nullptr) {
        wasm_runtime_terminate_exec_env(exec_env_);
    }
}

void MiniAppSandbox::ErrorCardHomeClicked(lv_event_t* event) {
    auto* self = static_cast<MiniAppSandbox*>(lv_event_get_user_data(event));
    if (self != nullptr && self->on_error_card_return_home_) {
        auto callback = self->on_error_card_return_home_;
        callback();
    }
}

void MiniAppSandbox::ReleaseWamrInstanceOnly() {
    if (broker_ != nullptr) {
        broker_->ClearWidgets();
        broker_.reset();
    }
    if (sandbox_root_ != nullptr) {
        lv_obj_delete(sandbox_root_);
        sandbox_root_ = nullptr;
    }

    wasm_module_inst_t inst_to_free = nullptr;
    wasm_exec_env_t env_to_free = nullptr;
    {
        std::lock_guard<std::mutex> lock(instance_mutex_);
        inst_to_free = module_inst_;
        env_to_free = exec_env_;
        module_inst_ = nullptr;
        exec_env_ = nullptr;
    }

    {
        ScopedActiveMiniAppLedger active_ledger(&ledger_);
        if (env_to_free != nullptr) {
            wasm_runtime_destroy_exec_env(env_to_free);
        }
        if (inst_to_free != nullptr) {
            wasm_runtime_deinstantiate(inst_to_free);
        }
        if (module_ != nullptr) {
            wasm_runtime_unload(module_);
            module_ = nullptr;
        }
    }
    if (loaded_wasm_buf_ != nullptr) {
        ledger_.Free(loaded_wasm_buf_);
        loaded_wasm_buf_ = nullptr;
    }
    ledger_.ForceReleaseAll();
    if (wamr_acquired_) {
        ReleaseMiniAppWamrRuntime();
        wamr_acquired_ = false;
    }
}

void MiniAppSandbox::TransitionToErrorCard(std::string_view trap_reason) {
    last_trap_reason_.assign(trap_reason.begin(), trap_reason.end());
    ESP_LOGW(TAG, "MiniApp '%s' trapped: %s",
             manifest_.app_id.c_str(), last_trap_reason_.c_str());

    ReleaseWamrInstanceOnly();
    state_ = MiniAppSandboxState::kTrapped;

    if (host_container_ == nullptr) {
        return;
    }
    if (error_card_ != nullptr) {
        lv_obj_delete(error_card_);
        error_card_ = nullptr;
    }

    error_card_ = lv_obj_create(host_container_);
    lv_obj_set_size(error_card_, lv_pct(92), lv_pct(84));
    lv_obj_center(error_card_);

    lv_obj_t* title = lv_label_create(error_card_);
    lv_label_set_text(title, "MiniApp Stopped");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 6);

    error_reason_label_ = lv_label_create(error_card_);
    std::string detail = "Reason: " + last_trap_reason_;
    lv_label_set_text(error_reason_label_, detail.c_str());
    lv_obj_set_width(error_reason_label_, lv_pct(90));
    lv_label_set_long_mode(error_reason_label_, LV_LABEL_LONG_WRAP);
    lv_obj_align(error_reason_label_, LV_ALIGN_CENTER, 0, -6);

    lv_obj_t* home_btn = lv_button_create(error_card_);
    lv_obj_set_size(home_btn, 128, 32);
    lv_obj_align(home_btn, LV_ALIGN_BOTTOM_MID, 0, -4);
    lv_obj_add_event_cb(home_btn, ErrorCardHomeClicked, LV_EVENT_CLICKED, this);
    lv_obj_t* btn_lbl = lv_label_create(home_btn);
    lv_label_set_text(btn_lbl, "Return Home");
    lv_obj_center(btn_lbl);
}

void MiniAppSandbox::Shutdown() {
    escape_requested_.store(true, std::memory_order_release);
    ReleaseWamrInstanceOnly();
    if (error_card_ != nullptr) {
        lv_obj_delete(error_card_);
        error_card_ = nullptr;
        error_reason_label_ = nullptr;
    }
    host_container_ = nullptr;
    paused_ = false;
    state_ = MiniAppSandboxState::kStopped;
}

lv_obj_t* MiniAppSandbox::FindGuestWidgetForTesting(int32_t widget_id) const {
    return broker_ != nullptr ? broker_->FindWidgetForTesting(widget_id) : nullptr;
}

}  // namespace rodakos
