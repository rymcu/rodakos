#pragma once

// Minimal LVGL 9.3 surface used by products/env_display_node/env_display_ui.cc. Every call checks
// that the compact display port lock is held and the fake can fail a chosen label allocation, so the
// real dashboard glue is exercised for OOM cleanup and lock discipline.

#include <atomic>
#include <cstdint>
#include <deque>
#include <string>

struct lv_font_t {
    int line_height = 0;
};

struct lv_color_t {
    uint32_t hex = 0;
};

using lv_opa_t = uint8_t;
using lv_style_selector_t = uint32_t;
inline constexpr lv_opa_t LV_OPA_COVER = 255;

enum lv_align_t : uint8_t {
    LV_ALIGN_DEFAULT = 0,
    LV_ALIGN_TOP_LEFT,
    LV_ALIGN_TOP_MID,
    LV_ALIGN_TOP_RIGHT,
    LV_ALIGN_BOTTOM_LEFT,
    LV_ALIGN_BOTTOM_MID,
    LV_ALIGN_BOTTOM_RIGHT,
    LV_ALIGN_LEFT_MID,
    LV_ALIGN_RIGHT_MID,
    LV_ALIGN_CENTER,
};

struct lv_obj_t {
    lv_obj_t* parent = nullptr;
    bool alive = true;
    std::string text;
    uint32_t text_color = 0;
    const lv_font_t* font = nullptr;
    uint32_t bg_color = 0;
    lv_opa_t bg_opa = 0;
};

struct lv_display_t {
    lv_obj_t screen;
};

inline const lv_font_t lv_font_montserrat_26{26};

namespace fake_lvgl {

struct State {
    std::deque<lv_obj_t> objects;
    std::atomic<bool> lock_held{false};
    int fail_label_create_at = -1;
    int label_creates = 0;
    int live_labels = 0;
    int calls = 0;
    int calls_without_lock = 0;
    int text_sets = 0;
};

inline State& state() {
    static State instance;
    return instance;
}

inline void Reset() {
    State& s = state();
    s.objects.clear();
    s.lock_held.store(false);
    s.fail_label_create_at = -1;
    s.label_creates = 0;
    s.live_labels = 0;
    s.calls = 0;
    s.calls_without_lock = 0;
    s.text_sets = 0;
}

inline void Touch() {
    State& s = state();
    ++s.calls;
    if (!s.lock_held.load()) {
        ++s.calls_without_lock;
    }
}

// The n-th label created since Reset(), in creation order, whether or not it was later deleted.
inline lv_obj_t* Label(size_t index) {
    State& s = state();
    return index < s.objects.size() ? &s.objects[index] : nullptr;
}

}  // namespace fake_lvgl

inline lv_color_t lv_color_hex(uint32_t c) {
    return lv_color_t{c};
}

inline lv_obj_t* lv_display_get_screen_active(lv_display_t* disp) {
    fake_lvgl::Touch();
    return disp != nullptr ? &disp->screen : nullptr;
}

inline lv_obj_t* lv_label_create(lv_obj_t* parent) {
    fake_lvgl::Touch();
    fake_lvgl::State& s = fake_lvgl::state();
    if (s.label_creates++ == s.fail_label_create_at) {
        return nullptr;
    }
    lv_obj_t& label = s.objects.emplace_back();
    label.parent = parent;
    ++s.live_labels;
    return &label;
}

inline void lv_obj_delete(lv_obj_t* obj) {
    fake_lvgl::Touch();
    if (obj != nullptr && obj->alive) {
        obj->alive = false;
        --fake_lvgl::state().live_labels;
    }
}

inline void lv_obj_set_style_bg_color(lv_obj_t* obj, lv_color_t value, lv_style_selector_t) {
    fake_lvgl::Touch();
    obj->bg_color = value.hex;
}

inline void lv_obj_set_style_bg_opa(lv_obj_t* obj, lv_opa_t value, lv_style_selector_t) {
    fake_lvgl::Touch();
    obj->bg_opa = value;
}

inline void lv_obj_set_style_text_font(lv_obj_t* obj, const lv_font_t* value, lv_style_selector_t) {
    fake_lvgl::Touch();
    obj->font = value;
}

inline void lv_obj_set_style_text_color(lv_obj_t* obj, lv_color_t value, lv_style_selector_t) {
    fake_lvgl::Touch();
    obj->text_color = value.hex;
}

inline void lv_label_set_text(lv_obj_t* obj, const char* text) {
    fake_lvgl::Touch();
    ++fake_lvgl::state().text_sets;
    obj->text = text;
}

inline void lv_obj_align(lv_obj_t*, lv_align_t, int32_t, int32_t) {
    fake_lvgl::Touch();
}
