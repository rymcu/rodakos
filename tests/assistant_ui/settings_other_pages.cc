// The Settings lifecycle, main page, USB disk dialog and Device Cloud page are production code.
// Unrelated pages stay absent so this target does not pretend to validate their hardware.
#include "apps/settings/settings_app.h"
#include "phone_os/time_service.h"
#include "rodakos_adapters/backlight_adapter.h"
#include "usb_msc_mode.h"
#include <cstdlib>
#include <string>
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
// 扫码配网页与服务另有测试；Device Cloud 页只读 Available() 决定是否显示扫码入口。
void SettingsApp::ShowSetupQr() {}
void SettingsApp::CloseSetupQr() {}
void SettingsApp::TeardownSetupQr() {}
void SettingsApp::CloseLanOnboarding() {}
void SettingsWebFilesPage::Create(lv_obj_t*, PhoneAppContext&, PhoneUi&) {}
void SettingsWebFilesPage::Hide() {}
void SettingsWebFilesPage::Show() {}
void SettingsWebFilesPage::Update() {}
void SettingsWebFilesPage::Reset() {}
// 首次接入页与服务属于 lan_onboarding；Device Cloud 页只读 Available() 决定是否显示入口。
void SettingsApp::ShowLanOnboarding() {}
#include "phone_os/setup_qr_scan_service.h"
bool rodakos::SetupQrScanService::Available() const { return false; }
#include "phone_os/lan_onboarding_service.h"
bool rodakos::LanOnboardingService::Available() { return false; }

// The main page reads these; no case enters USB disk mode or touches the backlight hardware.
namespace {
const RodakTimeZone kHostTimeZones[] = {{"北京时间", "CST-8"}};
}
const RodakTimeZone* TimeServiceTimeZones(size_t* count) {
    *count = 1;
    return kHostTimeZones;
}
std::string TimeServiceLoadTimeZone() { return "CST-8"; }
std::string TimeServiceLoadNtpServer() { return "pool.ntp.org"; }
bool RequestUsbMscModeOnNextBoot() { std::abort(); }
void BacklightAdapter::SetBrightness(uint8_t brightness, bool) { brightness_ = brightness; }
