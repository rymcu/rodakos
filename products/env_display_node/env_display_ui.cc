#include "env_display_ui.h"

#include "phone_ui/phone_fonts.h"
#include "rodakos_adapters/backlight_adapter.h"

#include <dev_display_lcd.h>
#include <esp_board_manager.h>
#include <esp_err.h>
#include <esp_log.h>
#include <esp_lvgl_port.h>
#include <lvgl.h>

#include <cstdio>

namespace rodak::env_display {
namespace {

constexpr const char* TAG = "EnvDisplayUI";
// Two 12-row RGB565 DMA bounce buffers on a 240 px panel consume only 11.5 KiB of internal DMA RAM,
// leaving ample contiguous internal SRAM for Wi-Fi, TLS/MQTT, and Direct A/B OTA on no-PSRAM chips.
constexpr uint32_t kCompactDrawBufferRows = 12;

struct DashboardWidgets {
    lv_obj_t* cloud_label = nullptr;
    lv_obj_t* temp_label = nullptr;
    lv_obj_t* hum_label = nullptr;
    lv_obj_t* status_label = nullptr;
};

DashboardWidgets s_widgets{};
BacklightAdapter s_backlight;

void BuildDashboardWidgets(lv_display_t* disp) {
    lv_obj_t* scr = lv_display_get_screen_active(disp);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0F172A), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    lv_obj_t* title = lv_label_create(scr);
    lv_obj_set_style_text_font(title, &phone_font_14, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0x94A3B8), 0);
    lv_label_set_text(title, "RodakOS Env");
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 12, 10);

    s_widgets.cloud_label = lv_label_create(scr);
    lv_obj_set_style_text_font(s_widgets.cloud_label, &phone_font_12, 0);
    lv_obj_set_style_text_color(s_widgets.cloud_label, lv_color_hex(0x64748B), 0);
    lv_label_set_text(s_widgets.cloud_label, "OFFLINE");
    lv_obj_align(s_widgets.cloud_label, LV_ALIGN_TOP_RIGHT, -12, 12);

    s_widgets.temp_label = lv_label_create(scr);
    lv_obj_set_style_text_font(s_widgets.temp_label, &lv_font_montserrat_26, 0);
    lv_obj_set_style_text_color(s_widgets.temp_label, lv_color_hex(0xF8FAFC), 0);
    lv_label_set_text(s_widgets.temp_label, "--.- C");
    lv_obj_align(s_widgets.temp_label, LV_ALIGN_CENTER, 0, -18);

    s_widgets.hum_label = lv_label_create(scr);
    lv_obj_set_style_text_font(s_widgets.hum_label, &phone_font_18, 0);
    lv_obj_set_style_text_color(s_widgets.hum_label, lv_color_hex(0x38BDF8), 0);
    lv_label_set_text(s_widgets.hum_label, "RH: --.- %");
    lv_obj_align(s_widgets.hum_label, LV_ALIGN_CENTER, 0, 22);

    s_widgets.status_label = lv_label_create(scr);
    lv_obj_set_style_text_font(s_widgets.status_label, &phone_font_12, 0);
    lv_obj_set_style_text_color(s_widgets.status_label, lv_color_hex(0x22C55E), 0);
    lv_label_set_text(s_widgets.status_label, "Waiting for sensor...");
    lv_obj_align(s_widgets.status_label, LV_ALIGN_BOTTOM_MID, 0, -12);
}

void RenderSnapshotLocked(const EnvDisplayViewSnapshot& snap) {
    if (s_widgets.cloud_label != nullptr) {
        lv_label_set_text(s_widgets.cloud_label, snap.cloud_connected ? "CLOUD OK" : "OFFLINE");
        lv_obj_set_style_text_color(
            s_widgets.cloud_label,
            lv_color_hex(snap.cloud_connected ? 0x22C55E : 0x64748B), 0);
    }

    char buf[48] = {};
    if (s_widgets.temp_label != nullptr) {
        if (snap.has_sample && !snap.sensor_error) {
            const double shown = CelsiusToDisplayValue(snap.temperature_c, snap.fahrenheit);
            std::snprintf(buf, sizeof(buf), "%.1f %s", shown, snap.fahrenheit ? "F" : "C");
        } else {
            std::snprintf(buf, sizeof(buf), "--.- %s", snap.fahrenheit ? "F" : "C");
        }
        lv_label_set_text(s_widgets.temp_label, buf);
        lv_obj_set_style_text_color(
            s_widgets.temp_label,
            lv_color_hex(snap.high_temp_alarm ? 0xEF4444 : 0xF8FAFC), 0);
    }

    if (s_widgets.hum_label != nullptr) {
        if (snap.has_sample && !snap.sensor_error) {
            std::snprintf(buf, sizeof(buf), "RH: %.1f %%", snap.humidity_rh);
        } else {
            std::snprintf(buf, sizeof(buf), "RH: --.- %%");
        }
        lv_label_set_text(s_widgets.hum_label, buf);
    }

    if (s_widgets.status_label != nullptr) {
        if (snap.sensor_error) {
            lv_label_set_text(s_widgets.status_label, "SENSOR OFFLINE / ERROR");
            lv_obj_set_style_text_color(s_widgets.status_label, lv_color_hex(0xF59E0B), 0);
        } else if (snap.high_temp_alarm) {
            const double limit =
                CelsiusToDisplayValue(snap.alert_threshold_c, snap.fahrenheit);
            std::snprintf(buf, sizeof(buf), "HIGH TEMP >= %.1f %s",
                          limit, snap.fahrenheit ? "F" : "C");
            lv_label_set_text(s_widgets.status_label, buf);
            lv_obj_set_style_text_color(s_widgets.status_label, lv_color_hex(0xEF4444), 0);
        } else if (snap.has_sample) {
            const double limit =
                CelsiusToDisplayValue(snap.alert_threshold_c, snap.fahrenheit);
            std::snprintf(buf, sizeof(buf), "NORMAL (limit %.1f %s)",
                          limit, snap.fahrenheit ? "F" : "C");
            lv_label_set_text(s_widgets.status_label, buf);
            lv_obj_set_style_text_color(s_widgets.status_label, lv_color_hex(0x22C55E), 0);
        } else {
            lv_label_set_text(s_widgets.status_label, "Sampling I2C sensor...");
            lv_obj_set_style_text_color(s_widgets.status_label, lv_color_hex(0x94A3B8), 0);
        }
    }
}

}  // namespace

