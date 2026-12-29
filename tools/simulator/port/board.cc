#include "sim_board.h"

#include "phone_os/battery_monitor.h"
#include "phone_os/button_binding_service.h"
#include "phone_os/light_service.h"
#include "phone_os/motion_service.h"
#include "phone_os/phone_system.h"
#include "phone_ui/phone_ui.h"
#include "rodakos_adapters/backlight_adapter.h"
#include "rodakos_adapters/board_device_adapter.h"
#include "esp_timer.h"

#include <algorithm>
#include <cmath>

namespace {
using namespace rodakos;
class Battery final : public BatteryStateProvider {
public:
    BatterySnapshot Read() override { return {92, 4100, false, true}; }
};

class Imu final : public MotionSensorBackend {
public:
    const char* name() const override { return "QMI8658 (SIM)"; }
    const char* last_error() const override { return ""; }
    bool Start() override { return true; }
    void Stop() override {}
    bool Read(MotionSample& sample) override {
        constexpr float radians = 0.01745329252f;
        const float x = roll * radians;
        const float y = pitch * radians;
        sample.status = MotionStatus::kReady;
        sample.sensor_name = name();
        sample.timestamp_us = esp_timer_get_time();
        sample.accel_g = {-std::sin(y), std::sin(x) * std::cos(y), std::cos(x) * std::cos(y)};
        sample.roll_deg = roll;
        sample.pitch_deg = pitch;
        const float seconds = last_us ? (sample.timestamp_us - last_us) / 1e6f : 0;
        if (seconds > 0) sample.gyro_dps = {(roll - old_roll) / seconds, (pitch - old_pitch) / seconds, 0};
        last_us = sample.timestamp_us;
        old_roll = roll;
        old_pitch = pitch;
        return true;
    }
    float roll = 0, pitch = 0;
private:
    float old_roll = 0, old_pitch = 0;
    uint64_t last_us = 0;
};

Battery battery;
BacklightAdapter backlight;
ButtonBindingService keys;
LightService lights;
Imu imu;
MotionService motion(&imu);
BoardButtonEventCallback button_callback = nullptr;
void* button_context = nullptr;
int led = 0;
bool reboot = false;
}  // namespace

BacklightAdapter::BacklightAdapter() = default;
BacklightAdapter::~BacklightAdapter() = default;
bool BacklightAdapter::Initialize() { brightness_ = 100; return true; }
void BacklightAdapter::SetBrightness(uint8_t value, bool) { brightness_ = std::min<uint8_t>(value, 100); }
void BacklightAdapter::RestoreBrightness() {}
bool RequestFactoryResetOnNextBoot() { return true; }
bool RequestUsbMscModeOnNextBoot() { return false; }
void esp_restart() { reboot = true; }

namespace rodakos {
std::vector<BoardButtonDevice> DiscoverBoardButtons() {
    return {{"boot_button", "BOOT", 0, &keys}, {"io10_key_button", "IO10", 1, &keys}};
}
bool RegisterBoardButtonCallbacks(const std::vector<BoardButtonDevice>& buttons,
                                  BoardButtonEventCallback callback, void* user_data) {
    if (buttons.empty() || callback == nullptr) return false;
    button_callback = callback;
    button_context = user_data;
    return true;
}
std::vector<BoardLightDevice> DiscoverBoardLights() {
    return {{"board_rgb", "Board RGB", "WS2812", 0, 0, 1, true}};
}
esp_err_t ApplyBoardLight(const BoardLightDevice&, bool enabled, uint8_t brightness,
                          uint8_t red, uint8_t green, uint8_t blue) {
    const auto channel = [=](int value) { return enabled ? value * brightness / 100 : 0; };
    led = (channel(red) << 16) | (channel(green) << 8) | channel(blue);
    return ESP_OK;
}
}  // namespace rodakos

namespace simulator {
void MountBoard(PhoneSystem& system, PhoneServices& services) {
    backlight.Initialize();
    lights.Init();
    keys.Init(system.navigation(), system.ui());
    services.SetBattery(&battery);
    services.SetBacklight(&backlight);
    services.SetButtons(&keys);
    services.SetLights(&lights);
    services.SetMotion(&motion);
}
void SetAttitude(int roll, int pitch) {
    imu.roll = std::clamp(roll, -180, 180);
    imu.pitch = std::clamp(pitch, -90, 90);
}
int Brightness() { return backlight.GetBrightness(); }
int LedColor() { return led; }
uint32_t LightState() {
    rodakos::LightState state;
    if (!lights.GetLight(0, state)) return 0;
    const uint32_t level = state.brightness_percent | (state.enabled ? 128 : 0);
    return (level << 24) | (state.color.red << 16) | (state.color.green << 8) | state.color.blue;
}
bool SetLight(int color, int brightness) {
    const int level = brightness >= 0 ? brightness : -1 - brightness;
    if (level > 100 || color < 0 || color > 0xffffff) return false;
    return lights.SetState(0, brightness >= 0, static_cast<uint8_t>(level),
        {static_cast<uint8_t>(color >> 16), static_cast<uint8_t>(color >> 8), static_cast<uint8_t>(color)});
}
bool RebootRequested() { return reboot; }

bool PressKey(PhoneSystem&, bool boot, int gesture) {
    // Route debounced browser gestures through ButtonBindingService so armed hold confirmations
    // (such as Settings factory reset on IO10) and custom bindings share the device code path.
    static constexpr std::array<BoardButtonEvent, 3> kBoardEvents = {
        BoardButtonEvent::kSingleClick,
        BoardButtonEvent::kDoubleClick,
        BoardButtonEvent::kLongPressStart,
    };
    if (gesture < 0 || gesture >= static_cast<int>(kBoardEvents.size()) || !button_callback) {
        return false;
    }
    const char* id = boot ? "boot_button" : "io10_key_button";
    button_callback(id, kBoardEvents[gesture], button_context);
    return keys.DrainQueuedEvents();
}
}  // namespace simulator
