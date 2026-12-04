#include "fake_cloud.h"
#include <lvgl.h>

extern "C" lv_result_t __real_lv_async_call(lv_async_cb_t callback, void* user_data);
extern "C" lv_result_t __wrap_lv_async_call(lv_async_cb_t callback, void* user_data) {
    if (cloud_ui_test::reject_next_async_call) {
        cloud_ui_test::reject_next_async_call = false;
        return LV_RESULT_INVALID;
    }
    return __real_lv_async_call(callback, user_data);
}

namespace rodakos {
bool DeviceCloudConfigService::Load(DeviceCloudConfig& result) { result = cloud_ui_test::config; return true; }
bool DeviceCloudConfigService::Refresh(DeviceCloudConfig& result) {
    return Refresh(result, nullptr);
}
bool DeviceCloudConfigService::Refresh(DeviceCloudConfig& result,
                                       CloudBindingTransition* transition) {
    ++cloud_ui_test::refreshes;
    if (cloud_ui_test::on_refresh) cloud_ui_test::on_refresh();
    result = cloud_ui_test::config;
    if (transition != nullptr) {
        if (cloud_ui_test::next_refresh_transition.kind != CloudBindingTransitionKind::kNone) {
            *transition = cloud_ui_test::next_refresh_transition;
        } else if (cloud_ui_test::refresh_ok && result.has_aiot_config) {
            *transition = {CloudBindingTransitionKind::kBoundNewIdentity,
                           result.binding_epoch != 0 ? result.binding_epoch : 2u,
                           result.binding_revision};
        } else {
            *transition = {};
        }
    }
    return cloud_ui_test::refresh_ok;
}
bool DeviceCloudConfigService::Unbind(DeviceCloudConfig& result) {
    return Unbind(result, nullptr);
}
bool DeviceCloudConfigService::Unbind(DeviceCloudConfig& result,
                                      CloudBindingTransition* transition) {
    ++cloud_ui_test::unbinds;
    result = cloud_ui_test::config;
    if (transition != nullptr) {
        if (cloud_ui_test::next_unbind_transition.kind != CloudBindingTransitionKind::kNone) {
            *transition = cloud_ui_test::next_unbind_transition;
        } else if (cloud_ui_test::unbind_ok) {
            *transition = {CloudBindingTransitionKind::kUnbound,
                           result.binding_epoch != 0 ? result.binding_epoch + 1u : 3u,
                           result.binding_revision + 1u};
        } else {
            *transition = {};
        }
    }
    return cloud_ui_test::unbind_ok;
}
CloudDiagnosticState DeviceCloudConfigService::diagnostic_state() const { return cloud_ui_test::state; }
CloudDiagnosticCode DeviceCloudConfigService::diagnostic() const { return cloud_ui_test::state.code; }
std::string DeviceCloudConfigService::last_error() const { return "raw-secret-token-response"; }
std::string DeviceCloudConfigService::GetClientId() { return "test-device"; }
const char* DeviceCloudConfigService::DefaultProvisioningUrl() { return "http://rodak.local/bootstrap"; }
ProvisioningUrlSaveResult DeviceCloudConfigService::SaveProvisioningUrl(const std::string& url,
                                                                       ProvisioningUrlSaveMode) {
    cloud_ui_test::config.provisioning_url = url; return ProvisioningUrlSaveResult::kSaved;
}
}
