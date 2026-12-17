// Settings compiled with a trimmed Stage A feature set. CMakeLists.txt builds this file twice from
// the production sources: once with every optional module off and once with only storage and
// voice on. Disabled pages are not compiled or linked at all, so these cases check that what
// remains has no row or callback that leads to a missing page.
#include "test_framework.h"

#include "apps/app_features.h"
#include "apps/settings/settings_app.h"
#include "fake_cloud.h"
#if RODAKOS_HOME_HARDWARE_TEST_POPULATION
#include "apps/home/home_hardware_test_population.h"
#endif
#include "phone_os/cloud_binding_coordinator.h"
#include "phone_os/lan_onboarding_service.h"
#include "phone_os/phone_app_context.h"
#include "phone_os/phone_app_registry.h"
#include "phone_os/phone_navigation.h"
#include "phone_os/phone_services.h"
#include "phone_os/time_service.h"
#include "phone_ui/phone_fonts.h"
#include "phone_ui/phone_ui.h"
#include "rodakos_adapters/backlight_adapter.h"
#include "rodakos_adapters/wifi_adapter.h"
#include "settings.h"
#if RODAKOS_SETTINGS_VOICE_LIGHT
#include "phone_os/voice_status_light_service.h"
#endif
#if RODAKOS_SETTINGS_WEB_FILES
#include "phone_os/web_file_system_service.h"
#endif

#include <esp_lvgl_port.h>
#include <freertos/task.h>
#include <src/others/test/lv_test.h>

#include <string>
#include <vector>

#if !defined(RODAK_TRIM_EXPECT_BASIC) && !defined(RODAK_TRIM_EXPECT_STORAGE_VOICE)
#error "select the trimmed configuration under test"
#endif
#if !defined(RODAK_TRIM_EXPECT_SYSTEM_INFO)
#error "RODAK_TRIM_EXPECT_SYSTEM_INFO must say whether this build has the System Info app"
#endif
static_assert(RODAKOS_SETTINGS_SYSTEM_INFO == RODAK_TRIM_EXPECT_SYSTEM_INFO);
static_assert(RODAKOS_APP_SYSTEM_INFO == RODAK_TRIM_EXPECT_SYSTEM_INFO);
#if defined(RODAK_TRIM_EXPECT_BASIC)
static_assert(!RODAKOS_APP_HAS_STORAGE && !RODAKOS_APP_HAS_USB_MSC && !RODAKOS_APP_HAS_JPEG_ALLOC &&
              !RODAKOS_APP_HAS_AUDIO && !RODAKOS_APP_HAS_VOICE && !RODAKOS_APP_HAS_CAMERA &&
              !RODAKOS_APP_HAS_APPEARANCE && !RODAKOS_APP_HAS_MOTION);
#else
static_assert(RODAKOS_APP_HAS_STORAGE && !RODAKOS_APP_HAS_USB_MSC && !RODAKOS_APP_HAS_JPEG_ALLOC &&
              !RODAKOS_APP_HAS_AUDIO && RODAKOS_APP_HAS_VOICE && !RODAKOS_APP_HAS_CAMERA &&
              !RODAKOS_APP_HAS_APPEARANCE && !RODAKOS_APP_HAS_MOTION);
#endif
static_assert(!RODAKOS_SETTINGS_SETUP_QR && !RODAKOS_SETTINGS_USB_DISK && !RODAKOS_SETTINGS_THEMES);

// Pages that other host suites own; this target checks the main list, back navigation and the
// Device Cloud entry decision only.
void SettingsApp::CreateWiFiListPage() {}
void SettingsApp::CreateWiFiDetailPage() {}
void SettingsApp::UpdateWiFiDetailPage() {}
void SettingsApp::StartWiFiScan() {}
void SettingsApp::CreateDateTimePage() {}
void SettingsApp::CreateSystemShellPage() {}
void SettingsApp::CreateButtonBindingsPage() {}
void SettingsApp::UpdateButtonBindingsPage() {}
void SettingsApp::CloseButtonActionDialog() {}
void SettingsApp::ShowFactoryResetDialog() {}
void SettingsApp::CloseFactoryResetDialog() {}
void SettingsApp::CloseFactoryResetHoldPage() {}
void SettingsApp::CloseNtpServerDialog() {}
void SettingsApp::ClosePasswordDialog() {}
void SettingsApp::CloseForgetWiFiDialog() {}
void SettingsApp::UpdateDateTimePage() {}
void SettingsApp::CloseDateTimePicker() {}
void SettingsApp::CloseLanOnboarding() {}
void SettingsApp::ShowLanOnboarding() {}
#if RODAKOS_SETTINGS_WEB_FILES
void SettingsWebFilesPage::Create(lv_obj_t*, PhoneAppContext&, PhoneUi&) {}
void SettingsWebFilesPage::Hide() {}
void SettingsWebFilesPage::Show() {}
void SettingsWebFilesPage::Update() {}
void SettingsWebFilesPage::Reset() {}
#endif

