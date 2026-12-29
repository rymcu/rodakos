#include "sim_board.h"
#include "phone_os/appearance_service.h"
#include "phone_os/cloud_binding_coordinator.h"
#include "phone_os/device_cloud_config.h"
#include "phone_os/phone_services.h"
#include "phone_os/setup_qr_scan_service.h"
#include "phone_os/wake_on_lan_packet.h"
#include "phone_os/wake_on_lan_service.h"
#include "phone_os/web_file_system_service.h"
#include "rodakos_adapters/wifi_adapter.h"
#include "rodakos_adapters/wifi_config.h"

namespace {
class Wifi final : public WiFiAdapter {
public:
    bool Init() override { return true; }
    void Deinit() override { Disconnect(); }
    bool StartScan(std::function<void(const std::vector<WiFiScanResult>&)> cb) override {
        cb({{"RodakOS Demo", -39, 0, false}, {"Studio", -56, 0, false}, {"Lab", -73, 0, false}});
        return true;
    }
    bool Connect(const std::string& ssid, const std::string&, std::function<void(WiFiStatus)> cb) override {
        ssid_ = ssid;
        ++generation_;
        if (cb) cb(GetStatus());
        return true;
    }
    void Disconnect() override { ssid_.clear(); ++generation_; }
    bool DisconnectAndWait(uint32_t) override { Disconnect(); return true; }
    WiFiStatus GetStatus() const override {
        return ssid_.empty() ? WiFiStatus::kDisconnected : WiFiStatus::kConnected;
    }
    std::string GetConnectedSSID() const override { return ssid_; }
    std::string GetIPAddress() const override { return ssid_.empty() ? "" : "192.0.2.16"; }
    WiFiLinkInfo GetLinkInfo() const override { return {!ssid_.empty(), -39, "192.0.2.1", "255.255.255.0"}; }
    bool LastFailureWasAuthRejected() const override { return false; }
    std::string AuthRejectedSSID() const override { return {}; }
    uint32_t CloudLinkGeneration() const override { return ssid_.empty() ? 0 : generation_; }
private:
    std::string ssid_ = "RodakOS Demo";
    uint32_t generation_ = 1;
};
Wifi wifi;
std::string saved_ssid = "RodakOS Demo";
}  // namespace

WiFiConfig::WiFiConfig() = default;
WiFiConfig::~WiFiConfig() = default;
bool WiFiConfig::SaveCredentials(const std::string& ssid, const std::string&) {
    saved_ssid = ssid;
    return true;
}
bool WiFiConfig::LoadCredentials(std::string& ssid, std::string& password) {
    ssid = saved_ssid;
    password.clear();
    return !ssid.empty();
}
std::string WiFiConfig::GetSavedSSID() { return saved_ssid; }
bool WiFiConfig::GetTrialState(WiFiTrialState& state, const std::string*) {
    state = {};
    state.active_ssid = saved_ssid;
    return true;
}
bool WiFiConfig::LoadBackupCredentials(std::string& ssid, std::string& password) {
    ssid.clear();
    password.clear();
    return false;
}
bool WiFiConfig::RecordTrialAttempt(int32_t& out_attempts, uint32_t) {
    out_attempts = 0;
    return true;
}
bool WiFiConfig::ConfirmTrial(const std::string&, uint32_t) { return true; }
bool WiFiConfig::RollbackTrial(std::string& restored_ssid, std::string& restored_password,
                               const std::string&, uint32_t) {
    restored_ssid.clear();
    restored_password.clear();
    return false;
}
bool WiFiConfig::ClearCredentials() { saved_ssid.clear(); return true; }

