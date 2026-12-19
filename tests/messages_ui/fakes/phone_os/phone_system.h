#pragma once

#include "phone_os/phone_app.h"

#include <string>
#include <string_view>
#include <vector>

class PhoneSystem {
public:
    bool LaunchApp(std::string_view app_id) {
        launched.emplace_back(app_id);
        return launch_ok;
    }
    const PhoneApp* current_app() const { return active_app; }

    const PhoneApp* active_app = nullptr;
    bool launch_ok = true;
    std::vector<std::string> launched;
};
