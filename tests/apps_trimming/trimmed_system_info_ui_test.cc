// System Info compiled with a trimmed Stage A feature set. CMakeLists.txt builds this file twice
// from the production source: once with every optional module off and once with only storage and
// voice on. Removed diagnostics have no row, so nothing can open a page for a missing service.
#include "test_framework.h"

#define private public
#include "apps/system_info/system_info_app.h"
#undef private
#include "apps/app_features.h"
#include "phone_os/phone_app_context.h"
#include "phone_os/phone_app_registry.h"
#include "phone_os/phone_navigation.h"
#include "phone_os/phone_services.h"
#include "phone_ui/phone_ui.h"
#include "rodakos_adapters/wifi_adapter.h"
#include "settings.h"
#include "freertos/task.h"

#include <src/others/test/lv_test.h>

#include <string>
#include <vector>

#if !defined(RODAK_TRIM_EXPECT_BASIC) && !defined(RODAK_TRIM_EXPECT_STORAGE_VOICE)
#error "select the trimmed configuration under test"
#endif

namespace {

using Service = SystemInfoApp::Service;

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

struct SystemFixture {
    PhoneUi ui{320, 240};
    PhoneNavigation navigation;
    PhoneAppRegistry registry;
    PhoneServices services;
    Settings settings;
    PhoneAppContext context{ui, navigation, registry, services, settings};
    WiFiAdapter wifi;
    rodakos::FileService files;
    SystemInfoApp app;

    SystemFixture() {
        sd_probe_test::ResetTaskCounts();
        RegisterSystemInfoApp(registry);
        services.SetWiFi(&wifi);
        // Wired as on the device; a build without storage must not start its card worker.
        services.SetFileService(&files);
        RODAK_CHECK(app.OnCreate(context));
        Pump();
    }
    ~SystemFixture() {
        app.OnDestroy();
        sd_probe_test::ReleaseSuspend();
        sd_probe_test::RunTask();
        sd_probe_test::SwitchParkedTcbs();
        lv_test_wait(100);
        lv_obj_clean(lv_screen_active());
    }
};

}  // namespace

RODAK_TEST("Trimmed System Info keeps the base page and lists only compiled diagnostics") {
    SystemFixture f;
    const auto labels = Labels(f.app.body_);
    for (const char* basic : {"内存", "PSRAM", "Wi-Fi", "电池", "已运行", "按键", "版本", "开发信息"}) {
        RODAK_CHECK(Has(labels, basic));
    }
    for (const char* absent : {"相机", "音频", "运动传感器"}) {
        RODAK_CHECK_FALSE(Has(labels, absent));
    }
#if defined(RODAK_TRIM_EXPECT_BASIC)
    RODAK_CHECK_FALSE(Has(labels, "SD 卡"));
    RODAK_CHECK_FALSE(Has(labels, "网页传文件"));
    RODAK_CHECK_FALSE(Has(labels, "语音唤醒"));
    RODAK_CHECK_FALSE(Has(labels, "语音助手"));
    RODAK_CHECK(f.app.storage_.value == nullptr);
    RODAK_CHECK(f.app.file_service_ == nullptr);
    RODAK_CHECK_EQ(sd_probe_test::TaskCreates("sysinfo_sd"), 0U);
#else
    RODAK_CHECK(Has(labels, "SD 卡"));
    RODAK_CHECK(Has(labels, "网页传文件"));
    RODAK_CHECK(Has(labels, "语音唤醒"));
    RODAK_CHECK(Has(labels, "语音助手"));
    RODAK_CHECK(f.app.file_service_ == &f.files);
#endif
    RODAK_CHECK(f.app.services_[static_cast<int>(Service::kCamera)].label == nullptr);
    RODAK_CHECK(f.app.services_[static_cast<int>(Service::kAudio)].label == nullptr);
    RODAK_CHECK(f.app.services_[static_cast<int>(Service::kMotion)].label == nullptr);
    RODAK_CHECK(f.app.services_[static_cast<int>(Service::kButtons)].label != nullptr);
    f.app.Refresh();
    Pump();
}

RODAK_TEST("Trimmed System Info detail and back still work for a remaining row") {
    SystemFixture f;
    f.app.OpenDetail(Service::kButtons);
    Pump();
    RODAK_CHECK(f.app.detail_ != nullptr);
    RODAK_CHECK(f.app.OnBackRequested());
    Pump();
    RODAK_CHECK(f.app.detail_ == nullptr);
    f.app.OpenDetail(Service::kDeveloper);
    Pump();
    RODAK_CHECK(f.app.detail_ != nullptr);
    f.app.CloseDetail();
    Pump();
    RODAK_CHECK(f.app.detail_ == nullptr);
}