namespace {
const RodakTimeZone kHostTimeZones[] = {{"北京时间", "CST-8"}};
}
const RodakTimeZone* TimeServiceTimeZones(size_t* count) {
    *count = 1;
    return kHostTimeZones;
}
std::string TimeServiceLoadTimeZone() { return "CST-8"; }
std::string TimeServiceLoadNtpServer() { return "pool.ntp.org"; }
void BacklightAdapter::SetBrightness(uint8_t brightness, bool) { brightness_ = brightness; }
// No LAN service is wired, so the Device Cloud page never asks; the symbol only has to link.
bool rodakos::LanOnboardingService::Available() { return false; }

namespace {

void Pump() {
    lv_test_wait(50);
    lv_obj_update_layout(lv_screen_active());
}

void CollectLabels(lv_obj_t* object, std::vector<std::string>& out) {
    const uint32_t count = lv_obj_get_child_count(object);
    for (uint32_t i = 0; i < count; ++i) {
        lv_obj_t* child = lv_obj_get_child(object, static_cast<int32_t>(i));
        if (lv_obj_has_flag(child, LV_OBJ_FLAG_HIDDEN)) continue;
        if (lv_obj_check_type(child, &lv_label_class)) out.emplace_back(lv_label_get_text(child));
        CollectLabels(child, out);
    }
}

std::vector<std::string> Labels(lv_obj_t* root) {
    std::vector<std::string> labels;
    CollectLabels(root, labels);
    return labels;
}

bool Has(const std::vector<std::string>& labels, const std::string& text) {
    for (const auto& label : labels) {
        if (label == text) return true;
    }
    return false;
}

bool HasPrefix(const std::vector<std::string>& labels, const std::string& prefix) {
    for (const auto& label : labels) {
        if (label.compare(0, prefix.size(), prefix) == 0) return true;
    }
    return false;
}

// The list row whose title label reads |title|.
lv_obj_t* RowWithTitle(lv_obj_t* object, const std::string& title) {
    const uint32_t count = lv_obj_get_child_count(object);
    for (uint32_t i = 0; i < count; ++i) {
        lv_obj_t* child = lv_obj_get_child(object, static_cast<int32_t>(i));
        if (lv_obj_check_type(child, &lv_label_class) && title == lv_label_get_text(child)) {
            return object;
        }
        if (lv_obj_t* found = RowWithTitle(child, title)) return found;
    }
    return nullptr;
}

bool HasChevron(lv_obj_t* row) {
    return Has(Labels(row), ICON_CHEVRON_RIGHT);
}

struct SettingsFixture {
    PhoneUi ui{320, 240};
    PhoneNavigation navigation;
    PhoneAppRegistry registry;
    PhoneServices services;
    Settings settings;
    PhoneAppContext context{ui, navigation, registry, services, settings};
    rodakos::DeviceCloudConfigService cloud;
    rodakos::CloudBindingCoordinator coordinator;
    WiFiAdapter wifi;
#if RODAKOS_SETTINGS_VOICE_LIGHT
    rodakos::VoiceStatusLightService light;
#endif
#if RODAKOS_SETTINGS_WEB_FILES
    rodakos::WebFileSystemService web;
#endif
    SettingsApp app;

