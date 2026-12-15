#include "apps/settings/settings_app.h"
#include "apps/settings/settings_app_internal.h"

#include "factory_reset.h"
#include "phone_os/button_binding_service.h"
#include "phone_os/device_cloud_config.h"
#include "phone_os/device_pairing_policy.h"
#include "phone_os/phone_app_context.h"
#include "phone_os/phone_services.h"
#if RODAKOS_SETTINGS_WEB_FILES
#include "phone_os/web_file_system_service.h"
#endif
#include "phone_ui/phone_fonts.h"
#include "phone_ui/phone_ui.h"
#include "rodakos_adapters/wifi_adapter.h"

#include <esp_log.h>
#include <esp_lvgl_port.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <memory>
#include <new>

// Factory reset: confirm dialog -> hold the IO10 key -> best-effort server unbind -> request the
// next-boot NVS erase -> restart. The hold page lives in Settings; once the key is accepted the
// work belongs to the system, so leaving Settings can no longer cancel it.
namespace {

using namespace rodakos_settings;

constexpr const char* TAG = "SettingsFactoryReset";
constexpr const char* kConfirmButtonId = "io10_key_button";
#if RODAKOS_SETTINGS_WEB_FILES
constexpr uint32_t kUploadDrainPolls = 50;
#endif
constexpr uint32_t kRestartDelayMs = 1500;
// Remote control can open the hold page. A short window keeps a later, unrelated IO10 long press
// (its default action is Lock) from confirming a reset the person at the device never saw.
constexpr uint32_t kHoldWindowMs = 30000;

// Created on lv_layer_sys() so it outlives the Settings app and stays above the lock screen and
// Control Center on lv_layer_top(). Nothing deletes it: the task below always ends in esp_restart().
struct FactoryResetProgress {
    lv_obj_t* layer = nullptr;
    lv_obj_t* status = nullptr;
};

FactoryResetProgress g_progress;

struct FactoryResetArgs {
    rodakos::DeviceCloudConfigService* device_cloud = nullptr;
#if RODAKOS_SETTINGS_WEB_FILES
    rodakos::WebFileSystemService* web_files = nullptr;
#endif
    bool network_up = false;
};

struct ProgressText {
    const char* text = nullptr;
    bool warning = false;
};

void ApplyProgressText(void* user_data) {
    auto* update = static_cast<ProgressText*>(user_data);
    if (g_progress.status != nullptr && lv_obj_is_valid(g_progress.status)) {
        lv_label_set_text(g_progress.status, update->text);
        lv_obj_set_style_text_color(g_progress.status,
                                    update->warning ? rodakos_theme_warning() : rodakos_theme_primary(), 0);
    }
    delete update;
}

void PostProgress(const char* text, bool warning = false) {
    auto* update = new (std::nothrow) ProgressText{text, warning};
    if (update == nullptr) return;
    bool queued = false;
    if (lvgl_port_lock(1000)) {
        queued = lv_async_call(ApplyProgressText, update) == LV_RESULT_OK;
        lvgl_port_unlock();
    }
    if (!queued) delete update;
}

// Unbind failure is not fatal: a server that is gone (or a device pinned to one) must still be
// recoverable. The user then removes the stale record on the server side.
bool TryServerUnbind(rodakos::DeviceCloudConfigService& device_cloud, bool network_up) {
    auto config = std::unique_ptr<rodakos::DeviceCloudConfig>(new (std::nothrow) rodakos::DeviceCloudConfig);
    if (config == nullptr) return false;
    device_cloud.Load(*config);
    const auto action = rodakos::GetDeviceUnbindRecoveryAction(
        config->unbind_pending, config->unbind_server_acknowledged,
        !config->aiot_access_token.empty());
    if (action == rodakos::DeviceUnbindRecoveryAction::kAlreadyClean) return true;
    if (config->server_trust_error) return false;
    if (action == rodakos::DeviceUnbindRecoveryAction::kRequestServer && !network_up) return false;
    if (action == rodakos::DeviceUnbindRecoveryAction::kRequestServer) {
        PostProgress("正在通知服务器解除绑定…");
    }
    const bool ok = device_cloud.Unbind(*config);
    if (!ok) {
        ESP_LOGW(TAG, "Server unbind before factory reset failed: %s",
                 device_cloud.last_error().c_str());
    }
    return ok;
}

void FactoryResetTask(void* arg) {
    std::unique_ptr<FactoryResetArgs> args(static_cast<FactoryResetArgs*>(arg));
#if RODAKOS_SETTINGS_WEB_FILES
    if (args->web_files != nullptr && args->web_files->IsRunning()) {
        for (uint32_t poll = 0; poll < kUploadDrainPolls && args->web_files->GetState().busy; ++poll) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        args->web_files->Stop();
    }
#endif

    const bool unbound = args->device_cloud == nullptr ||
                         TryServerUnbind(*args->device_cloud, args->network_up);

    if (!RequestFactoryResetOnNextBoot()) {
        // Without the request the restart would boot the old data; restarting anyway lets the
        // user retry from a clean state rather than leave a half-stopped system.
        PostProgress("无法写入恢复请求，设备将重启，请重试", true);
        vTaskDelay(pdMS_TO_TICKS(3000));
        esp_restart();
    }

    PostProgress(unbound ? "正在重启并清除数据…"
                         : "未能通知服务器，请在服务端删除本设备。正在重启…",
                 !unbound);
    vTaskDelay(pdMS_TO_TICKS(unbound ? kRestartDelayMs : 4000));
    ESP_LOGW(TAG, "Restarting for factory reset");
    esp_restart();
}

void ShowProgressOverlay() {
    g_progress.layer = lv_obj_create(lv_layer_sys());
    lv_obj_remove_style_all(g_progress.layer);
    lv_obj_set_size(g_progress.layer, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(g_progress.layer, rodakos_theme_bg_primary(), 0);
    lv_obj_set_style_bg_opa(g_progress.layer, LV_OPA_COVER, 0);
    lv_obj_clear_flag(g_progress.layer, LV_OBJ_FLAG_SCROLLABLE);
    // Swallow every tap: nothing underneath may run while the reset is in progress.
    lv_obj_add_flag(g_progress.layer, LV_OBJ_FLAG_CLICKABLE);

    auto* title = lv_label_create(g_progress.layer);
    lv_label_set_text(title, "恢复出厂设置");
    lv_obj_set_style_text_font(title, &phone_font_18, 0);
    lv_obj_set_style_text_color(title, rodakos_theme_text_primary(), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 40);

    auto* icon = lv_label_create(g_progress.layer);
    lv_label_set_text(icon, ICON_REFRESH);
    lv_obj_set_style_text_font(icon, PhoneIconFontLarge(), 0);
    lv_obj_set_style_text_color(icon, rodakos_theme_primary(), 0);
    lv_obj_align(icon, LV_ALIGN_TOP_MID, 0, 80);

    g_progress.status = lv_label_create(g_progress.layer);
    lv_label_set_text(g_progress.status, "正在准备…");
    lv_obj_set_width(g_progress.status, 280);
    lv_label_set_long_mode(g_progress.status, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(g_progress.status, &phone_font_12, 0);
    lv_obj_set_style_text_color(g_progress.status, rodakos_theme_primary(), 0);
    lv_obj_set_style_text_align(g_progress.status, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(g_progress.status, LV_ALIGN_TOP_MID, 0, 130);

    lv_obj_move_foreground(g_progress.layer);
    lv_refr_now(nullptr);
}

}  // namespace

using namespace rodakos_settings;

void SettingsApp::ShowFactoryResetDialog() {
    if (factory_reset_dialog_ != nullptr) return;
    auto* buttons = context_ != nullptr ? context_->services().buttons() : nullptr;
    if (buttons == nullptr || buttons->GetButton(kConfirmButtonId) == nullptr) {
        // The physical confirmation is the guard against remote control; never fall back to a tap.
        ui_->ShowToastUnlocked("本机缺少 IO10 键，无法恢复出厂设置");
        return;
    }

    const SettingDialog dialog = CreateSettingDialog(212);
    factory_reset_dialog_ = dialog.layer;
    auto* box = dialog.box;
    CreateDialogTitle(box, "恢复出厂设置？");
    auto* erase = CreateDialogMessage(box,
        "将清除 Wi-Fi、服务器绑定与证书、桌面布局、主题和其他所有设置，设备会重启。", 28);
    lv_obj_set_style_text_color(erase, rodakos_theme_error(), 0);
    CreateDialogMessage(box, "固件和 SD 卡中的文件不受影响。", 78);
    CreateDialogMessage(box, "下一步需要长按设备上的 IO10 键确认。", 98);
    CreateDialogButtons(box, "继续", SettingButtonStyle::kDanger,
        [](lv_event_t* e) {
            static_cast<SettingsApp*>(lv_event_get_user_data(e))->CloseFactoryResetDialog();
        },
        [](lv_event_t* e) {
            auto* self = static_cast<SettingsApp*>(lv_event_get_user_data(e));
            self->CloseFactoryResetDialog();
            self->ShowFactoryResetHoldPage();
        },
        this);
}

void SettingsApp::CloseFactoryResetDialog() {
    if (factory_reset_dialog_ != nullptr && lv_obj_is_valid(factory_reset_dialog_)) {
        lv_obj_delete(factory_reset_dialog_);
    }
    factory_reset_dialog_ = nullptr;
}

void SettingsApp::ShowFactoryResetHoldPage() {
    if (factory_reset_hold_page_ != nullptr) return;
    auto* buttons = context_ != nullptr ? context_->services().buttons() : nullptr;
    if (buttons == nullptr) return;

    auto guard = cloud_refresh_guard_;
    const bool armed = buttons->ArmHoldConfirmation(kConfirmButtonId, [guard]() {
        SettingsApp* app = guard ? guard->app.load() : nullptr;
        if (app != nullptr) app->StartFactoryReset();
    });
    if (!armed) {
        ui_->ShowToastUnlocked("无法等待按键确认，请重试");
        return;
    }

    const SettingDialog dialog = CreateSettingDialog(180);
    factory_reset_hold_page_ = dialog.layer;
    auto* box = dialog.box;
    CreateDialogTitle(box, "长按 IO10 键确认");
    CreateDialogMessage(box, "在设备上按住 IO10 键约 2 秒，开始恢复出厂设置。30 秒内未确认将自动取消。", 28);
    auto* remote = CreateDialogMessage(box, "此步骤只能在设备上完成，远程操作无效。", 66);
    lv_obj_set_style_text_color(remote, rodakos_theme_warning(), 0);

    auto* cancel = CreateSettingButton(box, "取消", SettingButtonStyle::kSecondary,
                                       kDialogContentWidth, kDialogButtonHeight);
    lv_obj_align(cancel, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_add_event_cb(cancel, [](lv_event_t* e) {
        static_cast<SettingsApp*>(lv_event_get_user_data(e))->CloseFactoryResetHoldPage();
    }, LV_EVENT_CLICKED, this);

    factory_reset_hold_timer_ = lv_timer_create([](lv_timer_t* timer) {
        auto* self = static_cast<SettingsApp*>(lv_timer_get_user_data(timer));
        self->CloseFactoryResetHoldPage();
        if (self->ui_ != nullptr) self->ui_->ShowToastUnlocked("已超时，未恢复出厂设置");
    }, kHoldWindowMs, this);
    lv_timer_set_repeat_count(factory_reset_hold_timer_, 1);
    lv_timer_set_auto_delete(factory_reset_hold_timer_, false);
}

void SettingsApp::CloseFactoryResetHoldPage() {
    if (factory_reset_hold_timer_ != nullptr) {
        lv_timer_delete(factory_reset_hold_timer_);
        factory_reset_hold_timer_ = nullptr;
    }
    auto* buttons = context_ != nullptr ? context_->services().buttons() : nullptr;
    if (factory_reset_hold_page_ != nullptr && buttons != nullptr) {
        buttons->DisarmHoldConfirmation();
    }
    if (factory_reset_hold_page_ != nullptr && lv_obj_is_valid(factory_reset_hold_page_)) {
        lv_obj_delete(factory_reset_hold_page_);
    }
    factory_reset_hold_page_ = nullptr;
}

void SettingsApp::StartFactoryReset() {
    // Reached only from the IO10 hold callback, on the LVGL thread.
    if (factory_reset_hold_page_ == nullptr || context_ == nullptr) return;
    if (factory_reset_hold_timer_ != nullptr) {
        lv_timer_delete(factory_reset_hold_timer_);
        factory_reset_hold_timer_ = nullptr;
    }
    if (lv_obj_is_valid(factory_reset_hold_page_)) lv_obj_delete(factory_reset_hold_page_);
    factory_reset_hold_page_ = nullptr;

    auto& services = context_->services();
    auto* args = new (std::nothrow) FactoryResetArgs;
    if (args != nullptr) {
        args->device_cloud = services.device_cloud();
#if RODAKOS_SETTINGS_WEB_FILES
        args->web_files = services.web_files();
#endif
        auto* wifi = services.wifi();
        args->network_up = wifi != nullptr && wifi->GetStatus() == WiFiStatus::kConnected;
    }
    ShowProgressOverlay();
    if (args != nullptr &&
        xTaskCreate(FactoryResetTask, "factory_reset", 6144, args, 5, nullptr) == pdPASS) {
        return;
    }
    delete args;
    // No worker: request the erase directly, skipping the unbind, rather than strand the overlay.
    ESP_LOGE(TAG, "Cannot start factory reset task; resetting without server unbind");
    const bool requested = RequestFactoryResetOnNextBoot();
    ESP_LOGW(TAG, "Factory reset request %s; restarting", requested ? "stored" : "failed");
    esp_restart();
}
