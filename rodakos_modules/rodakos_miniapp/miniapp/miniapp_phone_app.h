#pragma once

#include "miniapp/miniapp_sandbox.h"
#include "phone_os/phone_app.h"

#include <lvgl.h>

#include <cstdint>
#include <string>
#include <vector>

class PhoneAppContext;
class PhoneShell;

namespace rodakos {

class MiniAppPhoneApp final : public PhoneApp {
public:
    MiniAppPhoneApp(std::vector<uint8_t> signed_bundle,
                    MiniAppSandboxConfig sandbox_config,
                    const PhoneShell* shell = nullptr,
                    uint32_t tick_period_ms = 100);
    ~MiniAppPhoneApp() override;

    bool OnCreate(PhoneAppContext& context) override;
    void OnResume() override;
    void OnPause() override;
    void OnDestroy() override;

    bool OnHomeRequested() override { return false; }
    bool OnBackRequested() override { return false; }
#if defined(RODAKOS_MINIAPP_ENABLED)
    void OnAsyncEscapeRequested() override { sandbox_.RequestEscapeTerminate(); }
#endif

    MiniAppSandbox& sandbox() { return sandbox_; }
    const MiniAppSandbox& sandbox() const { return sandbox_; }
    const std::string& launch_error() const { return launch_error_; }

    void StepTickForTesting(uint32_t now_ms);

private:
    static void BackButtonClicked(lv_event_t* event);
    static void HomeButtonClicked(lv_event_t* event);
    static void TickTimerCallback(lv_timer_t* timer);

    bool IsShellBlockingExecution() const;
    void SyncExecutionPauseState();

    std::vector<uint8_t> signed_bundle_;
    MiniAppSandboxConfig sandbox_config_;
    const PhoneShell* shell_ = nullptr;
    uint32_t tick_period_ms_ = 100;
    bool app_paused_ = true;

    PhoneAppContext* context_ = nullptr;
    lv_obj_t* root_ = nullptr;
    lv_obj_t* header_ = nullptr;
    lv_obj_t* content_host_ = nullptr;
    lv_timer_t* tick_timer_ = nullptr;
    MiniAppSandbox sandbox_;
    std::string launch_error_;
};

}  // namespace rodakos
