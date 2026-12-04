#pragma once
#include "phone_os/device_cloud_config.h"
#include <functional>

namespace cloud_ui_test {
inline rodakos::CloudDiagnosticState state;
inline rodakos::DeviceCloudConfig config;
inline unsigned refreshes = 0;
inline unsigned unbinds = 0;
inline bool refresh_ok = true;
inline bool unbind_ok = true;
inline rodakos::CloudBindingTransition next_refresh_transition{};
inline rodakos::CloudBindingTransition next_unbind_transition{};
inline bool reject_next_async_call = false;
inline std::function<void()> on_refresh;
inline void Reset() {
    state = {}; config = {}; refreshes = 0; unbinds = 0;
    refresh_ok = true; unbind_ok = true;
    next_refresh_transition = {}; next_unbind_transition = {};
    reject_next_async_call = false; on_refresh = {};
}
}
