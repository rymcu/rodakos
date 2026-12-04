#include "apps/settings/settings_app.h"
#include "apps/settings/settings_app_internal.h"

#include "phone_ui/phone_fonts.h"
#include "phone_ui/phone_ui.h"
#include "phone_os/phone_app_context.h"
#include "phone_os/phone_services.h"
#include "phone_os/web_file_system_service.h"
#include "rodakos_adapters/file_service.h"
#include "usb_msc_mode.h"

#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <memory>
#include <new>
#include <utility>

namespace {
constexpr const char* TAG = "SettingsUsbDisk";
// Long enough for the user to read the hint page.
constexpr uint32_t kRestartDelayMs = 1500;
// Upper bound for an in-flight web upload to finish its current file.
constexpr int kUploadDrainPolls = 50;

// The card mounts on demand, so the dialog mounts it on a worker (card I/O) and reports back.
// The worker outlives any one Settings instance: leaving and reopening Settings must not start a
// second 4 KiB internal-stack probe, and a late result may only reach the dialog that waits for
// it. Generations are global, so a new SettingsApp at a reused address never matches an old one.
struct UsbSdProbeSlot {
    SemaphoreHandle_t mutex;
    bool worker_running;
    uint32_t last_generation;
    // Generation of the open dialog still waiting for a sample; 0 when no dialog waits.
    uint32_t wanted;
    rodakos::FileService* files;
    PhoneUi* ui;
    std::shared_ptr<SettingsCloudRefreshGuard> owner;
    uint32_t result_generation;
    bool result_ready;
};

EXT_RAM_BSS_ATTR UsbSdProbeSlot g_usb_probe;

class UsbSdProbeLock {
public:
    UsbSdProbeLock() { xSemaphoreTake(g_usb_probe.mutex, portMAX_DELAY); }
    ~UsbSdProbeLock() { xSemaphoreGive(g_usb_probe.mutex); }
    UsbSdProbeLock(const UsbSdProbeLock&) = delete;
    UsbSdProbeLock& operator=(const UsbSdProbeLock&) = delete;
};

struct UsbSdProbeStart {
    uint32_t generation = 0;
    bool spawn_worker = false;
};

// LVGL thread only, so the lazily created mutex exists before any worker can read it. Only tasks
// take it, never an ISR or cache-disabled code, so it lives in PSRAM like the slot.
bool BeginUsbSdProbe(std::shared_ptr<SettingsCloudRefreshGuard> owner, rodakos::FileService* files,
                     PhoneUi* ui, UsbSdProbeStart& start) {
    if (g_usb_probe.mutex == nullptr) {
        g_usb_probe.mutex = xSemaphoreCreateMutexWithCaps(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (g_usb_probe.mutex == nullptr) return false;
    UsbSdProbeLock lock;
    uint32_t generation = g_usb_probe.last_generation + 1;
    if (generation == 0) generation = 1;
    g_usb_probe.last_generation = generation;
    g_usb_probe.wanted = generation;
    g_usb_probe.files = files;
    g_usb_probe.ui = ui;
    // The previous owner is released by the caller's copy after the lock is dropped.
    std::swap(g_usb_probe.owner, owner);
    start.generation = generation;
    start.spawn_worker = !g_usb_probe.worker_running;
    g_usb_probe.worker_running = true;
    return true;
}

void CancelUsbSdProbe(uint32_t generation, bool worker_not_started) {
    if (g_usb_probe.mutex == nullptr || generation == 0) return;
    std::shared_ptr<SettingsCloudRefreshGuard> released;
    UsbSdProbeLock lock;
    if (worker_not_started) g_usb_probe.worker_running = false;
    if (g_usb_probe.wanted != generation) return;
    g_usb_probe.wanted = 0;
    std::swap(g_usb_probe.owner, released);
}

bool TakeUsbSdProbe(uint32_t& generation, rodakos::FileService*& files, PhoneUi*& ui) {
    UsbSdProbeLock lock;
    if (g_usb_probe.wanted == 0) {
        g_usb_probe.worker_running = false;
        return false;
    }
    generation = g_usb_probe.wanted;
    files = g_usb_probe.files;
    ui = g_usb_probe.ui;
    return true;
}

// False when the dialog that asked was cancelled or replaced while the card was being probed.
bool PublishUsbSdProbe(uint32_t generation, bool ready) {
    UsbSdProbeLock lock;
    if (g_usb_probe.wanted != generation) return false;
    g_usb_probe.wanted = 0;
    g_usb_probe.result_generation = generation;
    g_usb_probe.result_ready = ready;
    return true;
}

void ReleaseUndeliveredUsbSdProbe() {
    std::shared_ptr<SettingsCloudRefreshGuard> released;
    UsbSdProbeLock lock;
    if (g_usb_probe.wanted == 0) std::swap(g_usb_probe.owner, released);
}

void UsbSdProbeDelivered(void*) {
    std::shared_ptr<SettingsCloudRefreshGuard> owner;
    uint32_t generation = 0;
    bool ready = false;
    {
        UsbSdProbeLock lock;
        // A dialog opened after this result was published keeps the slot's owner for its own probe.
        if (g_usb_probe.wanted == 0) std::swap(g_usb_probe.owner, owner);
        else owner = g_usb_probe.owner;
        generation = g_usb_probe.result_generation;
        ready = g_usb_probe.result_ready;
    }
    SettingsApp* app = owner ? owner->app.load() : nullptr;
    if (app != nullptr) app->OnUsbDiskSdProbed(generation, ready);
}

void RunUsbSdProbes() {
    uint32_t generation = 0;
    rodakos::FileService* files = nullptr;
    PhoneUi* ui = nullptr;
    while (TakeUsbSdProbe(generation, files, ui)) {
        const bool ready = files != nullptr && (files->IsMounted() || files->Init());
        // A stale sample is dropped and the loop samples again for the newest waiting dialog.
        if (!PublishUsbSdProbe(generation, ready)) continue;
        bool queued = false;
        if (ui != nullptr) {
            PhoneUiLock lock(*ui);
            queued = lock.locked() && lv_async_call(UsbSdProbeDelivered, nullptr) == LV_RESULT_OK;
        }
        // As before, a lost result leaves that dialog checking; cancelling and reopening retries.
        if (!queued) {
            ESP_LOGW(TAG, "SD probe result was not delivered");
            ReleaseUndeliveredUsbSdProbe();
        }
    }
}

void UsbSdProbeTask(void*) {
    RunUsbSdProbes();
    vTaskDelete(nullptr);
}

struct UsbRestartArgs {
    rodakos::WebFileSystemService* web_files = nullptr;
};

// Owned by the system, not by Settings: once the boot request is written, leaving Settings must
// not cancel the restart, or the next ordinary boot would unexpectedly enter USB disk mode.
void UsbRestartTask(void* arg) {
    auto* args = static_cast<UsbRestartArgs*>(arg);
    if (args->web_files != nullptr && args->web_files->IsRunning()) {
        for (int poll = 0; poll < kUploadDrainPolls && args->web_files->GetState().busy; ++poll) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        // httpd_stop waits for in-flight handlers, so the current file is closed before reboot.
        args->web_files->Stop();
    }
    delete args;
    vTaskDelay(pdMS_TO_TICKS(kRestartDelayMs));
    esp_restart();
}
}  // namespace

using namespace rodakos_settings;
void SettingsApp::ShowUsbDiskDialog() {
    if (usb_disk_dialog_ != nullptr) {
        return;
    }

    const SettingDialog dialog = CreateSettingDialog(212);
    usb_disk_dialog_ = dialog.layer;
    auto* dialog_box = dialog.box;

    auto* files = context_ != nullptr ? context_->services().file_service() : nullptr;
    auto* web_files = context_ != nullptr ? context_->services().web_files() : nullptr;
    const bool web_running = web_files != nullptr && web_files->IsRunning();
    usb_disk_sd_ready_ = false;

    CreateDialogTitle(dialog_box, "进入 USB 磁盘模式？");
    CreateDialogMessage(dialog_box, "设备会重启，把 SD 卡作为 U 盘给电脑使用。", 28);
    usb_disk_sd_label_ = CreateDialogMessage(dialog_box, "正在检查 SD 卡…", 50);

    lv_coord_t hint_y = 68;
    if (web_running) {
        auto* web_line = CreateDialogMessage(dialog_box, "网页传文件运行中，会等当前文件写完后关闭", hint_y);
        lv_obj_set_style_text_color(web_line, rodakos_theme_warning(), 0);
        hint_y += 18;
    }
    CreateDialogMessage(dialog_box, "用完在电脑上安全弹出，再长按 IO10 键回到正常模式。", hint_y);

    auto* enter_btn = CreateDialogButtons(dialog_box, "重启进入", SettingButtonStyle::kPrimary,
        [](lv_event_t* e) {
            static_cast<SettingsApp*>(lv_event_get_user_data(e))->CloseUsbDiskDialog();
        },
        [](lv_event_t* e) {
            static_cast<SettingsApp*>(lv_event_get_user_data(e))->EnterUsbDiskMode();
        },
        this);
    lv_obj_add_state(enter_btn, LV_STATE_DISABLED);
    usb_disk_enter_button_ = enter_btn;

    UsbSdProbeStart start;
    if (cloud_refresh_guard_ && BeginUsbSdProbe(cloud_refresh_guard_, files, ui_, start)) {
        usb_disk_probe_generation_ = start.generation;
        if (!start.spawn_worker ||
            xTaskCreate(UsbSdProbeTask, "usb_sd_probe", 4096, nullptr, 3, nullptr) == pdPASS) {
            return;
        }
        CancelUsbSdProbe(start.generation, true);
    }
    usb_disk_probe_generation_ = 0;
    ShowUsbDiskSdState(false);
}

void SettingsApp::CloseUsbDiskDialog() {
    CancelUsbSdProbe(usb_disk_probe_generation_, false);
    usb_disk_probe_generation_ = 0;
    if (usb_disk_dialog_ != nullptr && lv_obj_is_valid(usb_disk_dialog_)) {
        lv_obj_delete(usb_disk_dialog_);
    }
    usb_disk_dialog_ = nullptr;
    usb_disk_sd_label_ = nullptr;
    usb_disk_enter_button_ = nullptr;
}

void SettingsApp::OnUsbDiskSdProbed(uint32_t generation, bool ready) {
    if (generation == 0 || generation != usb_disk_probe_generation_ || usb_disk_dialog_ == nullptr) {
        return;
    }
    usb_disk_probe_generation_ = 0;
    ShowUsbDiskSdState(ready);
}

void SettingsApp::ShowUsbDiskSdState(bool ready) {
    usb_disk_sd_ready_ = ready;
    if (usb_disk_sd_label_ == nullptr) return;
    lv_label_set_text(usb_disk_sd_label_, ready ? "SD 卡：已插入" : "未检测到 SD 卡，无法进入");
    lv_obj_set_style_text_color(usb_disk_sd_label_,
                                ready ? rodakos_theme_success() : rodakos_theme_error(), 0);
    if (usb_disk_enter_button_ != nullptr) {
        if (ready) lv_obj_clear_state(usb_disk_enter_button_, LV_STATE_DISABLED);
        else lv_obj_add_state(usb_disk_enter_button_, LV_STATE_DISABLED);
    }
}

void SettingsApp::EnterUsbDiskMode() {
    if (!usb_disk_sd_ready_) {
        ui_->ShowToastUnlocked("未检测到 SD 卡");
        return;
    }
    if (!RequestUsbMscModeOnNextBoot()) {
        ui_->ShowToastUnlocked("无法进入 USB 磁盘模式，请重试");
        return;
    }

    CloseUsbDiskDialog();
    ShowUsbDiskEnablePage();
}

void SettingsApp::ShowUsbDiskEnablePage() {
    if (usb_disk_hint_page_ != nullptr) {
        return;
    }

    usb_disk_hint_page_ = lv_obj_create(lv_scr_act());
    lv_obj_remove_style_all(usb_disk_hint_page_);
    lv_obj_set_size(usb_disk_hint_page_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(usb_disk_hint_page_, rodakos_theme_bg_primary(), 0);
    lv_obj_set_style_bg_opa(usb_disk_hint_page_, LV_OPA_COVER, 0);
    lv_obj_clear_flag(usb_disk_hint_page_, LV_OBJ_FLAG_SCROLLABLE);

    auto* title = lv_label_create(usb_disk_hint_page_);
    lv_label_set_text(title, "USB 磁盘模式");
    lv_obj_set_style_text_font(title, &phone_font_18, 0);
    lv_obj_set_style_text_color(title, rodakos_theme_text_primary(), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 18);

    auto* icon = lv_label_create(usb_disk_hint_page_);
    lv_label_set_text(icon, ICON_STORAGE);
    lv_obj_set_style_text_font(icon, PhoneIconFontLarge(), 0);
    lv_obj_set_style_text_color(icon, rodakos_theme_primary(), 0);
    lv_obj_align(icon, LV_ALIGN_TOP_MID, 0, 52);

    auto* message = lv_label_create(usb_disk_hint_page_);
    lv_label_set_text(message,
                      "SD 卡将作为 U 盘出现在电脑上。\n"
                      "此模式下触摸屏不可用。\n\n"
                      "回到正常模式：\n"
                      "1. 在电脑上安全弹出\n"
                      "2. 长按 IO10 键，或按复位键");
    lv_obj_set_width(message, 286);
    lv_label_set_long_mode(message, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(message, &phone_font_12, 0);
    lv_obj_set_style_text_color(message, rodakos_theme_text_secondary(), 0);
    lv_obj_set_style_text_align(message, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(message, LV_ALIGN_TOP_MID, 0, 92);

    auto* footer = lv_label_create(usb_disk_hint_page_);
    lv_label_set_text(footer, "正在重启…");
    lv_obj_set_style_text_font(footer, &phone_font_12, 0);
    lv_obj_set_style_text_color(footer, rodakos_theme_primary(), 0);
    lv_obj_align(footer, LV_ALIGN_BOTTOM_MID, 0, -10);

    lv_obj_move_foreground(usb_disk_hint_page_);
    lv_refr_now(nullptr);

    auto* args = new (std::nothrow) UsbRestartArgs;
    if (args != nullptr) {
        args->web_files = context_ != nullptr ? context_->services().web_files() : nullptr;
        if (xTaskCreate(UsbRestartTask, "usb_restart", 4096, args, 5, nullptr) == pdPASS) return;
        delete args;
    }
    // No task: restart now rather than leave the boot request armed for a later ordinary boot.
    ESP_LOGE(TAG, "Cannot start USB restart task; restarting immediately");
    esp_restart();
}
