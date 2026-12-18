#include "apps/settings/settings_app.h"
#include "apps/settings/settings_app_internal.h"

#include "phone_os/device_cloud_config.h"
#include "phone_os/device_pairing_policy.h"
#include "phone_os/phone_app_context.h"
#include "phone_os/phone_navigation.h"
#include "phone_os/phone_services.h"
#include "phone_os/time_service.h"
#if RODAKOS_SETTINGS_VOICE_LIGHT
#include "phone_os/voice_status_light_service.h"
#endif
#if RODAKOS_SETTINGS_WEB_FILES
#include "phone_os/web_file_system_service.h"
#endif
#include "phone_ui/phone_fonts.h"
#include "phone_ui/phone_ui.h"
#include "rodakos_adapters/backlight_adapter.h"
#include "settings.h"

#include <esp_app_desc.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <cstring>
#include <memory>
#include <new>
#include <string>

// Settings home: grouped list on a 320x200 body. The first screen shows the 网络 and 显示 groups
// exactly (4 + 20 + 76 + 4 + 20 + 76 = 200 px); the rest scrolls.
namespace {

using namespace rodakos_settings;

constexpr lv_coord_t kValueWidth = 128;
// Rows the 显示 and 文件传输 groups get in this build; a trimmed page has no dead rows.
constexpr int kDisplayRows = 1 + (RODAKOS_SETTINGS_THEMES ? 1 : 0);
constexpr int kFileRows = (RODAKOS_SETTINGS_WEB_FILES ? 1 : 0) + (RODAKOS_SETTINGS_USB_DISK ? 1 : 0);

lv_obj_t* CreateGroup(lv_obj_t* parent, const char* label, lv_coord_t& y, int rows) {
    if (label != nullptr) CreateGroupCaption(parent, label, y);
    auto* list = CreateGroupList(parent, kGridX, y, kGridWidth, kRowHeight * rows);
    y += kRowHeight * rows + kGroupGap;
    return list;
}

// One 38 px row. Returns the row; `value_out` receives the right-aligned status label.
lv_obj_t* CreateRow(lv_obj_t* list, int index, const char* icon, const char* title,
                    bool chevron, lv_obj_t** value_out) {
    auto* row = CreateListRow(list, index, kGridWidth, kRowHeight, chevron);
    CreateSettingIcon(row, icon);
    if (title != nullptr) {
        auto* title_label = CreateSettingLabel(row, title, false);
        lv_obj_align(title_label, LV_ALIGN_LEFT_MID, 28, 0);
    }
    if (chevron) CreateRowChevron(row);
    if (value_out != nullptr) *value_out = CreateRowValue(row, kValueWidth, chevron);
    return row;
}

void StyleToggle(lv_obj_t* sw) {
    const auto checked_indicator = static_cast<lv_style_selector_t>(
        static_cast<uint32_t>(LV_PART_INDICATOR) | static_cast<uint32_t>(LV_STATE_CHECKED));
    lv_obj_set_style_bg_color(sw, rodakos_theme_primary(), checked_indicator);
    lv_obj_set_style_bg_color(sw, rodakos_theme_bg_tertiary(), LV_PART_INDICATOR);
}

// Settings is destroyed while 主题 or 关于本机 is open; remember where the list was so that
// coming back lands on the same row instead of the top.
lv_coord_t g_restore_scroll_y = -1;

#if RODAKOS_SETTINGS_THEMES || RODAKOS_SETTINGS_SYSTEM_INFO
void RememberScroll(lv_obj_t* body) {
    g_restore_scroll_y = body != nullptr ? lv_obj_get_scroll_y(body) : -1;
}
#endif

#if RODAKOS_SETTINGS_SYSTEM_INFO
void OpenSystemInfo(void* user_data) {
    auto* context = static_cast<PhoneAppContext*>(user_data);
    if (context != nullptr) context->navigation().LaunchFrom("system", "settings");
}
#endif

std::string TimeZoneLabel(const std::string& tz) {
    size_t count = 0;
    const RodakTimeZone* zones = TimeServiceTimeZones(&count);
    for (size_t index = 0; index < count; ++index) {
        if (tz == zones[index].tz) return zones[index].label;
    }
    return tz;
}

// Status for the 连接服务 row. Load() reads several NVS keys, so it never runs on the LVGL
// thread: a short worker reads it and posts the result back with lv_async_call.
struct CloudSummaryPayload {
    std::shared_ptr<SettingsCloudRefreshGuard> guard;
    rodakos::DeviceCloudConfigService* service = nullptr;
    // Lives for the whole boot, unlike the SettingsApp that started the read.
    PhoneUi* ui = nullptr;
    uint32_t request = 0;
    SettingsCloudSummary summary = SettingsCloudSummary::kUnknown;
};

// Only the request that is actually in flight may end it; anything else is a stale completion.
bool FinishCloudSummaryRequest(SettingsCloudRefreshGuard& guard, uint32_t request) {
    return guard.summary_request.compare_exchange_strong(request, 0);
}

// A frame of its own so the config is destroyed before the task deletes itself:
// vTaskDelete(nullptr) never returns, so locals of the task function are never destroyed.
SettingsCloudSummary ReadCloudSummary(rodakos::DeviceCloudConfigService& service) {
    auto config = std::unique_ptr<rodakos::DeviceCloudConfig>(new (std::nothrow) rodakos::DeviceCloudConfig);
    if (config == nullptr) return SettingsCloudSummary::kUnknown;
    service.Load(*config);
    const bool bound = config->aiot_registered && config->aiot_activated && !config->unbind_pending;
    const auto diagnostic = service.diagnostic();
    const bool pairing = config->has_pairing_request &&
        rodakos::ClassifyDevicePairingStatus(config->pairing_status) ==
            rodakos::DevicePairingStatus::kPending;
    if (config->server_trust_error || config->unbind_pending) return SettingsCloudSummary::kAttention;
    if (bound) {
        return diagnostic == rodakos::CloudDiagnosticCode::kReady ||
                       diagnostic == rodakos::CloudDiagnosticCode::kRefreshing
                   ? SettingsCloudSummary::kBound
                   : SettingsCloudSummary::kAttention;
    }
    return pairing ? SettingsCloudSummary::kPairing : SettingsCloudSummary::kUnbound;
}

void CloudSummaryDelivered(void* user_data) {
    std::unique_ptr<CloudSummaryPayload> payload(static_cast<CloudSummaryPayload*>(user_data));
    if (!FinishCloudSummaryRequest(*payload->guard, payload->request)) return;
    SettingsApp* app = payload->guard->app.load();
    if (app != nullptr) app->OnCloudSummaryReady(payload->summary);
}

bool QueueCloudSummary(CloudSummaryPayload* payload) {
    if (payload->ui == nullptr) return false;
    PhoneUiLock lock(*payload->ui);
    return lock.locked() && lv_async_call(CloudSummaryDelivered, payload) == LV_RESULT_OK;
}

void PostCloudSummary(CloudSummaryPayload* payload) {
    if (payload->service != nullptr) payload->summary = ReadCloudSummary(*payload->service);
    if (QueueCloudSummary(payload)) return;
    // A lost completion must not leave the row refresh blocked for the rest of this Settings session.
    FinishCloudSummaryRequest(*payload->guard, payload->request);
    delete payload;
}

void CloudSummaryTask(void* arg) {
    PostCloudSummary(static_cast<CloudSummaryPayload*>(arg));
    vTaskDelete(nullptr);
}

}  // namespace

