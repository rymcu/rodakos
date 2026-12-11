#pragma once

#include "phone_os/phone_app.h"
#include "rodakos_adapters/file_service.h"

#include <cstdint>

#include <lvgl.h>

class PhoneAppContext;
class PhoneAppRegistry;
class PhoneUi;

namespace rodakos {
class AudioFocusService;
class AudioOutputService;
class AudioService;
class BatteryStateProvider;
class ButtonBindingService;
class CameraService;
class MotionService;
class MusicPlayerService;
class VoiceAssistantService;
class VoiceWakeService;
class WebFileSystemService;
}  // namespace rodakos

// 关于本机: grouped list (identity, resources, network & power, services, firmware) with a
// per-service detail page. See .codex-temp/design/system-info-ui.html for the layout.
class SystemInfoApp final : public PhoneApp {
public:
    // Rows of the 系统服务 group, plus the 开发信息 row under 固件; each opens a detail page.
    enum class Service : uint8_t {
        kCamera,
        kAudio,
        kWake,
        kAssistant,
        kMotion,
        kButtons,
        kWebFiles,
        kDeveloper,
        kCount,
    };

    bool OnCreate(PhoneAppContext& context) override;
    void OnResume() override {}
    void OnPause() override {}
    void OnDestroy() override;
    bool OnBackRequested() override;
    bool OnThemeChanged(PhoneAppContext& context) override;

    void Refresh();
    // LVGL thread: the card sample for |generation| from the shared storage probe worker.
    void OnStorageProbed(uint32_t generation, bool mounted, const rodakos::FileService::Capacity& capacity);
    void OpenDetail(Service service);
    void CloseDetail();

private:
    struct ResourceRow {
        lv_obj_t* value = nullptr;
        lv_obj_t* bar = nullptr;
    };
    struct ServiceRow {
        lv_obj_t* dot = nullptr;
        lv_obj_t* label = nullptr;
    };
    // Shown in a service row and at the top of its detail page.
    enum class Tone : uint8_t { kIdle, kActive, kOff, kWarning, kError };
    struct Status {
        const char* word = "—";
        Tone tone = Tone::kIdle;
    };
    static constexpr int kDetailRows = 4;

    void CreateUi();
    void CreateMainList();
    void DestroyUi();
    void ResetUiPointers();
    void BindServices(PhoneAppContext& context);
    void RefreshResources();
    void RefreshNetworkPower();
    void RefreshServices();
    void RefreshDetail();
    Status ServiceStatus(Service service);
    static void ApplyStatus(lv_obj_t* dot, lv_obj_t* label, Status status);
    void SetDetailRow(int index, const char* key, const char* value, bool error = false);
    void RequestStorageProbe(bool allow_mount);
    void NavigateBack();
    void NavigateHome();

    PhoneAppContext* context_ = nullptr;
    PhoneUi* ui_ = nullptr;
    rodakos::FileService* file_service_ = nullptr;
    // Card I/O (mount, f_getfree) runs on a worker shared by every instance; these hold the last
    // sample delivered to this one.
    bool storage_checked_ = false;
    bool storage_mounted_ = false;
    rodakos::FileService::Capacity storage_capacity_{};
    int64_t storage_updated_ms_ = 0;
    // The request this instance still waits for; 0 when none.
    uint32_t storage_probe_generation_ = 0;
    // The first check of this instance may mount the card. Every request carries it until one
    // delivers, so a failed or dropped start does not lose it, and a later check never repeats it.
    bool storage_mount_wanted_ = false;
    rodakos::AudioFocusService* audio_focus_service_ = nullptr;
    rodakos::AudioOutputService* audio_output_service_ = nullptr;
    rodakos::AudioService* audio_service_ = nullptr;
    rodakos::BatteryStateProvider* battery_ = nullptr;
    rodakos::ButtonBindingService* button_service_ = nullptr;
    rodakos::CameraService* camera_service_ = nullptr;
    rodakos::MotionService* motion_service_ = nullptr;
    rodakos::MusicPlayerService* music_player_service_ = nullptr;
    rodakos::VoiceAssistantService* voice_assistant_service_ = nullptr;
    rodakos::VoiceWakeService* voice_wake_service_ = nullptr;
    rodakos::WebFileSystemService* web_files_service_ = nullptr;

    lv_obj_t* root_ = nullptr;
    lv_obj_t* title_label_ = nullptr;
    lv_obj_t* body_ = nullptr;
    lv_timer_t* refresh_timer_ = nullptr;

    ResourceRow sram_;
    ResourceRow psram_;
    ResourceRow storage_;
    lv_obj_t* wifi_name_ = nullptr;
    lv_obj_t* wifi_detail_ = nullptr;
    lv_obj_t* battery_value_ = nullptr;
    lv_obj_t* uptime_value_ = nullptr;
    ServiceRow services_[static_cast<int>(Service::kCount)] = {};

    // Detail page: built on open, deleted on close. The main list stays alive underneath.
    Service detail_service_ = Service::kCount;
    lv_obj_t* detail_ = nullptr;
    lv_obj_t* detail_heading_ = nullptr;
    lv_obj_t* detail_dot_ = nullptr;
    lv_obj_t* detail_status_ = nullptr;
    lv_obj_t* detail_keys_[kDetailRows] = {};
    lv_obj_t* detail_values_[kDetailRows] = {};
    lv_obj_t* detail_raw_ = nullptr;
};

void RegisterSystemInfoApp(PhoneAppRegistry& registry);
