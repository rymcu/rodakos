#include "env_display_ui.h"

#include "phone_ui/phone_fonts.h"
#include "rodakos_adapters/backlight_adapter.h"

#include <esp_log.h>
#include <lvgl.h>

#include <cstdio>

namespace rodak::env_display {
namespace {

constexpr const char* TAG = "EnvDisplayUI";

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

bool BuildDashboardThunk(void*, void* display) {
    BuildDashboardWidgets(static_cast<lv_display_t*>(display));
    return true;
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

void RenderSnapshotThunk(void* snap) {
    RenderSnapshotLocked(*static_cast<const EnvDisplayViewSnapshot*>(snap));
}

}  // namespace

bool EnvDisplayUiController::InitStage(ProductContext&) {
    if (!session_.Open(EspLvglCompactDisplayPortOps(), CompactDisplayConfig{})) {
        return true;
    }

    PhoneFontsInit();
    if (s_backlight.Initialize()) {
        s_backlight.SetBrightness(app_state_.backlight_percent, false);
        applied_backlight_percent_ = app_state_.backlight_percent;
    }

    if (!session_.Publish(BuildDashboardThunk, nullptr)) {
        ESP_LOGW(TAG, "Dashboard build lock timed out; continuing without compact display");
        return true;
    }
    ESP_LOGI(TAG, "Compact SPI ST7789 dashboard ready");
    return true;
}

void EnvDisplayUiController::OnTick(int64_t) {
    if (!session_.ready()) {
        return;
    }
    // A busy LVGL lock skips this frame; the revision only advances once rendered, so the next tick
    // re-reads the latest snapshot instead of dropping it.
    uint32_t seen_revision = last_rendered_revision_;
    EnvDisplayViewSnapshot snap{};
    if (!app_state_.view_mailbox.ReadIfChanged(seen_revision, snap)) {
        return;
    }
    if (snap.backlight_percent != applied_backlight_percent_) {
        s_backlight.SetBrightness(snap.backlight_percent, false);
        applied_backlight_percent_ = snap.backlight_percent;
    }
    if (session_.Refresh(RenderSnapshotThunk, &snap) == CompactDisplayRefresh::kRendered) {
        last_rendered_revision_ = seen_revision;
    }
}

}  // namespace rodak::env_display
