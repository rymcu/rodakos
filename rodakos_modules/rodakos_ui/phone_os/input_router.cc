#include "phone_os/input_router.h"

#include "phone_os/phone_navigation.h"
#include "phone_ui/phone_ui.h"
#include "phone_ui/remote_text_input.h"

#if CONFIG_ESP_BOARD_DEV_LCD_TOUCH_SUPPORT
#include "phone_os/rodakos_platform.h"
#include "rodakos_adapters/i2c_bus_guard.h"

#include <dev_lcd_touch.h>
#include <esp_board_manager.h>
#include <esp_err.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <inttypes.h>
#endif
#include <esp_lvgl_port.h>

#include <functional>
#include <memory>
#include <utility>

namespace rodakos {
#if CONFIG_ESP_BOARD_DEV_LCD_TOUCH_SUPPORT
namespace {
constexpr const char* TAG = "InputRouter";
}  // namespace
#endif

InputRouter::InputRouter()
    : remote_inputs_({
          .text = [](const std::string& kind, const std::string& value) {
              const auto result = ApplyRemoteTextInput(kind, value);
              return RemoteInputResult{result.accepted, result.reason};
          },
          .navigate = [this](const std::string& action) {
              PhoneNavigation* navigation = nullptr;
              portENTER_CRITICAL(&lock_);
              navigation = remote_navigation_;
              portEXIT_CRITICAL(&lock_);
              return navigation != nullptr &&
                     (action == "back" ? navigation->Back() : navigation->ReturnHome());
          },
          .defer_navigation = [](std::function<void()> action) {
              auto pending = std::make_unique<std::function<void()>>(std::move(action));
              if (lv_async_call(ApplyDeferredRemoteAction, pending.get()) != LV_RESULT_OK) {
                  return false;
              }
              pending.release();
              return true;
          },
          .wake = [this]() { WakeRemoteInput(); },
      }) {}

void InputRouter::ApplyDeferredRemoteAction(void* user_data) {
    std::unique_ptr<std::function<void()>> action(
        static_cast<std::function<void()>*>(user_data));
    (*action)();
}

void InputRouter::WakeRemoteInput() {
    lv_indev_t* indev = nullptr;
    portENTER_CRITICAL(&lock_);
    indev = indev_;
    portEXIT_CRITICAL(&lock_);
    if (indev != nullptr) {
        lvgl_port_task_wake(LVGL_PORT_EVENT_TOUCH, indev);
    }
}

void InputRouter::BindUi(PhoneUi& ui) {
    lv_indev_t* indev = nullptr;
    portENTER_CRITICAL(&lock_);
    indev = indev_;
    portEXIT_CRITICAL(&lock_);
    ui.SetPrimaryInput(indev);
    ui.SetInputResetCallback(&InputRouter::ResetInputThunk, this);
    ui.SetPhysicalInputCallback(&InputRouter::IsPhysicalInputThunk, this);
}

void InputRouter::AttachNavigation(PhoneNavigation* navigation) {
    portENTER_CRITICAL(&lock_);
    remote_navigation_ = navigation;
    portEXIT_CRITICAL(&lock_);
}

void InputRouter::SetRemoteIndicatorCallback(RemoteIndicatorCallback callback, void* user_data) {
    portENTER_CRITICAL(&lock_);
    remote_indicator_callback_ = callback;
    remote_indicator_user_data_ = user_data;
    portEXIT_CRITICAL(&lock_);
}

void InputRouter::ResetInputThunk(void* user_data) {
    auto* self = static_cast<InputRouter*>(user_data);
    if (self != nullptr) {
        self->ResetForPageTransition();
    }
}

bool InputRouter::IsPhysicalInputThunk(void* user_data) {
    const auto* self = static_cast<const InputRouter*>(user_data);
    return self == nullptr || !self->IsRemoteControlEnabled();
}

bool InputRouter::IsRemoteControlEnabled() const {
    return remote_inputs_.IsEnabled();
}

void InputRouter::ResetForPageTransition() {
    const bool remote_enabled = remote_inputs_.IsEnabled();
    portENTER_CRITICAL(&lock_);
    const bool had_pressed_input = pressed_ || remote_pressed_;
    pressed_ = false;
    remote_pressed_ = false;
    remote_active_ = remote_enabled;
    remote_control_enabled_ = remote_enabled;
    remote_text_target_available_ = false;
    release_samples_ = 0;
    // Only an actual held contact needs the post-transition release gate.
    suppress_until_release_ = had_pressed_input;
    suppress_release_samples_ = 0;
    portEXIT_CRITICAL(&lock_);
    remote_inputs_.ResetForPageTransition();
}

void InputRouter::HandleRemoteControlPayload(const StreamLeasePtr& lease,
                                             const std::string& payload,
                                             DisplayControlReply reply) {
    remote_inputs_.Handle(lease, payload, std::move(reply));
    const bool enabled = remote_inputs_.IsEnabled();
    portENTER_CRITICAL(&lock_);
    remote_control_enabled_ = enabled;
    remote_active_ = enabled;
    if (!enabled) {
        remote_pressed_ = false;
        remote_text_target_available_ = false;
        if (!pressed_) {
            suppress_until_release_ = false;
            suppress_release_samples_ = 0;
        }
    }
    portEXIT_CRITICAL(&lock_);
}

void InputRouter::TouchReadCallback(lv_indev_t* indev, lv_indev_data_t* data) {
    auto* self = static_cast<InputRouter*>(lv_indev_get_driver_data(indev));
    if (self == nullptr) {
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    self->ReadInput(indev, data);
}

void InputRouter::ReadInput(lv_indev_t* indev, lv_indev_data_t* data) {
    remote_inputs_.ProcessActions();
    lv_obj_t* focused = CurrentRemoteTextareaTarget();
    const bool focused_textarea = focused != nullptr && lv_obj_check_type(focused, &lv_textarea_class);
    bool cancelled_remote_gesture = false;
    // This runs on every LVGL input read. A lambda that captures several references does
    // not fit in std::function's local buffer, so each read would allocate on the heap, and
    // a failed allocation throws std::bad_alloc in the LVGL task and aborts. One pointer
    // fits in the local buffer, so the callback holds only a pointer to this frame.
    struct ReadFrame {
        InputRouter* self;
        lv_indev_t* indev;
        lv_indev_data_t* data;
        bool focused_textarea;
        bool* cancelled_remote_gesture;
    } frame{this, indev, data, focused_textarea, &cancelled_remote_gesture};
    // The production controller performs the final lease/grant admission around
    // this LVGL input delivery; a cached global enable flag is never authority.
    remote_inputs_.ReadPointer([frame = &frame](const RemotePointerSample& remote) {
        InputRouter* self = frame->self;
        lv_indev_data_t* data = frame->data;
        const bool focused_textarea = frame->focused_textarea;
        RemoteIndicatorCallback indicator_cb = nullptr;
        void* indicator_user_data = nullptr;
        portENTER_CRITICAL(&self->lock_);
        const bool pressed = self->pressed_;
        const lv_point_t point = self->point_;
        self->remote_pressed_ = remote.pressed;
        self->remote_point_ = {static_cast<lv_coord_t>(remote.x),
                               static_cast<lv_coord_t>(remote.y)};
        self->remote_active_ = remote.enabled;
        self->remote_control_enabled_ = remote.enabled;
        self->remote_text_target_available_ = remote.enabled && focused_textarea;
        indicator_cb = self->remote_indicator_callback_;
        indicator_user_data = self->remote_indicator_user_data_;
        portEXIT_CRITICAL(&self->lock_);
        if (indicator_cb != nullptr) {
            indicator_cb(indicator_user_data, remote.enabled);
        }
        const lv_point_t remote_point{static_cast<lv_coord_t>(remote.x),
                                      static_cast<lv_coord_t>(remote.y)};
        if (self->pointer_state_.Read(pressed, point, remote.pressed, remote_point, *data,
                                      remote.cancel_generation)) {
            lv_indev_reset(frame->indev, nullptr);
            *frame->cancelled_remote_gesture = true;
        }
    });
    // A cancellation releases prev_state before an already queued replacement
    // press is read; ordinary down/move/up still get separate input cycles.
    data->continue_reading = cancelled_remote_gesture;
}

#if CONFIG_ESP_BOARD_DEV_LCD_TOUCH_SUPPORT
void InputRouter::TouchPollTask(void* arg) {
    auto* self = static_cast<InputRouter*>(arg);
    if (self != nullptr) {
        self->PollLoop();
    }
    // Unreachable today: nothing clears `running_` after the task starts. A real stop entry must
    // use the task retirement path, because self-delete allocates an internal cleanup task.
    vTaskDeleteWithCaps(nullptr);
}

void InputRouter::PollLoop() {
    TickType_t last_wake = xTaskGetTickCount();
    const TickType_t period = pdMS_TO_TICKS(20);

    while (running_) {
        esp_err_t ret = ESP_OK;
        {
            I2cBusAccessLock i2c_lock;
            ret = esp_lcd_touch_read_data(handle_);
        }
        bool pressed = false;
        uint8_t point_count = 0;
        uint16_t x = 0;
        uint16_t y = 0;

        if (ret == ESP_OK) {
            esp_lcd_touch_point_data_t point_data[1] = {};
            ret = esp_lcd_touch_get_data(handle_, point_data, &point_count, 1);
            if (ret == ESP_OK && point_count > 0) {
                pressed = true;
                x = point_data[0].x;
                y = point_data[0].y;
            }
        }

        bool reported_pressed = false;
        bool changed = false;
        bool local_pressed_now = false;
        lv_indev_t* indev = nullptr;
        uint32_t error_count = 0;

        portENTER_CRITICAL(&lock_);
        indev = indev_;
        if (ret == ESP_OK) {
            consecutive_errors_ = 0;
            if (suppress_until_release_) {
                pressed_ = false;
                release_samples_ = 0;
                if (pressed) {
                    local_pressed_now = true;
                    remote_pressed_ = false;
                    suppress_release_samples_ = 0;
                } else {
                    if (suppress_release_samples_ < 2) {
                        suppress_release_samples_++;
                    }
                    if (suppress_release_samples_ >= 2) {
                        suppress_until_release_ = false;
                    }
                }
            } else if (pressed) {
                local_pressed_now = true;
                remote_pressed_ = false;
                release_samples_ = 0;
                changed = !pressed_ || point_.x != x || point_.y != y;
                pressed_ = true;
                point_.x = x;
                point_.y = y;
            } else {
                if (pressed_ && release_samples_ < 2) {
                    release_samples_++;
                }
                if (pressed_ && release_samples_ >= 2) {
                    pressed_ = false;
                    changed = true;
                }
            }
            reported_pressed = pressed_;
        } else {
            consecutive_errors_++;
            error_count = consecutive_errors_;
            if (consecutive_errors_ >= 3) {
                changed = pressed_;
                pressed_ = false;
                release_samples_ = 0;
                suppress_until_release_ = false;
                suppress_release_samples_ = 0;
            }
            reported_pressed = pressed_;
        }
        portEXIT_CRITICAL(&lock_);
        if (local_pressed_now) {
            remote_inputs_.OnLocalTouch();
        }

        if (ret != ESP_OK && (error_count == 1 || (error_count % 50) == 0)) {
            ESP_LOGW(TAG, "Touch read failed (%s), count=%" PRIu32, esp_err_to_name(ret),
                     error_count);
        }
        if (changed && indev != nullptr) {
            if (reported_pressed) {
                press_log_count_++;
                if (press_log_count_ <= 8 || (press_log_count_ % 25) == 0) {
                    ESP_LOGI(TAG, "Touch pressed: x=%u y=%u", static_cast<unsigned>(x),
                             static_cast<unsigned>(y));
                }
            } else {
                ESP_LOGI(TAG, "Touch released");
            }
            lvgl_port_task_wake(LVGL_PORT_EVENT_TOUCH, indev);
        }
        poll_count_++;
        if ((poll_count_ % 750) == 0) {
            ESP_LOGI(TAG, "Touch poll alive: ret=%s points=%u pressed=%d errors=%" PRIu32,
                     esp_err_to_name(ret), static_cast<unsigned>(point_count),
                     reported_pressed ? 1 : 0, error_count);
        }

        vTaskDelayUntil(&last_wake, period);
    }
}
#endif  // CONFIG_ESP_BOARD_DEV_LCD_TOUCH_SUPPORT

lv_indev_t* InputRouter::InitTouchInput(lv_display_t* disp) {
#if CONFIG_ESP_BOARD_DEV_LCD_TOUCH_SUPPORT
    void* touch_handle = nullptr;
    esp_err_t ret = esp_board_manager_get_device_handle("lcd_touch", &touch_handle);
    if (ret != ESP_OK || touch_handle == nullptr) {
        ESP_LOGW(TAG, "Touch device not available: %s", esp_err_to_name(ret));
        return nullptr;
    }

    auto* touch_handles = static_cast<dev_lcd_touch_handles_t*>(touch_handle);
    if (touch_handles->touch_handle == nullptr) {
        ESP_LOGW(TAG, "Touch driver handle is NULL");
        return nullptr;
    }

    handle_ = touch_handles->touch_handle;
    running_ = true;

    if (!lvgl_port_lock(1000)) {
        ESP_LOGW(TAG, "Failed to lock LVGL for touch input registration");
        running_ = false;
        return nullptr;
    }

    lv_indev_t* indev = lv_indev_create();
    if (indev != nullptr) {
        lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(indev, TouchReadCallback);
        lv_indev_set_disp(indev, disp);
        lv_indev_set_driver_data(indev, this);
        portENTER_CRITICAL(&lock_);
        indev_ = indev;
        portEXIT_CRITICAL(&lock_);
    }
    lvgl_port_unlock();

    if (indev == nullptr) {
        ESP_LOGW(TAG, "Failed to create LVGL touch input device");
        running_ = false;
        return nullptr;
    }

    // The poll path never touches flash or NVS, and the I2C ISR is not IRAM-safe, so the
    // permanent stack can live in PSRAM and leave internal SRAM to DMA and network tasks.
#if CONFIG_SOC_CPU_CORES_NUM > 1
    const BaseType_t task_ret = xTaskCreatePinnedToCoreWithCaps(
        TouchPollTask, "touch_poll", 4096, this, 2, &task_, 0,
        RodakTaskStackCaps());
#else
    const BaseType_t task_ret = xTaskCreateWithCaps(
        TouchPollTask, "touch_poll", 4096, this, 2, &task_,
        RodakTaskStackCaps());
#endif
    if (task_ret != pdPASS) {
        ESP_LOGW(TAG, "Failed to start touch polling task");
        running_ = false;
        portENTER_CRITICAL(&lock_);
        indev_ = nullptr;
        portEXIT_CRITICAL(&lock_);
        return nullptr;
    }

    return indev;
#else
    (void)disp;
    return nullptr;
#endif
}

}  // namespace rodakos