bool EnvDisplayUiController::InitStage(ProductContext&) {
    dev_display_lcd_config_t* lcd_cfg = nullptr;
    void* raw_lcd_handle = nullptr;
    if (esp_board_manager_get_device_config("display_lcd",
                                            reinterpret_cast<void**>(&lcd_cfg)) != ESP_OK ||
        lcd_cfg == nullptr ||
        esp_board_manager_get_device_handle("display_lcd", &raw_lcd_handle) != ESP_OK ||
        raw_lcd_handle == nullptr) {
        ESP_LOGW(TAG, "Compact SPI display_lcd unavailable; continuing in headless-compatible mode");
        return true;
    }

    auto* lcd_handles = static_cast<dev_display_lcd_handles_t*>(raw_lcd_handle);
    lvgl_port_cfg_t lvgl_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    lvgl_cfg.task_priority = 1;
    lvgl_cfg.task_stack = 6144;
#if CONFIG_SOC_CPU_CORES_NUM > 1
    lvgl_cfg.task_affinity = 1;
#endif
    if (lvgl_port_init(&lvgl_cfg) != ESP_OK) {
        ESP_LOGW(TAG, "lvgl_port_init failed; continuing without compact display");
        return true;
    }

    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = lcd_handles->io_handle,
        .panel_handle = lcd_handles->panel_handle,
        .control_handle = nullptr,
        .buffer_size = static_cast<uint32_t>(lcd_cfg->lcd_width) * kCompactDrawBufferRows,
        .double_buffer = true,
        .trans_size = 0,
        .hres = lcd_cfg->lcd_width,
        .vres = lcd_cfg->lcd_height,
        .monochrome = false,
        .rotation = {
            .swap_xy = static_cast<bool>(lcd_cfg->swap_xy),
            .mirror_x = static_cast<bool>(lcd_cfg->mirror_x),
            .mirror_y = static_cast<bool>(lcd_cfg->mirror_y),
        },
        .rounder_cb = nullptr,
        .color_format = LV_COLOR_FORMAT_RGB565,
        .flags = {
            .buff_dma = true,
            .buff_spiram = false,
            .sw_rotate = false,
            .swap_bytes = true,
            .full_refresh = false,
            .direct_mode = false,
        },
    };
    lv_display_t* disp = lvgl_port_add_disp(&disp_cfg);
    if (disp == nullptr) {
        ESP_LOGW(TAG, "lvgl_port_add_disp returned null; continuing without compact display");
        return true;
    }

    PhoneFontsInit();
    if (s_backlight.Initialize()) {
        s_backlight.SetBrightness(app_state_.backlight_percent, false);
        applied_backlight_percent_ = app_state_.backlight_percent;
    }

    if (lvgl_port_lock(200)) {
        BuildDashboardWidgets(disp);
        lvgl_port_unlock();
    }
    display_ready_ = true;
    ESP_LOGI(TAG, "Compact SPI ST7789 dashboard ready (%ux%u, DMA=%u B)",
             static_cast<unsigned>(lcd_cfg->lcd_width),
             static_cast<unsigned>(lcd_cfg->lcd_height),
             static_cast<unsigned>(disp_cfg.buffer_size * sizeof(uint16_t) * 2));
    return true;
}

void EnvDisplayUiController::OnTick(int64_t) {
    if (!display_ready_) {
        return;
    }
    EnvDisplayViewSnapshot snap{};
    if (!app_state_.view_mailbox.ReadIfChanged(last_rendered_revision_, snap)) {
        return;
    }
    if (snap.backlight_percent != applied_backlight_percent_) {
        s_backlight.SetBrightness(snap.backlight_percent, false);
        applied_backlight_percent_ = snap.backlight_percent;
    }
    if (lvgl_port_lock(20)) {
        RenderSnapshotLocked(snap);
        lvgl_port_unlock();
    }
}

}  // namespace rodak::env_display