namespace rodakos {
AppearanceService::AppearanceService(DeviceCloudConfigService& cloud, FileService* files)
    : cloud_(cloud), files_(files) {}
AppearanceService::~AppearanceService() = default;
bool AppearanceService::SetLocalTheme(const std::string& preset, uint32_t primary) {
    local_theme_ = true;
    local_preset_ = preset;
    local_primary_ = primary;
    return true;
}
AppearanceStatusSnapshot AppearanceService::GetStatusSnapshot() const {
    return {.status = "idle", .theme_local = local_theme_};
}
void AppearanceService::RequestPublisher() {}
AppearancePublisherState AppearanceService::GetPublisherState() const { return {}; }
bool AppearanceService::ConfirmPublisher(const std::string&) { return false; }

const char* DeviceCloudConfigService::DefaultProvisioningUrl() { return "https://demo.invalid/"; }
bool DeviceCloudConfigService::Load(DeviceCloudConfig& config) {
    config = {};
    config.provisioning_url = DefaultProvisioningUrl();
    return true;
}
bool DeviceCloudConfigService::Refresh(DeviceCloudConfig&, CloudBindingTransition*) { return false; }
bool DeviceCloudConfigService::Unbind(DeviceCloudConfig&) { return false; }
bool DeviceCloudConfigService::Unbind(DeviceCloudConfig&, CloudBindingTransition*) { return false; }
std::string DeviceCloudConfigService::GetClientId() { return "bigsmart-simulator"; }
std::string DeviceCloudConfigService::last_error() const { return "Simulator offline"; }
CloudDiagnosticCode DeviceCloudConfigService::diagnostic() const { return CloudDiagnosticCode::kUnconfigured; }
CloudDiagnosticState DeviceCloudConfigService::diagnostic_state() const { return {}; }
ProvisioningUrlSaveResult DeviceCloudConfigService::SaveProvisioningUrl(
    const std::string&, ProvisioningUrlSaveMode) { return ProvisioningUrlSaveResult::kFailedRolledBack; }
bool SetupQrScanService::Available() const { return false; }
bool SetupQrScanService::StartScan() { return false; }
bool SetupQrScanService::Confirm() { return false; }
void SetupQrScanService::Cancel() {}
SetupQrScanSnapshot SetupQrScanService::Snapshot() const { return {}; }

WebFileSystemService::WebFileSystemService(FileService* files)
    : file_service_(files), guard_([] { return 0u; }, [] { return int64_t{0}; }) {}
WebFileSystemService::~WebFileSystemService() = default;
bool WebFileSystemService::Start(const std::string&) {
    state_.message = "Simulator offline";
    return false;
}
void WebFileSystemService::Stop() { state_ = {}; }
bool WebFileSystemService::IsRunning() const { return false; }
WebFileSystemServiceState WebFileSystemService::GetState() const { return state_; }

WakeOnLanResult WakeOnLanService::Send(std::string_view mac, std::string_view address, uint16_t port) const {
    if (wifi_->GetStatus() != WiFiStatus::kConnected) return WakeOnLanResult::kWifiDisconnected;
    std::array<uint8_t, kWakeOnLanMacBytes> bytes{};
    std::string normalized;
    if (!ParseWakeOnLanMac(mac, &bytes)) return WakeOnLanResult::kInvalidMac;
    if (!NormalizeWakeOnLanIpv4(address, &normalized)) return WakeOnLanResult::kInvalidBroadcastAddress;
    return port ? WakeOnLanResult::kSent : WakeOnLanResult::kInvalidPort;
}
}  // namespace rodakos

void simulator::MountNetwork(Devices& devices, bool factory_reset) {
    if (factory_reset) saved_ssid.clear();
    if (saved_ssid.empty()) wifi.Disconnect();
    else if (wifi.GetConnectedSSID() != saved_ssid) wifi.Connect(saved_ssid, {}, {});
    auto& services = devices.services;
    auto& cloud = devices.Make<rodakos::DeviceCloudConfigService>();
    auto& appearance = devices.Make<rodakos::AppearanceService>(cloud, services.file_service());
    auto& wol = devices.Make<rodakos::WakeOnLanService>(&wifi);
    auto& web_files = devices.Make<rodakos::WebFileSystemService>(services.file_service());
    services.SetWiFi(&wifi);
    services.SetWakeOnLan(&wol);
    services.SetAppearance(&appearance);
    services.SetDeviceCloud(&cloud);
    services.SetWebFiles(&web_files);
}