using namespace rodakos_settings;

void SettingsApp::CreateMainPage() {
    Settings display_settings(kDisplayNamespace, false);
    const int brightness = display_settings.GetInt(kBrightnessKey, 75);

    lv_obj_add_flag(main_body_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(main_body_, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(main_body_, LV_SCROLLBAR_MODE_AUTO);
    // Content ends exactly at the grid; no extra space below the last group.
    lv_obj_set_style_pad_bottom(main_body_, 6, 0);

    lv_coord_t y = kGroupGap;

    // ===== 网络 =====
    auto* network = CreateGroup(main_body_, "网络", y, 2);
    auto* wifi_row = CreateRow(network, 0, ICON_WIFI, "Wi-Fi", true, &home_wifi_value_);
    lv_obj_add_event_cb(wifi_row, [](lv_event_t* e) {
        static_cast<SettingsApp*>(lv_event_get_user_data(e))->ShowPage(SettingsPage::kWiFiList);
    }, LV_EVENT_CLICKED, this);
    auto* cloud_row = CreateRow(network, 1, ICON_LINK, "连接服务", true, &home_cloud_value_);
    lv_obj_add_event_cb(cloud_row, [](lv_event_t* e) {
        static_cast<SettingsApp*>(lv_event_get_user_data(e))->ShowPage(SettingsPage::kDeviceCloud);
    }, LV_EVENT_CLICKED, this);

    // ===== 显示 =====
    auto* display = CreateGroup(main_body_, "显示", y, kDisplayRows);
    auto* brightness_row = CreateRow(display, 0, ICON_BRIGHTNESS, nullptr, false, nullptr);
    brightness_label_ = CreateSettingLabel(brightness_row, "", true);
    lv_obj_set_width(brightness_label_, 40);
    lv_obj_set_style_text_align(brightness_label_, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_font(brightness_label_, &phone_font_12, 0);
    lv_obj_align(brightness_label_, LV_ALIGN_RIGHT_MID, 0, 0);
    UpdateBrightnessLabel(brightness_label_, brightness);

    brightness_slider_ = lv_slider_create(brightness_row);
    // The row spans 276 px of content: icon (28) + slider + gap (10) + value (40).
    lv_obj_set_size(brightness_slider_, 192, 6);
    lv_obj_align(brightness_slider_, LV_ALIGN_LEFT_MID, 32, 0);
    // A taller hit area than the 6 px bar, so a horizontal drag wins over list scrolling.
    lv_obj_set_ext_click_area(brightness_slider_, 14);
    lv_obj_add_flag(brightness_slider_, LV_OBJ_FLAG_SCROLL_CHAIN_HOR);
    lv_obj_clear_flag(brightness_slider_, LV_OBJ_FLAG_SCROLL_CHAIN_VER);
    lv_slider_set_range(brightness_slider_, 5, 100);
    lv_slider_set_value(brightness_slider_, brightness, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(brightness_slider_, rodakos_theme_primary(), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(brightness_slider_, rodakos_theme_primary(), LV_PART_KNOB);
    lv_obj_set_style_pad_all(brightness_slider_, 5, LV_PART_KNOB);
    lv_obj_set_style_bg_color(brightness_slider_, rodakos_theme_bg_tertiary(), LV_PART_MAIN);

    lv_obj_add_event_cb(brightness_slider_, [](lv_event_t* e) {
        auto* self = static_cast<SettingsApp*>(lv_event_get_user_data(e));
        auto* slider = static_cast<lv_obj_t*>(lv_event_get_target(e));
        const int value = lv_slider_get_value(slider);
        UpdateBrightnessLabel(self->brightness_label_, value);
        if (auto* backlight = self->context_->services().backlight(); backlight != nullptr) {
            backlight->SetBrightness(static_cast<uint8_t>(value), false);
        }
    }, LV_EVENT_VALUE_CHANGED, this);
    lv_obj_add_event_cb(brightness_slider_, [](lv_event_t* e) {
        auto* self = static_cast<SettingsApp*>(lv_event_get_user_data(e));
        auto* slider = static_cast<lv_obj_t*>(lv_event_get_target(e));
        const int value = lv_slider_get_value(slider);
        Settings settings(kDisplayNamespace, true);
        settings.SetInt(kBrightnessKey, value);
        if (auto* backlight = self->context_->services().backlight(); backlight != nullptr) {
            backlight->SetBrightness(static_cast<uint8_t>(value), true);
        }
    }, LV_EVENT_RELEASED, this);

    brightness_sync_timer_ = lv_timer_create([](lv_timer_t* timer) {
        auto* self = static_cast<SettingsApp*>(lv_timer_get_user_data(timer));
        auto* backlight = self->context_ != nullptr ? self->context_->services().backlight() : nullptr;
        if (backlight == nullptr || self->brightness_slider_ == nullptr ||
            lv_obj_has_state(self->brightness_slider_, LV_STATE_PRESSED)) {
            return;
        }
        const int value = backlight->GetBrightness();
        if (value != lv_slider_get_value(self->brightness_slider_)) {
            lv_slider_set_value(self->brightness_slider_, value, LV_ANIM_OFF);
            UpdateBrightnessLabel(self->brightness_label_, lv_slider_get_value(self->brightness_slider_));
        }
    }, 500, this);

#if RODAKOS_SETTINGS_THEMES
    auto* theme_row = CreateRow(display, 1, ICON_PALETTE, "主题", true, nullptr);
    lv_obj_add_event_cb(theme_row, [](lv_event_t* e) {
        auto* self = static_cast<SettingsApp*>(lv_event_get_user_data(e));
        RememberScroll(self->main_body_);
        lv_async_call(DeferOpenThemes, self->context_);
    }, LV_EVENT_CLICKED, this);
#endif

    // ===== 设备 =====
#if RODAKOS_SETTINGS_VOICE_LIGHT
    auto* status_light = context_->services().voice_status_light();
    auto* device = CreateGroup(main_body_, "设备", y, status_light != nullptr ? 5 : 3);
#else
    auto* device = CreateGroup(main_body_, "设备", y, 3);
#endif
    auto* datetime_row = CreateRow(device, 0, ICON_CLOCK, "日期与时间", true, &home_time_zone_value_);
    lv_obj_add_event_cb(datetime_row, [](lv_event_t* e) {
        static_cast<SettingsApp*>(lv_event_get_user_data(e))->ShowPage(SettingsPage::kDateTime);
    }, LV_EVENT_CLICKED, this);
    auto* buttons_row = CreateRow(device, 1, ICON_KEY, "按键", true, nullptr);
    lv_obj_add_event_cb(buttons_row, [](lv_event_t* e) {
        static_cast<SettingsApp*>(lv_event_get_user_data(e))->ShowPage(SettingsPage::kButtons);
    }, LV_EVENT_CLICKED, this);
    auto* shell_row = CreateRow(device, 2, ICON_LOCK, "锁屏与控制中心", true, nullptr);
    lv_obj_add_event_cb(shell_row, [](lv_event_t* e) {
        static_cast<SettingsApp*>(lv_event_get_user_data(e))->ShowPage(SettingsPage::kSystemShell);
    }, LV_EVENT_CLICKED, this);
#if RODAKOS_SETTINGS_VOICE_LIGHT
    if (status_light != nullptr) CreateVoiceStatusLightRows(device, *status_light);
#endif

#if RODAKOS_SETTINGS_WEB_FILES || RODAKOS_SETTINGS_USB_DISK
    // ===== 文件传输 =====
    auto* files = CreateGroup(main_body_, "文件传输", y, kFileRows);
    [[maybe_unused]] int file_row = 0;
#endif
#if RODAKOS_SETTINGS_WEB_FILES
    auto* web_row = CreateRow(files, file_row++, ICON_FOLDER, "网页传文件", true, &home_web_files_value_);
    lv_obj_add_event_cb(web_row, [](lv_event_t* e) {
        static_cast<SettingsApp*>(lv_event_get_user_data(e))->ShowPage(SettingsPage::kWebFiles);
    }, LV_EVENT_CLICKED, this);
#endif
#if RODAKOS_SETTINGS_USB_DISK
    lv_obj_t* usb_value = nullptr;
    auto* usb_row = CreateRow(files, file_row++, ICON_STORAGE, "USB 磁盘模式", true, &usb_value);
    // A note about what entering does, not a fault: keep it in the normal value colour.
    lv_label_set_text(usb_value, "需重启");
    lv_obj_add_event_cb(usb_row, [](lv_event_t* e) {
        static_cast<SettingsApp*>(lv_event_get_user_data(e))->ShowUsbDiskDialog();
    }, LV_EVENT_CLICKED, this);
#endif

    // ===== 关于本机 =====
    y += kGroupGap;
    auto* about = CreateGroup(main_body_, nullptr, y, 2);
    lv_obj_t* version_value = nullptr;
    // Without System Info the row only states the version: no arrow, no press and no launch.
    auto* about_row = CreateRow(about, 0, ICON_INFO, "关于本机", RODAKOS_SETTINGS_SYSTEM_INFO != 0,
                                &version_value);
    const esp_app_desc_t* app_desc = esp_app_get_description();
    lv_label_set_text(version_value, app_desc != nullptr ? app_desc->version : "");
#if RODAKOS_SETTINGS_SYSTEM_INFO
    lv_obj_add_event_cb(about_row, [](lv_event_t* e) {
        auto* self = static_cast<SettingsApp*>(lv_event_get_user_data(e));
        RememberScroll(self->main_body_);
        lv_async_call(OpenSystemInfo, self->context_);
    }, LV_EVENT_CLICKED, this);
#else
    static_cast<void>(about_row);
#endif
    auto* reset_row = CreateRow(about, 1, ICON_TRASH, "恢复出厂设置", true, nullptr);
    lv_obj_add_event_cb(reset_row, [](lv_event_t* e) {
        static_cast<SettingsApp*>(lv_event_get_user_data(e))->ShowFactoryResetDialog();
    }, LV_EVENT_CLICKED, this);

    if (g_restore_scroll_y > 0) {
        lv_obj_update_layout(main_body_);
        lv_obj_scroll_to_y(main_body_, g_restore_scroll_y, LV_ANIM_OFF);
    }
    g_restore_scroll_y = -1;

    UpdateMainPageStatus();
}

void SettingsApp::UpdateMainPageStatus() {
    if (main_body_ == nullptr || context_ == nullptr) return;

    if (home_wifi_value_ != nullptr) {
        auto* wifi = context_->services().wifi();
        const bool connected = wifi != nullptr && wifi->GetStatus() == WiFiStatus::kConnected;
        const std::string ssid = connected ? wifi->GetConnectedSSID() : std::string();
        lv_label_set_text(home_wifi_value_, connected ? ssid.c_str() : "未连接");
        lv_obj_set_style_text_color(home_wifi_value_,
                                    connected ? rodakos_theme_text_secondary() : rodakos_theme_warning(), 0);
    }
#if RODAKOS_SETTINGS_WEB_FILES
    if (home_web_files_value_ != nullptr) {
        auto* web_files = context_->services().web_files();
        lv_label_set_text(home_web_files_value_,
                          web_files != nullptr && web_files->IsRunning() ? "运行中" : "已关闭");
    }
#endif
    if (home_time_zone_value_ != nullptr) {
        lv_label_set_text(home_time_zone_value_, home_time_zone_label_.c_str());
    }
    PaintCloudSummary();
    StartCloudSummaryRefresh();
    if (home_time_zone_label_.empty()) {
        // One NVS read per Settings session; the Date & Time page refreshes the cache on save.
        home_time_zone_label_ = TimeZoneLabel(TimeServiceLoadTimeZone());
        if (home_time_zone_value_ != nullptr) {
            lv_label_set_text(home_time_zone_value_, home_time_zone_label_.c_str());
        }
    }
}

// Refreshes the NVS-backed value off the LVGL thread; the result arrives via lv_async_call.
void SettingsApp::StartCloudSummaryRefresh() {
    auto* device_cloud = context_ != nullptr ? context_->services().device_cloud() : nullptr;
    if (device_cloud == nullptr || ui_ == nullptr || !cloud_refresh_guard_ ||
        cloud_refresh_guard_->summary_request.load() != 0) {
        return;
    }
    auto* payload = new (std::nothrow) CloudSummaryPayload;
    if (payload == nullptr) return;
    uint32_t request = cloud_refresh_guard_->summary_last_request.load() + 1;
    if (request == 0) request = 1;
    cloud_refresh_guard_->summary_last_request.store(request);
    payload->guard = cloud_refresh_guard_;
    payload->service = device_cloud;
    payload->ui = ui_;
    payload->request = request;
    // Only this thread starts a request, and a worker only clears its own, so the slot is idle here.
    cloud_refresh_guard_->summary_request.store(request);
    if (xTaskCreate(CloudSummaryTask, "settings_sum", 4096, payload, 2, nullptr) != pdPASS) {
        FinishCloudSummaryRequest(*cloud_refresh_guard_, request);
        delete payload;
    }
}

void SettingsApp::OnCloudSummaryReady(SettingsCloudSummary summary) {
    home_cloud_summary_ = summary;
    PaintCloudSummary();
}

void SettingsApp::PaintCloudSummary() {
    if (home_cloud_value_ == nullptr) return;
    const char* text = "";
    lv_color_t color = rodakos_theme_text_secondary();
    switch (home_cloud_summary_) {
        case SettingsCloudSummary::kUnknown: text = ""; break;
        case SettingsCloudSummary::kUnbound: text = "未连接"; break;
        case SettingsCloudSummary::kPairing: text = "配对中"; color = rodakos_theme_warning(); break;
        case SettingsCloudSummary::kBound: text = "已连接"; color = rodakos_theme_success(); break;
        case SettingsCloudSummary::kAttention: text = "需要处理"; color = rodakos_theme_error(); break;
    }
    lv_label_set_text(home_cloud_value_, text);
    lv_obj_set_style_text_color(home_cloud_value_, color, 0);
}

#if RODAKOS_SETTINGS_VOICE_LIGHT
void SettingsApp::CreateVoiceStatusLightRows(lv_obj_t* list,
                                             rodakos::VoiceStatusLightService& light) {
    const auto current = light.settings();

    auto* toggle_row = CreateRow(list, 3, ICON_LIGHT, "语音状态灯", false, nullptr);
    lv_obj_add_flag(toggle_row, LV_OBJ_FLAG_CLICKABLE);
    voice_light_switch_ = lv_switch_create(toggle_row);
    lv_obj_set_size(voice_light_switch_, 44, 24);
    lv_obj_align(voice_light_switch_, LV_ALIGN_RIGHT_MID, 0, 0);
    StyleToggle(voice_light_switch_);
    if (current.enabled) lv_obj_add_state(voice_light_switch_, LV_STATE_CHECKED);
    lv_obj_add_event_cb(toggle_row, [](lv_event_t* e) {
        auto* sw = static_cast<lv_obj_t*>(lv_event_get_user_data(e));
        if (lv_obj_has_state(sw, LV_STATE_CHECKED)) lv_obj_clear_state(sw, LV_STATE_CHECKED);
        else lv_obj_add_state(sw, LV_STATE_CHECKED);
        lv_obj_send_event(sw, LV_EVENT_VALUE_CHANGED, nullptr);
    }, LV_EVENT_CLICKED, voice_light_switch_);
    lv_obj_add_event_cb(voice_light_switch_, [](lv_event_t* e) {
        auto* self = static_cast<SettingsApp*>(lv_event_get_user_data(e));
        auto* light = self->context_->services().voice_status_light();
        if (light == nullptr) return;
        auto next = light->settings();
        next.enabled = lv_obj_has_state(self->voice_light_switch_, LV_STATE_CHECKED);
        if (!light->SetSettings(next)) self->ui_->ShowToastUnlocked("保存失败");
    }, LV_EVENT_VALUE_CHANGED, this);

    auto* level_row = CreateRow(list, 4, ICON_BRIGHTNESS, nullptr, false, nullptr);
    voice_light_level_label_ = CreateSettingLabel(level_row, "", true);
    lv_obj_set_width(voice_light_level_label_, 40);
    lv_obj_set_style_text_align(voice_light_level_label_, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_font(voice_light_level_label_, &phone_font_12, 0);
    lv_obj_align(voice_light_level_label_, LV_ALIGN_RIGHT_MID, 0, 0);
    UpdateBrightnessLabel(voice_light_level_label_, current.max_brightness_percent);

    voice_light_slider_ = lv_slider_create(level_row);
    lv_obj_set_size(voice_light_slider_, 192, 6);
    lv_obj_align(voice_light_slider_, LV_ALIGN_LEFT_MID, 32, 0);
    lv_obj_set_ext_click_area(voice_light_slider_, 14);
    lv_obj_add_flag(voice_light_slider_, LV_OBJ_FLAG_SCROLL_CHAIN_HOR);
    lv_obj_clear_flag(voice_light_slider_, LV_OBJ_FLAG_SCROLL_CHAIN_VER);
    lv_slider_set_range(voice_light_slider_, 5, 100);
    lv_slider_set_value(voice_light_slider_, current.max_brightness_percent, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(voice_light_slider_, rodakos_theme_primary(), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(voice_light_slider_, rodakos_theme_primary(), LV_PART_KNOB);
    lv_obj_set_style_pad_all(voice_light_slider_, 5, LV_PART_KNOB);
    lv_obj_set_style_bg_color(voice_light_slider_, rodakos_theme_bg_tertiary(), LV_PART_MAIN);
    lv_obj_add_event_cb(voice_light_slider_, [](lv_event_t* e) {
        auto* self = static_cast<SettingsApp*>(lv_event_get_user_data(e));
        UpdateBrightnessLabel(self->voice_light_level_label_,
                              lv_slider_get_value(self->voice_light_slider_));
    }, LV_EVENT_VALUE_CHANGED, this);
    lv_obj_add_event_cb(voice_light_slider_, [](lv_event_t* e) {
        auto* self = static_cast<SettingsApp*>(lv_event_get_user_data(e));
        auto* light = self->context_->services().voice_status_light();
        if (light == nullptr) return;
        auto next = light->settings();
        next.max_brightness_percent =
            static_cast<uint8_t>(lv_slider_get_value(self->voice_light_slider_));
        if (!light->SetSettings(next)) self->ui_->ShowToastUnlocked("保存失败");
    }, LV_EVENT_RELEASED, this);
}
#endif
