#include "apps/home/home_collection_modal.h"

#include "apps/home/home_icon_style.h"
#include "phone_os/phone_app_registry.h"
#include "phone_ui/phone_fonts.h"
#include "phone_ui/rodakos_theme.h"

#include <esp_log.h>

#include <algorithm>
#include <utility>

namespace rodakos {
namespace {
constexpr const char* TAG = "HomeCollectionModal";
}  // namespace

void HomeCollectionModal::OpenFolder(const Host& host,
                                     const HomeLayout& layout,
                                     const std::string& folder_id) {
    const auto folder = std::find_if(layout.items.begin(), layout.items.end(),
                                     [&](const HomeLayoutItem& item) {
        return item.type == HomeLayoutItemType::kFolder && item.id == folder_id;
    });
    if (folder == layout.items.end()) {
        ESP_LOGW(TAG, "Cannot open missing Home folder: %s", folder_id.c_str());
        state_ = {};
        return;
    }

    std::vector<HomeLayoutItem> items;
    items.reserve(folder->apps.size());
    for (const auto& app_id : folder->apps) {
        items.push_back(HomeLayoutItem::App(app_id));
    }
    Open(host, folder->name, items, State{Kind::kFolder, folder->id});
}

void HomeCollectionModal::OpenAllApps(const Host& host, const HomeLayoutProjection& projection) {
    if (projection.has_all_apps()) {
        Open(host, "All Apps", projection.overflow_items, State{Kind::kAllApps, {}});
    } else {
        state_ = {};
    }
}

void HomeCollectionModal::RestoreIfOpen(const Host& host,
                                        const HomeLayout& layout,
                                        const HomeLayoutProjection& projection) {
    if (state_.kind == Kind::kFolder) {
        const std::string folder_id = state_.folder_id;
        OpenFolder(host, layout, folder_id);
    } else if (state_.kind == Kind::kAllApps) {
        OpenAllApps(host, projection);
    }
}

void HomeCollectionModal::Open(const Host& host,
                               const std::string& title,
                               const std::vector<HomeLayoutItem>& items,
                               State state) {
    if (host.body == nullptr || host.tileview == nullptr) {
        return;
    }
    if (view_ != nullptr && lv_obj_is_valid(view_)) {
        lv_obj_delete(view_);
    }
    state_ = std::move(state);

    view_ = lv_obj_create(host.body);
    lv_obj_remove_style_all(view_);
    lv_obj_set_size(view_, LV_PCT(100), LV_PCT(100));
    lv_obj_align(view_, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(view_, rodakos_theme_bg_primary(), 0);
    lv_obj_set_style_bg_opa(view_, LV_OPA_COVER, 0);
    lv_obj_clear_flag(view_, LV_OBJ_FLAG_SCROLLABLE);

    auto* toolbar = lv_obj_create(view_);
    lv_obj_remove_style_all(toolbar);
    lv_obj_set_size(toolbar, LV_PCT(100), 40);
    lv_obj_align(toolbar, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_clear_flag(toolbar, LV_OBJ_FLAG_SCROLLABLE);

    auto* back = lv_btn_create(toolbar);
    lv_obj_remove_style_all(back);
    lv_obj_set_size(back, 40, 40);
    lv_obj_align(back, LV_ALIGN_LEFT_MID, 6, 0);
    lv_obj_set_style_radius(back, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(back, rodakos_theme_bg_tertiary(), 0);
    lv_obj_set_style_bg_opa(back, LV_OPA_COVER, 0);
    if (host.bind_close != nullptr) {
        host.bind_close(host.context, back);
    }

    auto* back_icon = lv_label_create(back);
    lv_label_set_text(back_icon, ICON_ARROW_LEFT);
    lv_obj_set_style_text_color(back_icon, rodakos_theme_text_primary(), 0);
    lv_obj_set_style_text_font(back_icon, PhoneIconFont(), 0);
    lv_obj_center(back_icon);

    auto* title_label = lv_label_create(toolbar);
    lv_label_set_text(title_label, title.c_str());
    lv_obj_set_width(title_label, 210);
    lv_label_set_long_mode(title_label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(title_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(title_label, rodakos_theme_text_primary(), 0);
    lv_obj_set_style_text_font(title_label, &phone_font_14, 0);
    lv_obj_center(title_label);

    auto* count_label = lv_label_create(toolbar);
    const std::string count = std::to_string(items.size());
    lv_label_set_text(count_label, count.c_str());
    lv_obj_set_style_text_color(count_label, rodakos_theme_text_tertiary(), 0);
    lv_obj_set_style_text_font(count_label, &phone_font_12, 0);
    lv_obj_align(count_label, LV_ALIGN_RIGHT_MID, -10, 0);

    auto* list = lv_obj_create(view_);
    lv_obj_remove_style_all(list);
    lv_obj_set_size(list, LV_PCT(100), 152);
    lv_obj_align(list, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_layout(list, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_top(list, 4, 0);
    lv_obj_set_style_pad_bottom(list, 4, 0);
    lv_obj_set_style_pad_row(list, 4, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);

    for (const auto& item : items) {
        AddRow(host, list, item);
    }

    lv_obj_add_flag(host.tileview, LV_OBJ_FLAG_HIDDEN);
    if (host.page_indicator != nullptr) {
        lv_obj_add_flag(host.page_indicator, LV_OBJ_FLAG_HIDDEN);
    }
}

void HomeCollectionModal::AddRow(const Host& host, lv_obj_t* parent, const HomeLayoutItem& item) {
    const PhoneAppDescriptor* app = nullptr;
    if (item.type == HomeLayoutItemType::kApp && host.registry != nullptr) {
        const auto apps = host.registry->ListHomeApps();
        const auto match = std::find_if(apps.begin(), apps.end(), [&](const auto* descriptor) {
            return descriptor != nullptr && descriptor->id == item.id;
        });
        if (match == apps.end()) {
            return;
        }
        app = *match;
    }

    auto* row = lv_btn_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, 300, 44);
    lv_obj_set_style_radius(row, 6, 0);
    lv_obj_set_style_bg_color(row, rodakos_theme_bg_secondary(), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    if (app != nullptr) {
        if (host.bind_app_row != nullptr) {
            const std::string* folder_id =
                state_.kind == Kind::kFolder ? &state_.folder_id : nullptr;
            host.bind_app_row(host.context, row, app->id, folder_id);
        }
    } else if (host.bind_folder_row != nullptr) {
        host.bind_folder_row(host.context, row, item.id);
    }

    auto* icon_bg = lv_obj_create(row);
    lv_obj_remove_style_all(icon_bg);
    lv_obj_set_size(icon_bg, 28, 28);
    lv_obj_align(icon_bg, LV_ALIGN_LEFT_MID, 6, 0);
    lv_obj_set_style_radius(icon_bg, 8, 0);
    if (app != nullptr) {
        SetHomeIconGradientStyle(
            icon_bg, HomeIconGradient(rodakos_theme_icon_color(HomeIconSlot(app))));
    } else {
        lv_obj_set_style_bg_color(icon_bg, rodakos_theme_bg_tertiary(), 0);
    }
    lv_obj_set_style_bg_opa(icon_bg, LV_OPA_COVER, 0);
    lv_obj_clear_flag(icon_bg, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(icon_bg, LV_OBJ_FLAG_SCROLLABLE);

    if (app != nullptr) {
        auto* icon = lv_label_create(icon_bg);
        lv_label_set_text(icon, app->icon.c_str());
        lv_obj_set_style_text_color(icon, lv_color_white(), 0);
        lv_obj_set_style_text_font(icon, PhoneIconFont(), 0);
        lv_obj_center(icon);
    }

    auto* label = lv_label_create(row);
    lv_label_set_text(label, app != nullptr ? app->title.c_str() : item.name.c_str());
    lv_obj_set_width(label, 220);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(label, rodakos_theme_text_primary(), 0);
    lv_obj_set_style_text_font(label, &phone_font_14, 0);
    lv_obj_align(label, LV_ALIGN_LEFT_MID, 44, 0);

    auto* arrow = lv_label_create(row);
    lv_label_set_text(arrow, ICON_CHEVRON_RIGHT);
    lv_obj_set_style_text_color(arrow, rodakos_theme_text_tertiary(), 0);
    lv_obj_set_style_text_font(arrow, PhoneIconFont(), 0);
    lv_obj_align(arrow, LV_ALIGN_RIGHT_MID, -8, 0);
}

void HomeCollectionModal::Close(lv_obj_t* tileview, lv_obj_t* page_indicator) {
    if (view_ != nullptr && lv_obj_is_valid(view_)) {
        lv_obj_delete(view_);
    }
    view_ = nullptr;
    state_ = {};
    if (tileview != nullptr) {
        lv_obj_remove_flag(tileview, LV_OBJ_FLAG_HIDDEN);
    }
    if (page_indicator != nullptr) {
        lv_obj_remove_flag(page_indicator, LV_OBJ_FLAG_HIDDEN);
    }
}

void HomeCollectionModal::Hide() {
    if (view_ != nullptr) {
        lv_obj_add_flag(view_, LV_OBJ_FLAG_HIDDEN);
    }
}

bool HomeCollectionModal::ShowIfValid() {
    if (view_ != nullptr && lv_obj_is_valid(view_)) {
        lv_obj_remove_flag(view_, LV_OBJ_FLAG_HIDDEN);
        return true;
    }
    return false;
}

}  // namespace rodakos
