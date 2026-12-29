#include "apps/built_in_apps.h"
#include "phone_os/phone_system.h"
#include "phone_ui/phone_fonts.h"
#include "phone_ui/phone_ui.h"
#include "phone_ui/theme_presets.h"
#include "sim_board.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <memory>

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#define SIM_EXPORT extern "C" EMSCRIPTEN_KEEPALIVE
#else
#define SIM_EXPORT extern "C"
#endif

namespace {
constexpr int kWidth = 320;
constexpr int kHeight = 240;
constexpr std::array<const char*, 4> kThemes{"dark", "light", "blue", "green"};
std::array<uint8_t, kWidth * kHeight * 4> pixels;
alignas(16) std::array<uint16_t, kWidth * 40> buffer;
uint32_t revision = 0;
lv_indev_t* touch = nullptr;
lv_point_t point{};
bool pressed = false;
bool sleeping = false;
std::unique_ptr<PhoneUi> ui;
simulator::Devices devices;
std::unique_ptr<PhoneSystem> phone;

void Flush(lv_display_t* display, const lv_area_t* area, uint8_t* data) {
    const auto* src = reinterpret_cast<const uint16_t*>(data);
    const int stride = lv_draw_buf_width_to_stride(lv_area_get_width(area), LV_COLOR_FORMAT_RGB565) / 2;
    for (int y = area->y1; y <= area->y2; ++y, src += stride) {
        auto* dst = pixels.data() + (y * kWidth + area->x1) * 4;
        for (int x = area->x1; x <= area->x2; ++x) {
            const uint16_t p = src[x - area->x1];
            const int r = p >> 11, g = (p >> 5) & 63, b = p & 31;
            *dst++ = static_cast<uint8_t>((r << 3) | (r >> 2));
            *dst++ = static_cast<uint8_t>((g << 2) | (g >> 4));
            *dst++ = static_cast<uint8_t>((b << 3) | (b >> 2));
            *dst++ = 255;
        }
    }
    if (lv_display_flush_is_last(display)) ++revision;
    lv_display_flush_ready(display);
}

void ReadTouch(lv_indev_t*, lv_indev_data_t* data) {
    data->point = point;
    data->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

void Release() {
    if (!pressed) return;
    pressed = false;
    lv_indev_read(touch);
}

const PhoneAppDescriptor* App(int index) {
    if (!phone || index < 0) return nullptr;
    const auto& apps = phone->registry().apps();
    return static_cast<size_t>(index) < apps.size() ? &apps[index] : nullptr;
}

int ThemeIndex() {
    if (!ui) return 0;
    for (size_t i = 0; i < kThemes.size(); ++i) {
        if (ui->theme_name() == kThemes[i]) return static_cast<int>(i);
    }
    return 0;
}

void Shutdown() {
    if (phone) {
        lv_timer_handler();
        phone.reset();
        // Finish finite workers and let 20 ms static SD probe reapers clear their timers before lv_deinit.
        simulator::RunPendingJobs();
        lv_tick_inc(25);
        lv_timer_handler();
    }
    if (ui) {
        ui.reset();
        lv_deinit();
    }
    touch = nullptr;
    simulator::ResetBoard();
    simulator::ResetMedia();
    simulator::ResetVoice();
    devices.Reset();
    simulator::ResetJobs();
    simulator::ResetClock();
}

bool Boot(int theme, uint32_t elapsed, bool factory_reset) {
    lv_init();
    lv_tick_inc(elapsed);
    point = {};
    pressed = sleeping = false;
    auto* display = lv_display_create(kWidth, kHeight);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, buffer.data(), nullptr, sizeof(buffer), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, Flush);
    touch = lv_indev_create();
    lv_indev_set_type(touch, LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(touch, display);
    lv_indev_set_read_cb(touch, ReadTouch);
    PhoneFontsInit();
    rodakos_theme_init_from_name(kThemes[theme]);
    ui = std::make_unique<PhoneUi>(kWidth, kHeight);
    ui->SyncThemeName(kThemes[theme]);
    ui->SetPrimaryInput(touch);
    ui->SetPhysicalInputCallback([](void*) { return true; }, nullptr);
    phone = std::make_unique<PhoneSystem>(*ui, devices.services, RegisterRodakBuiltInApps);
    simulator::MountBoard(*phone, devices);
    simulator::MountStorage(devices.services);
    simulator::MountNetwork(devices, factory_reset);
    simulator::MountMedia(devices);
    simulator::MountCamera(devices);
    simulator::MountVoice(devices);
    simulator::MountInbox(devices);
    return phone->Start();
}
}  // namespace

SIM_EXPORT uint32_t sim_step(int elapsed_ms) {
    if (!phone) return 0;
    int remaining = std::clamp(elapsed_ms, 0, 500);
    while (remaining > 0) {
        const int dt = std::min(remaining, 5 - static_cast<int>(lv_tick_get() % 5));
        remaining -= dt;
        lv_tick_inc(dt);
        if (lv_tick_get() % 5 == 0) {
            simulator::RunPendingJobs();
            if (lv_tick_get() % 30 == 0) simulator::TickVoice();
            lv_timer_handler();
            // Restart only after RTOS jobs and LVGL callbacks have unwound.
            // Keep the virtual clock, the recording cursor and the mounted SD card.
            if (simulator::RebootDue()) {
                const uint32_t elapsed = lv_tick_get();
                const bool factory_reset = simulator::FactoryResetRequested();
                const int theme = factory_reset ? 0 : ThemeIndex();
                Shutdown();
                if (factory_reset) simulator::EraseSettings();
                if (!Boot(theme, elapsed, factory_reset)) std::abort();
                lv_refr_now(nullptr);
            }
        }
    }
    return revision;
}

SIM_EXPORT int sim_init(int theme) {
    if (phone || theme < 0 || theme >= static_cast<int>(kThemes.size())) return 0;
    if (!Boot(theme, 0, false)) return 0;
    sim_step(100);
    return static_cast<int>(phone->registry().apps().size());
}

SIM_EXPORT const uint8_t* sim_pixels() { return pixels.data(); }
SIM_EXPORT int sim_light() { return simulator::LedColor(); }
SIM_EXPORT uint32_t sim_light_state() { return simulator::LightState(); }
SIM_EXPORT int sim_brightness() { return sleeping ? 0 : simulator::Brightness(); }
SIM_EXPORT int sim_sleeping() { return sleeping; }
SIM_EXPORT int sim_reboot() { return simulator::RebootRequested(); }
SIM_EXPORT const char* sim_app_id(int index) { return App(index) ? App(index)->id.c_str() : ""; }
SIM_EXPORT const char* sim_app_title(int index) { return App(index) ? App(index)->title.c_str() : ""; }
SIM_EXPORT int sim_theme() { return ThemeIndex(); }
SIM_EXPORT int sim_current() {
    if (!phone) return -1;
    const auto id = phone->GetAppHostState().current_app_id;
    for (int i = 0; App(i); ++i) {
        if (App(i)->id == id) return i;
    }
    return -1;
}

// op 0–3 retain the original BigSmart-LCD/1 event numbers.
SIM_EXPORT int sim_dispatch(int op, int x, int y) {
    if (!phone || simulator::RebootRequested()) return 0;
    PhoneUiLock lock(*ui);
    if (!lock.locked()) return 0;
    if (op == 9) {
        simulator::SetAttitude(x, y);
        return 1;
    }
    if (op == 12) return simulator::SetLight(x, y);
    if (op == 3) {
        Release();
        if (x < 0 || x >= static_cast<int>(kThemes.size())) return 0;
        const auto& preset = kThemePresetOptions[ThemePresetIndex(kThemes[x])];
        return SelectLocalThemePreset(devices.services.appearance(), ui.get(), preset) && phone->RefreshTheme();
    }
    if (op == 6) {
        Release();
        sleeping = !sleeping;
        return 1;
    }
    if (sleeping) return 0;
    if (op == 0 || op == 1) {
        point = {std::clamp(x, 0, kWidth - 1), std::clamp(y, 0, kHeight - 1)};
        pressed = op != 0;
        lv_indev_read(touch);
        return 1;
    }
    Release();
    switch (op) {
        case 2: return phone->ReturnHome();
        case 4: return phone->Back();
        case 5: return simulator::PressKey(*phone, false, x);
        case 7: return App(x) && phone->LaunchApp(App(x)->id);
        case 8: return phone->Lock();
        case 10: return simulator::PressKey(*phone, true, x);
        case 11: simulator::StartVoiceDemo(); return 1;
        default: return 0;
    }
}

#ifndef __EMSCRIPTEN__
#include <cstdio>
#include <cstring>

int main(int argc, char** argv) {
    const int apps = sim_init(0);
    if (apps < 1 || !revision) return 1;
    if (argc == 2 && std::strcmp(argv[1], "--pipe") == 0) {
        int ms, op, x, y;
        while (std::scanf("%d %d %d %d", &ms, &op, &x, &y) == 4) {
            if (op >= 0) sim_dispatch(op, x, y);
            sim_step(ms);
            std::printf("%s %d %d\n", sim_app_id(sim_current()), sim_theme(), sim_brightness());
            if (std::fwrite(pixels.data(), 1, pixels.size(), stdout) != pixels.size()) return 2;
            std::fflush(stdout);
        }
    } else {
        for (int i = 0; i < apps; ++i) {
            std::printf("Opening %s (%s)\n", sim_app_id(i), sim_app_title(i));
            std::fflush(stdout);
            if (!sim_dispatch(7, i, 0)) return 3;
            sim_step(500);
            if (sim_current() != i || !sim_dispatch(2, 0, 0)) return 4;
            sim_step(300);
            if (sim_current() != 0) return 5;
        }
    }
    Shutdown();
    return 0;
}
#endif
