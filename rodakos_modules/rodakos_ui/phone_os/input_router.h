#pragma once

#include "phone_os/remote_input_controller.h"
#include "phone_os/touch_pointer_state.h"
#include "phone_os/unified_mqtt_service.h"

#if __has_include(<sdkconfig.h>)
#include <sdkconfig.h>
#endif

#if CONFIG_ESP_BOARD_DEV_LCD_TOUCH_SUPPORT
#include <esp_lcd_touch.h>
#endif
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lvgl.h>

#include <cstdint>
#include <string>

class PhoneNavigation;
class PhoneUi;

namespace rodakos {

class InputRouter {
public:
    using DisplayControlReply = UnifiedMqttService::DisplayControlReply;
    using RemoteIndicatorCallback = void (*)(void* user_data, bool visible);

    InputRouter();

    lv_indev_t* InitTouchInput(lv_display_t* disp);
    void BindUi(PhoneUi& ui);
    void AttachNavigation(PhoneNavigation* navigation);
    void SetRemoteIndicatorCallback(RemoteIndicatorCallback callback, void* user_data);

    void HandleRemoteControlPayload(const StreamLeasePtr& lease,
                                    const std::string& payload,
                                    DisplayControlReply reply);
    bool IsRemoteControlEnabled() const;
    void ResetForPageTransition();

private:
    static void ResetInputThunk(void* user_data);
    static bool IsPhysicalInputThunk(void* user_data);
    static void TouchReadCallback(lv_indev_t* indev, lv_indev_data_t* data);
#if CONFIG_ESP_BOARD_DEV_LCD_TOUCH_SUPPORT
    static void TouchPollTask(void* arg);
#endif
    static void ApplyDeferredRemoteAction(void* user_data);

    void WakeRemoteInput();
    void ReadInput(lv_indev_t* indev, lv_indev_data_t* data);
#if CONFIG_ESP_BOARD_DEV_LCD_TOUCH_SUPPORT
    void PollLoop();

    esp_lcd_touch_handle_t handle_ = nullptr;
    TaskHandle_t task_ = nullptr;
    bool running_ = false;
    uint32_t consecutive_errors_ = 0;
    uint32_t press_log_count_ = 0;
    uint32_t poll_count_ = 0;
#endif
    lv_indev_t* indev_ = nullptr;
    mutable portMUX_TYPE lock_ = portMUX_INITIALIZER_UNLOCKED;
    bool pressed_ = false;
    lv_point_t point_ = {0, 0};
    uint8_t release_samples_ = 0;
    bool suppress_until_release_ = false;
    uint8_t suppress_release_samples_ = 0;
    bool remote_pressed_ = false;
    lv_point_t remote_point_ = {0, 0};
    bool remote_active_ = false;
    bool remote_control_enabled_ = false;
    bool remote_text_target_available_ = false;
    PhoneNavigation* remote_navigation_ = nullptr;
    RemoteIndicatorCallback remote_indicator_callback_ = nullptr;
    void* remote_indicator_user_data_ = nullptr;
    TouchPointerState pointer_state_;
    RemoteInputController remote_inputs_;
};

}  // namespace rodakos
