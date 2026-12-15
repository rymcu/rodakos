#pragma once

#include "iot_kit/ssd1306_oled_canvas.h"
#include "iot_kit/thing_capability.h"
#include "phone_os/user_app.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace rodak::oled_button {

inline constexpr uint8_t kPageCount = 3;
inline constexpr uint16_t kBootButtonSourceId = 0;
inline constexpr uint16_t kUserButtonSourceId = 1;

inline constexpr uint8_t kButtonSubkindSingleClick = 0;
inline constexpr uint8_t kButtonSubkindDoubleClick = 1;
inline constexpr uint8_t kButtonSubkindLongPress = 2;

enum class LastButtonAction : uint8_t {
    kNone = 0,
    kBootSingleClick = 1,
    kUserSingleClick = 2,
    kUserDoubleClick = 3,
    kUserLongPressReset = 4,
};

struct OledButtonAppState {
    uint8_t active_page = 0;
    bool use_fahrenheit = false;
    bool cloud_connected = false;

    bool has_env_sample = false;
    bool env_sensor_error = false;
    double temperature_c = 0.0;
    double humidity_rh = 0.0;
    uint8_t sensor_i2c_addr = 0;
    uint32_t sensor_sequence = 0;

    uint32_t user_single_clicks = 0;
    uint32_t user_double_clicks = 0;
    uint32_t user_long_presses = 0;
    uint32_t boot_clicks = 0;
    uint32_t pulse_counter = 0;
    LastButtonAction last_action = LastButtonAction::kNone;

    std::array<char, 22> custom_note{"READY GPIO4->NEXT"};
    uint32_t ui_revision = 1;

    static uint32_t ReadUiRevisionThunk(void* ctx) noexcept {
        return ctx != nullptr ? static_cast<const OledButtonAppState*>(ctx)->ui_revision : 0;
    }
};

double ConvertCelsiusForView(double celsius, bool fahrenheit) noexcept;
const char* LastButtonActionLabel(LastButtonAction action) noexcept;
void SetCustomNote(OledButtonAppState& state, std::string_view text) noexcept;

// Pure zero-allocation 128x64 monochrome renderer testable identically on host and ESP32.
void RenderOledButtonScreen(const OledButtonAppState& state,
                            rodakos::Ssd1306OledCanvas& canvas) noexcept;
void RenderOledButtonScreenThunk(void* ctx, rodakos::Ssd1306OledCanvas& canvas) noexcept;

extern const UserAppDescriptor kOledButtonAppDescriptor;

}  // namespace rodak::oled_button