    SettingsFixture() {
        cloud_ui_test::Reset();
        cloud_ui_test::ResetTaskCounts();
        cloud_ui_test::task_create_ok = true;
        cloud_ui_test::ui_lock_available = true;
        services.SetDeviceCloud(&cloud);
        services.SetCloudBindingCoordinator(&coordinator);
        services.SetWiFi(&wifi);
#if RODAKOS_SETTINGS_VOICE_LIGHT
        services.SetVoiceStatusLight(&light);
#endif
#if RODAKOS_SETTINGS_WEB_FILES
        services.SetWebFiles(&web);
#endif
        ui.SetThemeName("dark");
        RODAK_CHECK(app.OnCreate(context));
        Pump();
        cloud_ui_test::RunTask("settings_sum");
        Pump();
    }
    ~SettingsFixture() {
        app.OnDestroy();
        cloud_ui_test::RunTask();
        lv_test_wait(1850);
        Pump();
        lv_obj_clean(lv_screen_active());
    }
};

}  // namespace

RODAK_TEST("Trimmed Settings lists only the entries this build compiled") {
    SettingsFixture f;
    const auto labels = Labels(f.app.main_body_);
    for (const char* basic : {"Wi-Fi", "连接服务", "日期与时间", "按键", "锁屏与控制中心", "关于本机",
                              "恢复出厂设置"}) {
        RODAK_CHECK(Has(labels, basic));
    }
    RODAK_CHECK_FALSE(Has(labels, "主题"));
    RODAK_CHECK_FALSE(Has(labels, "USB 磁盘模式"));
#if defined(RODAK_TRIM_EXPECT_BASIC)
    RODAK_CHECK_FALSE(Has(labels, "文件传输"));
    RODAK_CHECK_FALSE(Has(labels, "网页传文件"));
    RODAK_CHECK_FALSE(Has(labels, "语音状态灯"));
#else
    RODAK_CHECK(Has(labels, "文件传输"));
    RODAK_CHECK(Has(labels, "网页传文件"));
    RODAK_CHECK(Has(labels, "已关闭"));
    RODAK_CHECK(Has(labels, "语音状态灯"));
#endif
}

RODAK_TEST("Trimmed Settings groups have no blank row where a page was removed") {
    SettingsFixture f;
    // 显示 holds only brightness now; its list is one row tall, not two.
    lv_obj_t* brightness_row = lv_obj_get_parent(f.app.brightness_slider_);
    lv_obj_t* display_list = lv_obj_get_parent(brightness_row);
    RODAK_CHECK_EQ(lv_obj_get_child_count(display_list), 1U);
    RODAK_CHECK_EQ(lv_obj_get_height(display_list), lv_obj_get_height(brightness_row));
#if defined(RODAK_TRIM_EXPECT_STORAGE_VOICE)
    lv_obj_t* web_row = RowWithTitle(f.app.main_body_, "网页传文件");
    RODAK_CHECK(web_row != nullptr);
    lv_obj_t* files_list = lv_obj_get_parent(web_row);
    RODAK_CHECK_EQ(lv_obj_get_child_count(files_list), 1U);
    RODAK_CHECK_EQ(lv_obj_get_height(files_list), lv_obj_get_height(web_row));
    RODAK_CHECK(lv_obj_has_flag(web_row, LV_OBJ_FLAG_CLICKABLE));
#endif
}

RODAK_TEST("Trimmed Device Cloud never offers QR scanning without the camera module") {
    SettingsFixture f;
    // An unbound device with no LAN discovery: a full build with a camera leads with 扫码配置.
    cloud_ui_test::config = {};
    f.app.ShowPage(SettingsPage::kDeviceCloud);
    Pump();
    RODAK_CHECK(f.app.cloud_primary_action_ == rodakos_settings::DeviceCloudAction::kManualPairing);
    RODAK_CHECK(f.app.cloud_secondary_action_ == rodakos_settings::DeviceCloudAction::kDetails);
    RODAK_CHECK_FALSE(HasPrefix(Labels(f.app.device_cloud_body_), "扫码"));
}

