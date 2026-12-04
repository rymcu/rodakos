#pragma once

#include "phone_os/phone_app.h"
#include "phone_ui/rodakos_theme.h"

#include <lvgl.h>

namespace rodakos {

constexpr lv_opa_t kHomeIconGradientDarken = 31;
constexpr lv_opa_t kHomeIconPressedDarken = 26;

struct HomeIconGradientColors {
    lv_color_t top;
    lv_color_t bottom;
};

inline int HomeIconSlot(const PhoneAppDescriptor* app) {
    // IDs without a descriptor (for example a removed app in a folder preview) stay neutral.
    if (app == nullptr) {
        return RODAKOS_ICON_SLOT_NEUTRAL;
    }
    switch (app->icon_tint) {
        case PhoneAppIconTint::kNeutral:
            return RODAKOS_ICON_SLOT_NEUTRAL;
        case PhoneAppIconTint::kWarm:
            return RODAKOS_ICON_SLOT_WARM;
        case PhoneAppIconTint::kCool:
            return RODAKOS_ICON_SLOT_COOL;
        case PhoneAppIconTint::kAlert:
            return RODAKOS_ICON_SLOT_ALERT;
        case PhoneAppIconTint::kDefault:
            break;
    }
    switch (app->category) {
        case PhoneAppCategory::kSystem:
            return RODAKOS_ICON_SLOT_SYSTEM;
        case PhoneAppCategory::kMedia:
            return RODAKOS_ICON_SLOT_MEDIA;
        case PhoneAppCategory::kTools:
            return RODAKOS_ICON_SLOT_TOOLS;
        case PhoneAppCategory::kGames:
            return RODAKOS_ICON_SLOT_GAMES;
    }
    return RODAKOS_ICON_SLOT_NEUTRAL;
}

// LVGL 9.3 has no gradient dithering. If RGB565 banding shows on the panel, replace this with
// a flat top color plus a one-pixel lighter highlight row; callers do not need to change.
inline HomeIconGradientColors HomeIconGradient(lv_color_t top, bool pressed = false) {
    HomeIconGradientColors colors = {top, lv_color_darken(top, kHomeIconGradientDarken)};
    if (pressed) {
        colors.top = lv_color_darken(colors.top, kHomeIconPressedDarken);
        colors.bottom = lv_color_darken(colors.bottom, kHomeIconPressedDarken);
    }
    return colors;
}

inline void SetHomeIconGradientStyle(lv_obj_t* object, const HomeIconGradientColors& colors) {
    lv_obj_set_style_bg_color(object, colors.top, 0);
    lv_obj_set_style_bg_grad_color(object, colors.bottom, 0);
    lv_obj_set_style_bg_grad_dir(object, LV_GRAD_DIR_VER, 0);
}

}  // namespace rodakos
