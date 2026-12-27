#include "miniapp/miniapp_phone_app.h"

#include "phone_os/phone_app_context.h"
#include "phone_os/phone_navigation.h"
#include "phone_os/phone_shell.h"
#include "phone_ui/phone_components.h"
#include "phone_ui/phone_ui.h"

#include <esp_log.h>

namespace rodakos {
namespace {

constexpr const char* TAG = "MiniAppPhoneApp";

void DeferBackNavigation(void* user_data) {
    auto* context = static_cast<PhoneAppContext*>(user_data);
    if (context != nullptr) {
        context->navigation().Back();
    }
}

void DeferHomeNavigation(void* user_data) {
    auto* context = static_cast<PhoneAppContext*>(user_data);
    if (context != nullptr) {
        context->navigation().ReturnHome();
    }
}

}  // namespace

MiniAppPhoneApp::MiniAppPhoneApp(std::vector<uint8_t> signed_bundle,
                                 MiniAppSandboxConfig sandbox_config,
                                 const PhoneShell* shell,
                                 uint32_t tick_period_ms)
    : signed_bundle_(std::move(signed_bundle)),
      sandbox_config_(std::move(sandbox_config)),
      shell_(shell),
      tick_period_ms_(tick_period_ms == 0 ? 100 : tick_period_ms) {}

MiniAppPhoneApp::~MiniAppPhoneApp() {
    OnDestroy();
}

bool MiniAppPhoneApp::IsShellBlockingExecution() const {
    return shell_ != nullptr && shell_->locked();
}

void MiniAppPhoneApp::SyncExecutionPauseState() {
    const bool should_pause = app_paused_ || IsShellBlockingExecution();
    sandbox_.SetPaused(should_pause);
    if (tick_timer_ != nullptr && sandbox_.state() != MiniAppSandboxState::kRunning) {
        lv_timer_pause(tick_timer_);
    }
}

void MiniAppPhoneApp::BackButtonClicked(lv_event_t* event) {
    auto* self = static_cast<MiniAppPhoneApp*>(lv_event_get_user_data(event));
    if (self != nullptr && self->context_ != nullptr) {
        self->sandbox_.RequestEscapeTerminate();
        lv_async_call(DeferBackNavigation, self->context_);
    }
}

void MiniAppPhoneApp::HomeButtonClicked(lv_event_t* event) {
    auto* self = static_cast<MiniAppPhoneApp*>(lv_event_get_user_data(event));
    if (self != nullptr && self->context_ != nullptr) {
        self->sandbox_.RequestEscapeTerminate();
        lv_async_call(DeferHomeNavigation, self->context_);
    }
}

void MiniAppPhoneApp::TickTimerCallback(lv_timer_t* timer) {
    auto* self = static_cast<MiniAppPhoneApp*>(lv_timer_get_user_data(timer));
    if (self == nullptr) {
        return;
    }
    self->StepTickForTesting(lv_tick_get());
}

void MiniAppPhoneApp::StepTickForTesting(uint32_t now_ms) {
    SyncExecutionPauseState();
    if (sandbox_.state() == MiniAppSandboxState::kRunning && !sandbox_.paused()) {
        if (!sandbox_.DispatchTick(now_ms) && tick_timer_ != nullptr &&
            sandbox_.state() != MiniAppSandboxState::kRunning) {
            lv_timer_pause(tick_timer_);
        }
    }
}

bool MiniAppPhoneApp::OnCreate(PhoneAppContext& context) {
    context_ = &context;
    launch_error_.clear();

    PhoneUiLock lock(context.ui());
    if (!lock.locked()) {
        launch_error_ = "ui_lock_failed";
        return false;
    }

    lv_obj_t* screen = context.ui().screen();
    if (screen == nullptr) {
        launch_error_ = "ui_screen_null";
        return false;
    }

    const int screen_w = context.ui().width();
    const int screen_h = context.ui().height();

    root_ = lv_obj_create(screen);
    lv_obj_set_pos(root_, 0, 0);
    lv_obj_set_size(root_, static_cast<lv_coord_t>(screen_w), static_cast<lv_coord_t>(screen_h));
    lv_obj_set_style_pad_all(root_, 0, 0);
    lv_obj_set_style_border_width(root_, 0, 0);
    lv_obj_set_style_radius(root_, 0, 0);
    lv_obj_remove_flag(root_, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* title_label = nullptr;
    header_ = CreateAppHeader(
        root_, "MiniApp", BackButtonClicked, HomeButtonClicked, this, &title_label);

    const lv_coord_t content_h = static_cast<lv_coord_t>(
        screen_h > kRodakosAppHeaderHeight ? (screen_h - kRodakosAppHeaderHeight) : 1);
    content_host_ = lv_obj_create(root_);
    lv_obj_set_pos(content_host_, 0, kRodakosAppHeaderHeight);
    lv_obj_set_size(content_host_, static_cast<lv_coord_t>(screen_w), content_h);
    lv_obj_set_style_pad_all(content_host_, 0, 0);
    lv_obj_set_style_border_width(content_host_, 0, 0);
    lv_obj_set_style_radius(content_host_, 0, 0);
    lv_obj_remove_flag(content_host_, LV_OBJ_FLAG_OVERFLOW_VISIBLE);

    MiniAppSandboxConfig effective_cfg = sandbox_config_;
    if (!effective_cfg.on_error_card_return_home) {
        PhoneAppContext* nav_ctx = context_;
        effective_cfg.on_error_card_return_home = [nav_ctx]() {
            if (nav_ctx != nullptr) {
                lv_async_call(DeferHomeNavigation, nav_ctx);
            }
        };
    }

    if (!sandbox_.LaunchFromSignedBundle(
            signed_bundle_, effective_cfg, content_host_, launch_error_)) {
        ESP_LOGW(TAG, "MiniApp launch rejected: %s", launch_error_.c_str());
        lv_obj_delete(root_);
        root_ = nullptr;
        header_ = nullptr;
        content_host_ = nullptr;
        return false;
    }

    if (title_label != nullptr && !sandbox_.manifest().title.empty()) {
        lv_label_set_text(title_label, sandbox_.manifest().title.c_str());
    }

    app_paused_ = true;
    SyncExecutionPauseState();
    if (sandbox_.inspection().has_on_tick &&
        sandbox_.state() == MiniAppSandboxState::kRunning) {
        tick_timer_ = lv_timer_create(TickTimerCallback, tick_period_ms_, this);
        if (tick_timer_ != nullptr) {
            lv_timer_pause(tick_timer_);
        }
    }
    return true;
}

void MiniAppPhoneApp::OnResume() {
    if (context_ == nullptr) {
        return;
    }
    PhoneUiLock lock(context_->ui());
    app_paused_ = false;
    SyncExecutionPauseState();
    if (tick_timer_ != nullptr) {
        if (sandbox_.state() == MiniAppSandboxState::kRunning) {
            lv_timer_resume(tick_timer_);
        } else {
            lv_timer_pause(tick_timer_);
        }
    }
}

void MiniAppPhoneApp::OnPause() {
    if (context_ == nullptr) {
        app_paused_ = true;
        SyncExecutionPauseState();
        return;
    }
    PhoneUiLock lock(context_->ui());
    app_paused_ = true;
    SyncExecutionPauseState();
    if (tick_timer_ != nullptr) {
        lv_timer_pause(tick_timer_);
    }
}

void MiniAppPhoneApp::OnDestroy() {
    sandbox_.RequestEscapeTerminate();
    if (context_ != nullptr) {
        PhoneUiLock lock(context_->ui());
        if (tick_timer_ != nullptr) {
            lv_timer_delete(tick_timer_);
            tick_timer_ = nullptr;
        }
        sandbox_.Shutdown();
        if (root_ != nullptr) {
            lv_obj_delete(root_);
            root_ = nullptr;
            header_ = nullptr;
            content_host_ = nullptr;
        }
        context_ = nullptr;
        return;
    }
    if (tick_timer_ != nullptr) {
        lv_timer_delete(tick_timer_);
        tick_timer_ = nullptr;
    }
    sandbox_.Shutdown();
    if (root_ != nullptr) {
        lv_obj_delete(root_);
        root_ = nullptr;
        header_ = nullptr;
        content_host_ = nullptr;
    }
}

}  // namespace rodakos