RODAK_TEST("Trimmed Settings back path and theme rebuild keep the existing lifecycle") {
    SettingsFixture f;
    f.app.ShowPage(SettingsPage::kDeviceCloud);
    Pump();
    RODAK_CHECK(f.app.OnBackRequested());
    Pump();
    RODAK_CHECK(f.app.current_page_ == SettingsPage::kMain);
    RODAK_CHECK_FALSE(lv_obj_has_flag(f.app.main_body_, LV_OBJ_FLAG_HIDDEN));
#if defined(RODAK_TRIM_EXPECT_STORAGE_VOICE)
    f.app.ShowPage(SettingsPage::kWebFiles);
    Pump();
    RODAK_CHECK(f.app.OnBackRequested());
    Pump();
    RODAK_CHECK(f.app.current_page_ == SettingsPage::kMain);
#endif
    // A theme change rebuilds the trimmed page in place with the same rows.
    const auto before = Labels(f.app.main_body_);
    RODAK_CHECK(f.app.OnThemeChanged(f.context));
    Pump();
    cloud_ui_test::RunTask("settings_sum");
    Pump();
    RODAK_CHECK(Labels(f.app.main_body_) == before);
}

RODAK_TEST("The about row keeps the version and opens System Info only when that app is built") {
    SettingsFixture f;
    lv_obj_t* about = RowWithTitle(f.app.main_body_, "关于本机");
    RODAK_CHECK(about != nullptr);
    RODAK_CHECK(Has(Labels(about), "0.0.0-host"));
    // 恢复出厂设置 shares the group and keeps its own entry either way.
    lv_obj_t* reset = RowWithTitle(f.app.main_body_, "恢复出厂设置");
    RODAK_CHECK(reset != nullptr);
    RODAK_CHECK(lv_obj_has_flag(reset, LV_OBJ_FLAG_CLICKABLE));
    RODAK_CHECK(HasChevron(reset));
    RODAK_CHECK(lv_obj_get_parent(reset) == lv_obj_get_parent(about));
    RODAK_CHECK_EQ(lv_obj_get_child_count(lv_obj_get_parent(about)), 2U);

    lv_obj_scroll_to_view_recursive(about, LV_ANIM_OFF);
    Pump();
    lv_area_t area;
    lv_obj_get_coords(about, &area);
    const lv_point_t center{(area.x1 + area.x2) / 2, (area.y1 + area.y2) / 2};
    // The press must reach the row itself, not whatever covers that point.
    RODAK_CHECK(center.y >= 0 && center.y < lv_display_get_vertical_resolution(nullptr));
    RODAK_CHECK(lv_obj_is_visible(about));
    lv_test_mouse_click_at(center.x, center.y);
    Pump();
#if RODAK_TRIM_EXPECT_SYSTEM_INFO
    RODAK_CHECK(lv_obj_has_flag(about, LV_OBJ_FLAG_CLICKABLE));
    RODAK_CHECK(HasChevron(about));
    RODAK_CHECK_EQ(f.navigation.launches.size(), 1U);
    RODAK_CHECK_EQ(f.navigation.launches.back(), "system");
    RODAK_CHECK_EQ(f.navigation.callers.back(), "settings");
#else
    // Nothing would open: no press state, no arrow and no launch of the absent app.
    RODAK_CHECK_FALSE(lv_obj_has_flag(about, LV_OBJ_FLAG_CLICKABLE));
    RODAK_CHECK_FALSE(HasChevron(about));
    RODAK_CHECK_EQ(lv_obj_get_event_count(about), 0U);
    RODAK_CHECK(f.navigation.launches.empty());
#endif
}

#if RODAKOS_HOME_HARDWARE_TEST_POPULATION
RODAK_TEST("The hardware-test population fills Home to 25 with an app this build links") {
    PhoneAppRegistry registry;
    RegisterSettingsApp(registry);
    RegisterHomeHardwareTestPopulation(registry);
    RODAK_CHECK_EQ(registry.ListHomeApps().size(), 25U);
    const auto* filler = registry.FindById("home-hwtest-01");
    RODAK_CHECK(filler != nullptr);
    RODAK_CHECK(registry.FindById("home-hwtest-24") != nullptr);
    RODAK_CHECK(registry.FindById("home-hwtest-25") == nullptr);
    // Without Clock the filler opens Settings, which every build links.
    auto app = filler->create();
    RODAK_CHECK(app != nullptr);
    RODAK_CHECK(dynamic_cast<SettingsApp*>(app.get()) != nullptr);
}
#endif
